#include "server.h"
#include "../../core/errmap.h"
#include <errno.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/mman.h>
#include <sys/slog2.h>

#define DISPATCH_IDLE_PRIO 10

/* Everything here runs with s->lock held unless a function says it takes the lock. */

static struct qcel_ctxrec *ctx_of(struct qcel_server *s, int slot)
{
    return (slot >= 0 && slot < QCEL_MAX_CTX && s->ctx[slot].used) ? &s->ctx[slot] : NULL;
}

/* The dispatcher runs at the highest priority waiting in the queue, so a high-priority job is not
   delayed by middle-priority work while it waits to be fed to the device. */
static void retune(struct qcel_server *s)
{
    uint8_t p;
    int want = qcel_queue_peek_prio(&s->queue, &p) == 0 ? (int)p : DISPATCH_IDLE_PRIO;
    if (want < 1) want = 1;
    (void)pthread_setschedprio(s->dispatcher, want);
}

/* ---- contexts and buffers ---- */

/* What one process holds across all of its contexts. Lock held. */
static unsigned pid_ctxs(const struct qcel_server *s, pid_t pid)
{
    unsigned i, n = 0;
    for (i = 0; i < QCEL_MAX_CTX; i++) if (s->ctx[i].used && s->ctx[i].pid == pid) n++;
    return n;
}

static unsigned pid_bufs(const struct qcel_server *s, pid_t pid)
{
    unsigned i, n = 0;
    for (i = 0; i < QCEL_MAX_CTX; i++) if (s->ctx[i].used && s->ctx[i].pid == pid) n += s->ctx[i].nbufs;
    return n;
}

static unsigned pid_jobs(const struct qcel_server *s, pid_t pid)
{
    unsigned i, n = 0;
    for (i = 0; i < QCEL_MAX_CTX; i++) if (s->ctx[i].used && s->ctx[i].pid == pid) n += s->ctx[i].njobs;
    return n;
}

int qcel_ctx_open(struct qcel_server *s, pid_t pid, int *slot)
{
    int i, rc = EMFILE;
    pthread_mutex_lock(&s->lock);
    if (pid_ctxs(s, pid) >= QCEL_PID_MAX_CTX) { pthread_mutex_unlock(&s->lock); return EMFILE; }
    for (i = 0; i < QCEL_MAX_CTX; i++) {
        if (!s->ctx[i].used) {
            memset(&s->ctx[i], 0, sizeof s->ctx[i]);
            s->ctx[i].used = 1;
            s->ctx[i].pid = pid;
            s->ctx[i].id = qcel_ctx_id_next(&s->next_ctx_id);
            if (!s->ctx[i].id) { s->ctx[i].used = 0; break; }   /* ids used up: refuse, never reuse one */
            *slot = i;
            rc = 0;
            break;
        }
    }
    pthread_mutex_unlock(&s->lock);
    return rc;
}

static void buf_free(struct qcel_server *s, int bslot)
{
    struct qcel_sbuf *b = &s->sbuf[bslot];
    struct qcel_ctxrec *c = ctx_of(s, b->ctx_slot);
    qcel_hook_unmap(s, b);
    (void)munlock(b->va, b->len);
    munmap(b->va, b->len);
    s->imported_bytes -= b->len;
    if (c && c->nbufs) c->nbufs--;
    s->bufs.bufs[bslot].used = 0;
    memset(b, 0, offsetof(struct qcel_sbuf, ext));
    b->n_ext = 0;
}

/* Frees what a closed context still holds once none of its jobs is on the device. */
static void ctx_try_reap(struct qcel_server *s, int slot)
{
    struct qcel_ctxrec *c = ctx_of(s, slot);
    int i;
    if (!c || !c->closing || c->running) return;
    for (i = 0; i < QCEL_MAX_BUFS; i++)
        if (s->bufs.bufs[i].used && s->sbuf[i].ctx_slot == slot) buf_free(s, i);
    memset(c, 0, sizeof *c);
}

/* A thread blocked in WAIT on this job is answered with an error before the job goes away: nobody else would ever reply to it. Lock held. */
static void waiter_error(struct qcel_jobrec *j, int err)
{
    if (!j->has_waiter) return;
    j->has_waiter = 0;
    (void)MsgError(j->waiter, err);
}

static void job_free(struct qcel_server *s, struct qcel_jobrec *j)
{
    struct qcel_ctxrec *c = ctx_of(s, j->ctx_slot);
    if (c && c->njobs) c->njobs--;
    memset(j, 0, sizeof *j);
}

static void job_unref(struct qcel_server *s, const struct qcel_jobrec *j)
{
    unsigned i;
    for (i = 0; i < 3; i++) { /* RELU names in and out only */
        int bs;
        if (j->op == QCEL_OP_RELU_INT8 && i == 1) continue;
        bs = qcel_bufs_slot(&s->bufs, j->buf[i]);
        if (bs >= 0 && s->sbuf[bs].refs) s->sbuf[bs].refs--;
    }
}

void qcel_ctx_close(struct qcel_server *s, int slot)
{
    struct qcel_ctxrec *c;
    unsigned i;
    pthread_mutex_lock(&s->lock);
    c = ctx_of(s, slot);
    if (c) {
        c->closing = 1;
        c->has_event = 0;
        qcel_contracts_drop_ctx(s, slot);
        qcel_subs_drop_ctx(s, slot);
        for (i = 0; i < QCEL_MAX_JOBS; i++) {
            struct qcel_jobrec *j = &s->jobs[i];
            if (j->state == J_FREE || j->ctx_slot != slot) continue;
            waiter_error(j, EBADF);   /* the descriptor the waiter is blocked on is being closed */
            if (j->state == J_QUEUED) {
                (void)qcel_queue_cancel(&s->queue, &j->node);
                job_unref(s, j);
                job_free(s, j);
            } else if (j->state == J_DONE) {
                job_free(s, j);
            } else {
                j->orphan = 1; /* on the device: its buffers stay mapped until it completes */
            }
        }
        retune(s);
        ctx_try_reap(s, slot);
    }
    pthread_mutex_unlock(&s->lock);
}

/* Walks the mapping page run by page run and records the physical extents; false if anything is off. */
static int walk_extents(struct qcel_server *s, struct qcel_sbuf *b)
{
    size_t off = 0;
    b->n_ext = 0;
    while (off < b->len) {
        off64_t pa;
        size_t contig = 0;
        struct qcel_ext *last = b->n_ext ? &b->ext[b->n_ext - 1] : NULL;
        if (mem_offset64((uint8_t *)b->va + off, NOFD, b->len - off, &pa, &contig) != 0) return 0;
        if (contig == 0 || contig > b->len - off) return 0;
        if ((uint64_t)pa > UINT64_MAX - contig) return 0;
        if (s->dev.dma_mask_bits < 64 && (uint64_t)pa + contig > ((uint64_t)1 << s->dev.dma_mask_bits)) return 0;
        if (last && last->bus + last->len == (uint64_t)pa && (uint64_t)last->len + contig <= UINT32_MAX) {
            last->len += (uint32_t)contig;
        } else {
            if (b->n_ext >= QCEL_MAX_EXT || contig > UINT32_MAX) return 0;
            b->ext[b->n_ext].bus = (uint64_t)pa;
            b->ext[b->n_ext].len = (uint32_t)contig;
            b->n_ext++;
        }
        off += contig;
    }
    return 1;
}

/* Shared-memory handles are single-use and bound to the recipient (this server), but their values are small
   consecutive integers, so anyone can guess another client's pending handle. The creator is therefore named
   at map time: mmap_handle_pid() succeeds only if the handle was made by that pid, and a failed attempt does
   not consume the handle. Naming the importing client's own pid means a client can only import objects it
   created itself. Residual: a client that shares its shm descriptor with another process lets that other
   process's handles be refused; create the handle in the process that sends the IMPORT. */
#ifdef QCEL_TEST_HOOKS
static int hold_active;
static uint64_t hold_size;   /* the import size to park; 0 when not armed */
/* Parks the first import of exactly the armed size, in the part of it that holds no server lock, for the tests that show nothing else
   waits for it. Imports after that one go through. The parked import sleeps in short steps and takes no lock of any kind; the hook
   state is plain atomics, so arming, asking and releasing never wait for it. */
static void import_pause(uint64_t size)
{
    uint64_t armed = size;
    if (size && __atomic_compare_exchange_n(&hold_size, &armed, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        __atomic_store_n(&hold_active, 1, __ATOMIC_SEQ_CST);
        while (__atomic_load_n(&hold_active, __ATOMIC_SEQ_CST)) usleep(1000);
    }
}
#else
#define import_pause(size) ((void)(size))
#endif

int qcel_buf_import(struct qcel_server *s, int slot, int client_pid, uint64_t handle, uint64_t size, uint32_t flags, uint32_t *buf_id)
{
    struct qcel_ctxrec *c;
    struct qcel_sbuf *b;
    struct qcel_sbuf *tmp;
    qcel_ctx_id_t cid;
    void *va;
    uint32_t id;
    int rc = 0, bs, tries;

    if (flags != 0 || size == 0 || size % QCEL_PAGE || size > QCEL_BUF_MAX_BYTES) return EINVAL;
    tmp = calloc(1, sizeof *tmp);   /* the extents are worked out here, outside the lock, and copied in under it */
    if (!tmp) return ENOMEM;

    /* 1. under the lock: is the client live and within its limits; reserve its share, so the work below cannot race past them */
    pthread_mutex_lock(&s->lock);
    c = ctx_of(s, slot);
    if (!c || c->closing) { rc = EBADF; goto locked_fail; }
    if (c->killed) { rc = ECANCELED; goto locked_fail; }
    if (c->nbufs >= QCEL_CTX_MAX_BUFS || pid_bufs(s, c->pid) >= QCEL_PID_MAX_BUFS) { rc = EMFILE; goto locked_fail; }
    if (size > s->mf.dma_window || s->imported_bytes > s->mf.dma_window - size) { rc = ENOSPC; goto locked_fail; }
    cid = c->id;
    c->nbufs++; s->imported_bytes += size;
    pthread_mutex_unlock(&s->lock);

    /* 2. unlocked: map the client's memory, pin it and read its physical pages. Every other client's completions and submits go on meanwhile. */
    import_pause(size);
    va = mmap_handle_pid(NULL, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, (shm_handle_t)handle, (pid_t)client_pid, 0);
    if (va == MAP_FAILED) { rc = (errno == ESRCH || errno == EPERM || errno == EACCES) ? EPERM : (errno ? errno : EINVAL); goto undo; }
    /* the device will write into these pages: keep them resident for as long as they are imported */
    if (mlock(va, (size_t)size) != 0) { rc = errno ? errno : EAGAIN; munmap(va, (size_t)size); goto undo; }
    tmp->va = va; tmp->len = (size_t)size;
    if (!walk_extents(s, tmp)) { rc = EFAULT; munlock(va, (size_t)size); munmap(va, (size_t)size); goto undo; }

    /* 3. under the lock again: the client may have closed, or been killed, meanwhile (and its slot reused): look by its id */
    pthread_mutex_lock(&s->lock);
    c = ctx_of(s, slot);
    if (!c || c->closing || c->id != cid) { rc = EBADF; goto relock_fail; }
    if (c->killed) { rc = ECANCELED; goto relock_fail; }
    for (tries = 0; tries < 8; tries++) { /* ids are never 0 and never in use */
        id = ++s->next_buf_id;
        if (id != 0 && qcel_bufs_slot(&s->bufs, id) < 0) break;
        id = 0;
    }
    if (id == 0) { rc = EAGAIN; goto relock_fail; }
    if (qcel_bufs_add(&s->bufs, id, c->id, size) != QCEL_OK) { rc = ENOSPC; goto relock_fail; }
    bs = qcel_bufs_slot(&s->bufs, id);
    b = &s->sbuf[bs];
    *b = *tmp;
    b->refs = 0; b->ctx_slot = slot;
    if (qcel_hook_map(s, b) != 0) {
        s->bufs.bufs[bs].used = 0;
        memset(b, 0, offsetof(struct qcel_sbuf, ext));
        rc = EFAULT;
        goto relock_fail;
    }
    *buf_id = id;   /* the reservation made in step 1 is now the buffer's own count and bytes */
    qcel_log(SLOG2_INFO, "import: buffer %u, %llu bytes in %u extent(s)", id, (unsigned long long)size, b->n_ext);
    pthread_mutex_unlock(&s->lock);
    free(tmp);
    return 0;

locked_fail:
    pthread_mutex_unlock(&s->lock);
    free(tmp);
    return rc;

relock_fail:   /* step 3 refused it: give back the reservation and the mapping */
    c = ctx_of(s, slot);
    if (c && c->id == cid && c->nbufs) c->nbufs--;
    s->imported_bytes -= size;
    pthread_mutex_unlock(&s->lock);
    munlock(va, (size_t)size); munmap(va, (size_t)size);
    free(tmp);
    return rc;

undo:   /* step 2 failed: nothing was mapped that is still held; give back the reservation */
    pthread_mutex_lock(&s->lock);
    c = ctx_of(s, slot);
    if (c && c->id == cid && c->nbufs) c->nbufs--;
    s->imported_bytes -= size;
    pthread_mutex_unlock(&s->lock);
    free(tmp);
    return rc;
}

int qcel_buf_release(struct qcel_server *s, int slot, uint32_t buf_id)
{
    struct qcel_ctxrec *c;
    int bs, rc = 0;
    pthread_mutex_lock(&s->lock);
    c = ctx_of(s, slot);
    bs = qcel_bufs_slot(&s->bufs, buf_id);
    if (!c || bs < 0 || s->bufs.bufs[bs].ctx != c->id) rc = ENOENT; /* unknown and foreign look the same */
    else if (s->sbuf[bs].refs) rc = EBUSY;
    else buf_free(s, bs);
    pthread_mutex_unlock(&s->lock);
    return rc;
}

/* ---- scatter-gather tables ---- */

/* Entries needed for [off, off+len) of a buffer; 0 if the range does not fit its extents. */
static unsigned sg_count(const struct qcel_sbuf *b, uint64_t off, uint64_t len)
{
    unsigned i, n = 0;
    uint64_t pos = 0;
    for (i = 0; i < b->n_ext && len; i++) {
        uint64_t end = pos + b->ext[i].len, lo, hi;
        if (end > off) {
            lo = off > pos ? off : pos;
            hi = off + len < end ? off + len : end;
            if (hi > lo) { n++; len -= hi - lo; off = hi; }
        }
        pos = end;
    }
    return len == 0 ? n : 0;
}

static void sg_build(const struct qcel_sbuf *b, uint64_t off, uint64_t len, uint8_t *tab)
{
    unsigned i, n = 0, total = sg_count(b, off, len);
    uint64_t pos = 0;
    for (i = 0; i < b->n_ext && len; i++) {
        uint64_t end = pos + b->ext[i].len, lo, hi;
        if (end > off) {
            lo = off > pos ? off : pos;
            hi = off + len < end ? off + len : end;
            if (hi > lo) {
                uint64_t addr = b->ext[i].bus + (lo - pos);
                uint32_t l = (uint32_t)(hi - lo), fl = (++n == total) ? 1u : 0u;
                memcpy(tab + (size_t)(n - 1) * 16, &addr, 8);
                memcpy(tab + (size_t)(n - 1) * 16 + 8, &l, 4);
                memcpy(tab + (size_t)(n - 1) * 16 + 12, &fl, 4);
                len -= hi - lo; off = hi;
            }
        }
        pos = end;
    }
}

/* ---- jobs ---- */

int qcel_job_submit(struct qcel_server *s, int slot, int prio, const qcel_submit_t *w, uint64_t *job_id, uint64_t *est)
{
    struct qcel_ctxrec *c;
    struct qcel_jobrec *j = NULL;
    qcel_subreq cs;
    unsigned i;
    int rc = 0, v;

    if (w->flags != 0 || w->reserved0 != 0) return EINVAL;
    memset(&cs, 0, sizeof cs);
    cs.op = w->op;
    cs.in.buf_id = w->in.buf_id; cs.in.off = w->in.off; cs.in.len = w->in.len;
    cs.wt.buf_id = w->wt.buf_id; cs.wt.off = w->wt.off; cs.wt.len = w->wt.len;
    cs.out.buf_id = w->out.buf_id; cs.out.off = w->out.off; cs.out.len = w->out.len;
    for (i = 0; i < 6; i++) cs.d[i] = w->dims[i];
    if (prio < 0) prio = 0;
    if (prio > 255) prio = 255;

    pthread_mutex_lock(&s->lock);
    c = ctx_of(s, slot);
    if (!c || c->closing) { rc = EBADF; goto out; }
    if (c->killed) { rc = ECANCELED; goto out; }
    if (c->njobs >= QCEL_CTX_MAX_JOBS || pid_jobs(s, c->pid) >= QCEL_PID_MAX_JOBS) { rc = EAGAIN; goto out; }
    for (i = 0; i < QCEL_MAX_JOBS; i++) if (s->jobs[i].state == J_FREE) { j = &s->jobs[i]; break; }
    if (!j) { rc = EAGAIN; goto out; }

    v = qcel_validate_submit(&s->bufs, c->id, &cs, &s->dev.cost, qcel_eff_max_job(s, slot), est);
    if (v != QCEL_OK) { rc = qcel_err_to_errno(v); goto out; }
    for (i = 0; i < 3; i++) { /* every operand must fit in a scatter-gather table */
        const qcel_ref *r = i == 0 ? &cs.in : i == 1 ? &cs.wt : &cs.out;
        unsigned n;
        if (cs.op == QCEL_OP_RELU && i == 1) continue;
        n = sg_count(&s->sbuf[qcel_bufs_slot(&s->bufs, r->buf_id)], r->off, r->len);
        if (n == 0 || n > QCEL_SG_ENTRIES) { rc = E2BIG; goto out; }
    }

    memset(j, 0, sizeof *j);
    j->state = J_QUEUED; j->ctx_slot = slot; j->prio = (uint8_t)prio; j->op = cs.op;
    j->id = ++s->next_job_id;
    j->buf[0] = cs.in.buf_id; j->buf[1] = cs.wt.buf_id; j->buf[2] = cs.out.buf_id;
    j->off[0] = cs.in.off; j->off[1] = cs.wt.off; j->off[2] = cs.out.off;
    j->len[0] = cs.in.len; j->len[1] = cs.wt.len; j->len[2] = cs.out.len;
    for (i = 0; i < 6; i++) j->dims[i] = cs.d[i];
    j->est = *est;
    j->eligible_ns = qcel_now_ns() + qcel_eff_batch_ns(s, slot);
    j->submit_cycles = s->dev.ops->read_cycles(&s->dev);
    for (i = 0; i < 3; i++) {
        int bs;
        if (cs.op == QCEL_OP_RELU && i == 1) continue;
        bs = qcel_bufs_slot(&s->bufs, j->buf[i]);
        s->sbuf[bs].refs++;
    }
    if (qcel_queue_push(&s->queue, &j->node, (uint8_t)prio) != 0) { /* cannot happen: the node was zeroed */
        job_unref(s, j); memset(j, 0, sizeof *j); rc = EAGAIN; goto out;
    }
    c->njobs++;
    *job_id = j->id;
    retune(s);
    pthread_cond_signal(&s->kick);
out:
    pthread_mutex_unlock(&s->lock);
    return rc;
}

static struct qcel_jobrec *find_job(struct qcel_server *s, int slot, uint64_t id)
{
    unsigned i;
    if (id == 0) return NULL;
    for (i = 0; i < QCEL_MAX_JOBS; i++)
        if (s->jobs[i].state != J_FREE && s->jobs[i].id == id && s->jobs[i].ctx_slot == slot) return &s->jobs[i];
    return NULL;
}

static void fill_wait(const struct qcel_jobrec *j, qcel_wait_t *w)
{
    memset(w, 0, sizeof *w);
    w->hdr.abi_major = QCEL_ABI_MAJOR; w->hdr.abi_minor = QCEL_ABI_MINOR; w->hdr.size = sizeof *w;
    w->job_id = j->id; w->status = j->status; w->cycles = j->cycles; w->wait_cycles = j->wait_cycles;
    w->done_seq = j->done_seq; w->queue_jumps = j->queue_jumps;
}

int qcel_job_wait(struct qcel_server *s, int slot, rcvid_t rcvid, uint64_t job_id, qcel_wait_t *out)
{
    struct qcel_jobrec *j;
    int rc = 0;
    pthread_mutex_lock(&s->lock);
    j = find_job(s, slot, job_id);
    if (!j) rc = ENOENT;
    else if (j->state == J_DONE) { fill_wait(j, out); job_free(s, j); }
    else if (j->has_waiter) rc = EBUSY;
    else { j->has_waiter = 1; j->waiter = rcvid; rc = -1; }
    pthread_mutex_unlock(&s->lock);
    return rc;
}

int qcel_job_poll(struct qcel_server *s, int slot, uint64_t job_id, uint32_t *state)
{
    struct qcel_jobrec *j;
    pthread_mutex_lock(&s->lock);
    j = find_job(s, slot, job_id);
    *state = !j ? QCEL_JOB_UNKNOWN : j->state == J_QUEUED ? QCEL_JOB_QUEUED : j->state == J_RUNNING ? QCEL_JOB_RUNNING : QCEL_JOB_DONE;
    pthread_mutex_unlock(&s->lock);
    return 0;
}

int qcel_job_cancel(struct qcel_server *s, int slot, uint64_t job_id)
{
    struct qcel_jobrec *j;
    int rc = 0;
    pthread_mutex_lock(&s->lock);
    j = find_job(s, slot, job_id);
    if (!j || j->state == J_DONE) rc = ENOENT;
    else if (j->state == J_RUNNING) rc = EBUSY; /* on the device: not preemptible */
    else {
        waiter_error(j, ECANCELED);
        (void)qcel_queue_cancel(&s->queue, &j->node);
        job_unref(s, j);
        job_free(s, j);
        retune(s);
    }
    pthread_mutex_unlock(&s->lock);
    return rc;
}

/* The client blocked in WAIT with this rcvid was signalled or timed out: forget it, so the job can be waited on again and the server
   never replies to a rcvid that is gone. Returns 1 if it was a waiter here. */
int qcel_job_unblock(struct qcel_server *s, int slot, rcvid_t rcvid)
{
    unsigned i;
    int found = 0;
    pthread_mutex_lock(&s->lock);
    for (i = 0; i < QCEL_MAX_JOBS; i++) {
        struct qcel_jobrec *j = &s->jobs[i];
        if (j->state != J_FREE && j->ctx_slot == slot && j->has_waiter && j->waiter == rcvid) { j->has_waiter = 0; found = 1; break; }
    }
    pthread_mutex_unlock(&s->lock);
    return found;
}

int qcel_ctx_set_event(struct qcel_server *s, int slot, rcvid_t rcvid, const struct sigevent *ev)
{
    struct qcel_ctxrec *c;
    int rc = 0;
    if ((ev->sigev_notify & SIGEV_TYPE_MASK) != SIGEV_PULSE) return EINVAL; /* only pulses are delivered */
    pthread_mutex_lock(&s->lock);
    c = ctx_of(s, slot);
    if (!c || c->closing) rc = EBADF;
    else { c->ev = *ev; c->ev_rcvid = rcvid; c->has_event = 1; }
    pthread_mutex_unlock(&s->lock);
    return rc;
}

/* ---- dispatch and completion ---- */

/* Hands the next queued job to the device. Lock held. */
static void feed(struct qcel_server *s, struct qcel_jobrec *j)
{
    (void)qcel_queue_cancel(&s->queue, &j->node); /* off the queue; the caller chose it */
    struct qcel_desc d;
    uint32_t devid;
    unsigned i, slot = 0;
    uint8_t *sg;

    for (slot = 0; slot < s->dev.jobs.limit && (s->sg_busy >> slot & 1); slot++) ;
    if (slot >= s->dev.jobs.limit) { /* cannot happen: slots match the in-flight limit */
        (void)qcel_queue_push(&s->queue, &j->node, j->prio);
        return;
    }
    for (i = 0; i < QCEL_MAX_JOBS; i++) /* how many earlier-submitted jobs this one overtakes */
        if (s->jobs[i].state == J_QUEUED && s->jobs[i].id < j->id) j->queue_jumps++;
    memset(&d, 0, sizeof d);
    d.op = j->op; d.flags = QCEL_DESC_IRQ_ON_DONE;
    for (i = 0; i < 3; i++) d.len[i] = j->len[i];
    if (j->op == QCEL_OP_GEMM_INT8) {
        memcpy(d.dims, &j->dims[0], 12);
    } else if (j->op == QCEL_OP_CONV_INT8) {
        for (i = 0; i < 6; i++) { uint16_t v = (uint16_t)j->dims[i]; memcpy(d.dims + 2 * i, &v, 2); }
    }
    d.budget_cycles = j->est <= 0x7fffffffu ? (uint32_t)(j->est * 2) : 0;
#ifdef QCEL_TEST_HOOKS
    if (s->test_budget_slot1 == (unsigned)j->ctx_slot + 1) { d.budget_cycles = 1; s->test_budget_slot1 = 0; }
    if (s->test_baddesc_slot1 == (unsigned)j->ctx_slot + 1) { d.reserved = 1; s->test_baddesc_slot1 = 0; }
    if (s->test_fault_slot1 == (unsigned)j->ctx_slot + 1) { /* the device is idle: the dispatcher waited for it */
        (void)s->dev.ops->inject_fault(&s->dev, s->test_fault_kind, s->test_fault_arg);
        s->test_fault_slot1 = 0;
        s->test_fault_running = (unsigned)(j - s->jobs) + 1u; /* nothing else is fed until it ends */
    }
#endif
    sg = (uint8_t *)s->sg.va + (size_t)slot * QCEL_SG_SLOT_BYTES;
    for (i = 0; i < 3; i++) {
        int bs;
        uint8_t *tab = sg + (size_t)i * QCEL_SG_ENTRIES * 16;
        if (j->op == QCEL_OP_RELU_INT8 && i == 1) continue;
        bs = qcel_bufs_slot(&s->bufs, j->buf[i]);
        sg_build(&s->sbuf[bs], j->off[i], j->len[i], tab);
        d.sg[i] = s->sg.bus + (uint64_t)((size_t)slot * QCEL_SG_SLOT_BYTES + (size_t)i * QCEL_SG_ENTRIES * 16);
    }
    if (qcel_hook_job_map(s, j) != 0) { /* the window could not be opened for this job: it never reaches the device */
        j->state = J_RUNNING;
        s->ctx[j->ctx_slot].running++;
        j->sg_slot = 0xff;
        {   struct qcel_cqe c = { 0, QCEL_E_DMA, 0, 0 };
            qcel_complete_job(s, j, &c, j->submit_cycles);
        }
        return;
    }
    if (qcel_dev_submit(&s->dev, (uint32_t)(j - s->jobs) + 1u, &d, &devid) != QCEL_OK) {
        /* the device refused it: report the failure through the normal completion path */
        j->state = J_RUNNING;
        s->ctx[j->ctx_slot].running++;
        j->sg_slot = 0xff;
        {   struct qcel_cqe c = { 0, QCEL_E_BADDESC, 0, 0 };
            qcel_complete_job(s, j, &c, j->submit_cycles);
        }
        return;
    }
    s->sg_busy |= (uint64_t)1 << slot;
    j->start_cycles = s->dev.ops->read_cycles(&s->dev);
    j->sg_slot = (uint8_t)slot;
    j->state = J_RUNNING;
    s->ctx[j->ctx_slot].running++;
}

/* The next job to feed: the one that goes first by qcel_job_before among those whose batch window has passed. While any contract is
   admitted, a job from a client without one goes after every job of a contract holder (the blocking term admission counted on
   only covers the work of clients it knows about); with no contract in force the order is plain priority, FIFO among equals.
   shortcut: a client without a contract runs only when no contract holder has an eligible job, so a holder that never pauses
   starves it; upgrade to a share for the unbanded band if that matters. If none is eligible yet, *wake_ns says when the earliest becomes so. */
static struct qcel_jobrec *pick(struct qcel_server *s, uint64_t now, uint64_t *wake_ns)
{
    struct qcel_jobrec *best = NULL;
    unsigned i, best_band = 0;
    uint8_t holds[QCEL_MAX_CTX] = { 0 };
    int any = 0;
    for (i = 0; i < QCEL_MAX_CONTRACTS; i++)
        if (s->contracts[i].used && s->contracts[i].ctx_slot >= 0 && s->contracts[i].ctx_slot < QCEL_MAX_CTX) { holds[s->contracts[i].ctx_slot] = 1; any = 1; }
    *wake_ns = UINT64_MAX;
    for (i = 0; i < QCEL_MAX_JOBS; i++) {
        struct qcel_jobrec *j = &s->jobs[i];
        unsigned band;
        if (j->state != J_QUEUED) continue;
        if (j->eligible_ns > now) { if (j->eligible_ns < *wake_ns) *wake_ns = j->eligible_ns; continue; }
        band = any ? holds[j->ctx_slot] : 1;
        if (!best || qcel_job_before(band, j->prio, j->id, best_band, best->prio, best->id)) { best = j; best_band = band; }
    }
    return best;
}

static void *dispatcher(void *arg)
{
    struct qcel_server *s = arg;
    pthread_mutex_lock(&s->lock);
    for (;;) {
        struct qcel_jobrec *j;
        uint64_t now, wake;
        if (s->has_pending) { /* a new configuration takes effect with the device between jobs: drain, then switch */
            if (s->dev.jobs.n == 0) qcel_cfg_apply_pending(s);
            else pthread_cond_wait(&s->kick, &s->lock);
            continue;
        }
        if (!(s->queue.count && s->dev.jobs.n < s->dev.jobs.limit) || s->test_fault_running) { pthread_cond_wait(&s->kick, &s->lock); continue; }
        now = qcel_now_ns();
        j = pick(s, now, &wake);
        if (!j) { /* everything queued is still inside its batch window: sleep until the earliest ends (or something changes) */
            struct timespec abs;
            uint64_t delta = wake - now;
            clock_gettime(CLOCK_MONOTONIC, &abs);
            abs.tv_sec += (time_t)(delta / 1000000000ull);
            abs.tv_nsec += (long)(delta % 1000000000ull);
            if (abs.tv_nsec >= 1000000000L) { abs.tv_sec++; abs.tv_nsec -= 1000000000L; }
            (void)pthread_cond_timedwait(&s->kick, &s->lock, &abs);
            continue;
        }
        /* a device fault armed for this job must start with the device idle, or the fault would land on an
           earlier job from another client */
        if (s->test_fault_slot1 && s->test_fault_slot1 == (unsigned)j->ctx_slot + 1 && s->dev.jobs.n > 0) {
            pthread_cond_wait(&s->kick, &s->lock);
            continue;
        }
        feed(s, j);
        retune(s);
    }
    return NULL;
}

/* A job has finished (or failed to start): record it, wake its waiter, deliver its event. Lock held. */
void qcel_complete_job(struct qcel_server *s, struct qcel_jobrec *j, const struct qcel_cqe *cqe, uint64_t now)
{
    struct qcel_ctxrec *c = &s->ctx[j->ctx_slot];
    int slot = j->ctx_slot;

    if (j->sg_slot != 0xff) s->sg_busy &= ~((uint64_t)1 << j->sg_slot);
    qcel_hook_job_unmap(s, j); /* strict: close the window before the buffers can be released */
    /* evidence for the fault path only if the device itself reported it: a job that never ran is not */
    qcel_smmu_completion(s, c->id, j->id, cqe->status == QCEL_E_DMA && j->sg_slot != 0xff);
    job_unref(s, j);
    if (c->running) c->running--;
    if (s->test_fault_running == (unsigned)(j - s->jobs) + 1u) s->test_fault_running = 0;
    /* a killed context's job reports it, unless the device itself named the DMA error that got it killed */
    j->status = ((j->killed || c->killed) && cqe->status != QCEL_E_DMA) ? QCEL_E_CTX_KILLED : cqe->status;
    j->cycles = cqe->cycles;
    j->done_seq = ++s->done_seq;
    j->wait_cycles = now >= j->submit_cycles ? now - j->submit_cycles : 0;
    s->completed++;
    if (j->status != QCEL_E_OK) s->failed++;
    if (j->orphan) {
        job_free(s, j);
    } else {
        j->state = J_DONE;
        if (j->has_waiter) {
            struct { struct _io_devctl_reply o; qcel_wait_t w; } r;
            memset(&r, 0, sizeof r);
            fill_wait(j, &r.w);
            r.o.nbytes = sizeof r.w;
            (void)MsgReply(j->waiter, EOK, &r, sizeof r);
            job_free(s, j);
        }
        if (c->has_event) (void)MsgDeliverEvent(c->ev_rcvid, &c->ev);
    }
    ctx_try_reap(s, slot);
}

void qcel_on_irq(void *arg, int vector)
{
    struct qcel_server *s = arg;
    struct qcel_cqe out[QCEL_MAX_INFLIGHT];
    uint32_t ctx[QCEL_MAX_INFLIGHT];
    unsigned faults_before;
    uint64_t now;
    int n, i;

    pthread_mutex_lock(&s->lock);
    faults_before = s->dev.faults;
    n = qcel_dev_drain(&s->dev, out, ctx);
    now = s->dev.ops->read_cycles(&s->dev);
    if (n == 0) s->spurious++; /* an interrupt with nothing to drain */
    for (i = 0; i < n; i++) {
        if (ctx[i] == QCEL_SELFTEST_CTX) { /* the built-in self-test owns no job record */
            s->completed++;
            if (out[i].status != QCEL_E_OK) s->failed++;
            qcel_smmu_completion(s, 0, 0, out[i].status == QCEL_E_DMA);
        } else if (ctx[i] >= 1 && ctx[i] <= QCEL_MAX_JOBS && s->jobs[ctx[i] - 1].state == J_RUNNING) {
            qcel_complete_job(s, &s->jobs[ctx[i] - 1], &out[i], now);
        } else {
            qcel_log(SLOG2_ERROR, "completion for unknown job slot %u ignored", ctx[i]);
        }
    }
    if (vector == 2) qcel_thermal_event(s);
    if (s->dev.faults != faults_before)
        qcel_log(SLOG2_ERROR, "device fault on vector %d: device reset, %d jobs completed with an error status", vector, n);
    pthread_cond_broadcast(&s->done);
    pthread_cond_signal(&s->kick);
    pthread_mutex_unlock(&s->lock);
}

/* Completes a job that never reached (or has been taken off) the device. Lock held. */
static void finish_off_device(struct qcel_server *s, struct qcel_jobrec *j, uint16_t status, uint64_t now)
{
    struct qcel_cqe c = { 0, status, 0, 0 };
    j->state = J_RUNNING;
    j->sg_slot = 0xff;
    s->ctx[j->ctx_slot].running++;
    qcel_complete_job(s, j, &c, now);
}

int qcel_ctx_kill_locked(struct qcel_server *s, int slot)
{
    struct qcel_ctxrec *c;
    unsigned i;
    c = ctx_of(s, slot);
    if (!c || c->closing || c->killed) return ESRCH;
    c->killed = 1;
    s->kills++;
    for (i = 0; i < QCEL_MAX_JOBS; i++) {
        struct qcel_jobrec *j = &s->jobs[i];
        if (j->state == J_QUEUED && j->ctx_slot == slot) {
            (void)qcel_queue_cancel(&s->queue, &j->node);
            finish_off_device(s, j, QCEL_E_CTX_KILLED, s->dev.ops->read_cycles(&s->dev));
        } else if (j->state == J_RUNNING && j->ctx_slot == slot) {
            j->killed = 1; /* reports CTX_KILLED when the device is done with it */
        }
    }
    retune(s);
    qcel_log(SLOG2_WARNING, "context %llu killed", (unsigned long long)c->id);
    return 0;
}

int qcel_ctx_kill(struct qcel_server *s, int slot)
{
    int rc;
    pthread_mutex_lock(&s->lock);
    rc = qcel_ctx_kill_locked(s, slot);
    pthread_mutex_unlock(&s->lock);
    return rc;
}

void qcel_stats_fill(struct qcel_server *s, qcel_stats_t *out)
{
    unsigned i, by[256] = { 0 };
    int p;
    pthread_mutex_lock(&s->lock);
    out->hdr.abi_major = QCEL_ABI_MAJOR; out->hdr.abi_minor = QCEL_ABI_MINOR; out->hdr.size = sizeof *out;
    for (i = 0; i < QCEL_MAX_CTX; i++) if (s->ctx[i].used && !s->ctx[i].closing) out->contexts++;
    for (i = 0; i < QCEL_MAX_BUFS; i++) if (s->bufs.bufs[i].used) out->buffers++;
    out->queued = s->queue.count;
    out->running = s->dev.jobs.n;
    for (i = 0; i < QCEL_MAX_JOBS; i++) if (s->jobs[i].state == J_QUEUED) by[s->jobs[i].prio]++;
    for (p = 255; p >= 0 && out->n_prio < QCEL_STATS_PRIOS; p--) {
        if (by[p]) { out->queued_by_prio[out->n_prio].prio = (uint32_t)p; out->queued_by_prio[out->n_prio].count = by[p]; out->n_prio++; }
    }
    out->jobs_done = s->completed - s->failed;
    out->jobs_failed = s->failed;
    out->faults = s->dev.faults;
    out->resets = s->dev.resets;
    out->kills = s->kills;
    out->irqs_spurious = (uint32_t)s->spurious;
    pthread_mutex_unlock(&s->lock);
}

#ifdef QCEL_TEST_HOOKS
int qcel_test_hook(struct qcel_server *s, int slot, uint32_t kind, uint64_t arg)
{
    int rc = 0;
    if (kind == QCEL_TEST_KILL_SELF) return qcel_ctx_kill(s, slot);
    if (kind == QCEL_TEST_IMPORT_HOLD) {
        if (arg == UINT64_MAX) return __atomic_load_n(&hold_active, __ATOMIC_SEQ_CST) ? 0 : EAGAIN;   /* a question, not an arming */
        __atomic_store_n(&hold_size, arg, __ATOMIC_SEQ_CST);
        if (!arg) __atomic_store_n(&hold_active, 0, __ATOMIC_SEQ_CST);
        return 0;
    }
    pthread_mutex_lock(&s->lock);
    if (kind >= QCEL_TEST_HANG && kind <= QCEL_TEST_IRQ_STORM) {
        if (!s->dev.ops->inject_fault) rc = ENOTSUP;
        else { s->test_fault_kind = kind; s->test_fault_arg = arg; s->test_fault_slot1 = (unsigned)slot + 1; }
    } else if (kind == QCEL_TEST_BUDGET_ONE) {
        s->test_budget_slot1 = (unsigned)slot + 1;
    } else if (kind == QCEL_TEST_BAD_DESC) {
        s->test_baddesc_slot1 = (unsigned)slot + 1;
    } else if (kind == QCEL_TEST_FAKE_FAULT) {
        qcel_smmu_fake_fault(s, arg);
    } else {
        rc = EINVAL;
    }
    pthread_mutex_unlock(&s->lock);
    return rc;
}
#endif

/* Queued -> dropped with QCEL_E_SHED. Lock held. */
void qcel_shed_job(struct qcel_server *s, struct qcel_jobrec *j)
{
    if (j->state != J_QUEUED) return;
    (void)qcel_queue_cancel(&s->queue, &j->node);
    finish_off_device(s, j, QCEL_E_SHED, s->dev.ops->read_cycles(&s->dev));
}

/* Drops every queued job of a context that holds no contract: best-effort work. */
int qcel_shed_best_effort(struct qcel_server *s, uint32_t *count)
{
    unsigned i, k;
    uint32_t n = 0;
    pthread_mutex_lock(&s->lock);
    for (i = 0; i < QCEL_MAX_JOBS; i++) {
        struct qcel_jobrec *j = &s->jobs[i];
        int holder = 0;
        if (j->state != J_QUEUED) continue;
        for (k = 0; k < QCEL_MAX_CONTRACTS; k++) if (s->contracts[k].used && s->contracts[k].ctx_slot == j->ctx_slot) holder = 1;
        if (holder) continue;
        qcel_shed_job(s, j);
        n++;
    }
    if (n) { retune(s); qcel_log(SLOG2_WARNING, "shed %u queued best-effort jobs", n); }
    qcel_alog(s, "kind=shed count=%u", n);
    pthread_mutex_unlock(&s->lock);
    *count = n;
    return 0;
}

/* ---- watchdog ---- */

#define WD_POLL_NS 20000000L   /* how often the counter is sampled */
#define WD_STALL_POLLS 25u     /* samples without device progress, with work in flight, that mean a hang */
#define WD_MARGIN 4u           /* in-flight work may take this many times its estimate (device cycles) */

/* Resets the device and fails everything on it. Lock held. */
void qcel_fail_all(struct qcel_server *s)
{
    struct qcel_cqe out[QCEL_MAX_INFLIGHT];
    uint32_t ctx[QCEL_MAX_INFLIGHT];
    uint64_t now;
    int n, i;
    n = qcel_dev_reset_fail(&s->dev, out, ctx);
    now = s->dev.ops->read_cycles(&s->dev);
    for (i = 0; i < n; i++)
        if (ctx[i] >= 1 && ctx[i] <= QCEL_MAX_JOBS && s->jobs[ctx[i] - 1].state == J_RUNNING)
            qcel_complete_job(s, &s->jobs[ctx[i] - 1], &out[i], now);
    pthread_cond_broadcast(&s->done);
    pthread_cond_signal(&s->kick);
}

/* Liveness detection, not a timing claim: the poll interval and stall count are implementation constants that
   no test asserts. Budgets themselves are in device cycles.
   A job on the device must make progress: either the cycle counter advances, or the work in flight
   stays within its estimate times a margin. Otherwise the device is reset and the in-flight jobs fail
   with QCEL_E_RESET; contexts, buffers and queued jobs are untouched. */
static void *watchdog(void *arg)
{
    struct qcel_server *s = arg;
    uint64_t last = 0;
    unsigned stalled = 0;
    for (;;) {
        struct timespec ts = { 0, WD_POLL_NS };
        nanosleep(&ts, NULL);
        pthread_mutex_lock(&s->lock);
        if (s->dev.jobs.n == 0) {
            stalled = 0;
        } else {
            uint64_t c = s->dev.ops->read_cycles(&s->dev), budget = 0, first = UINT64_MAX;
            unsigned i;
            int expired = 0;
            for (i = 0; i < QCEL_MAX_JOBS; i++) {
                const struct qcel_jobrec *j = &s->jobs[i];
                if (j->state != J_RUNNING) continue;
                budget += j->est * WD_MARGIN + s->dev.cost.job_overhead;
                if (j->start_cycles < first) first = j->start_cycles;
            }
            if (c != last) { last = c; stalled = 0; } else stalled++;
            if (first != UINT64_MAX && c > first && c - first > budget) expired = 1;
            if (stalled >= WD_STALL_POLLS) expired = 1;
            if (expired) {
                qcel_log(SLOG2_ERROR, "watchdog: device made no progress within budget, resetting (%u jobs in flight)", s->dev.jobs.n);
                qcel_fail_all(s);
                stalled = 0;
            }
        }
        pthread_mutex_unlock(&s->lock);
    }
    return NULL;
}

int qcel_jobs_init(struct qcel_server *s)
{
    pthread_attr_t at;
    struct sched_param sp;
    int rc;
    qcel_cond_init_mono(&s->kick);
    qcel_queue_init(&s->queue);
    qcel_bufs_init(&s->bufs);
    pthread_attr_init(&at);
    pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&at, SCHED_FIFO);
    sp.sched_priority = DISPATCH_IDLE_PRIO;
    pthread_attr_setschedparam(&at, &sp);
    rc = pthread_create(&s->dispatcher, &at, dispatcher, s);
    pthread_attr_destroy(&at);
    if (rc) return -rc;
    pthread_attr_init(&at);
    pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&at, SCHED_FIFO);
    sp.sched_priority = 150; /* above the dispatcher, below the interrupt threads */
    pthread_attr_setschedparam(&at, &sp);
    rc = pthread_create(&s->watchdog, &at, watchdog, s);
    pthread_attr_destroy(&at);
    return -rc;
}
