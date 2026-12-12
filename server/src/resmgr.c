#include "server.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/slog2.h>

#define DRIVER_MAJOR 0
#define DRIVER_MINOR 1
#define MSG_MAX 4096

/* Every payload must fit the receive buffer together with the devctl header. */
QCEL_STATIC_ASSERT(pl_submit, sizeof(io_devctl_t) + sizeof(qcel_submit_t) <= MSG_MAX);
QCEL_STATIC_ASSERT(pl_import, sizeof(io_devctl_t) + sizeof(qcel_import_t) <= MSG_MAX);
QCEL_STATIC_ASSERT(pl_caps, sizeof(io_devctl_t) + sizeof(qcel_caps_t) <= MSG_MAX);
QCEL_STATIC_ASSERT(pl_wait, sizeof(io_devctl_t) + sizeof(qcel_wait_t) <= MSG_MAX);
QCEL_STATIC_ASSERT(pl_stats, sizeof(io_devctl_t) + sizeof(qcel_stats_t) <= MSG_MAX);
QCEL_STATIC_ASSERT(pl_event, sizeof(io_devctl_t) + sizeof(struct sigevent) <= MSG_MAX);

/* One per open(): the client's context. */
typedef struct { iofunc_ocb_t base; int slot; } qcel_ocb;

static struct qcel_server *srv;

static iofunc_ocb_t *ocb_calloc(resmgr_context_t *ctp, iofunc_attr_t *attr)
{
    qcel_ocb *o = calloc(1, sizeof *o);
    (void)attr;
    if (!o) return NULL;
    if (qcel_ctx_open(srv, &o->slot) != 0) { free(o); return NULL; }
    qcel_ctx_set_pid(srv, o->slot, ctp->info.pid);
    return &o->base;
}

static void ocb_free(iofunc_ocb_t *ocb)
{
    qcel_ocb *o = (qcel_ocb *)ocb;
    qcel_ctx_close(srv, o->slot); /* cancels queued jobs; buffers on the device are freed after they finish */
    free(o);
}

/* Commands, matched without the size bits so a client built against an older ABI minor (whose structs
   were shorter) still reaches the right handler. `min` is the size at ABI 1.0, `cur` the size now. */
#define DCMD_ID(d) ((uint32_t)(d) & 0xC000FFFFu)
static const struct { uint32_t id; size_t min, cur; int reads; } cmds[] = {
    { DCMD_ID(DCMD_QCEL_VERSION), sizeof(qcel_version_t), sizeof(qcel_version_t), 0 },
    { DCMD_ID(DCMD_QCEL_CAPS), 64, sizeof(qcel_caps_t), 0 },
    { DCMD_ID(DCMD_QCEL_IMPORT), sizeof(qcel_import_t), sizeof(qcel_import_t), 1 },
    { DCMD_ID(DCMD_QCEL_RELEASE), sizeof(qcel_release_t), sizeof(qcel_release_t), 1 },
    { DCMD_ID(DCMD_QCEL_SUBMIT), sizeof(qcel_submit_t), sizeof(qcel_submit_t), 1 },
    { DCMD_ID(DCMD_QCEL_WAIT), 48, sizeof(qcel_wait_t), 1 },
    { DCMD_ID(DCMD_QCEL_POLL), sizeof(qcel_poll_t), sizeof(qcel_poll_t), 1 },
    { DCMD_ID(DCMD_QCEL_CANCEL), sizeof(qcel_cancel_t), sizeof(qcel_cancel_t), 1 },
    { DCMD_ID(DCMD_QCEL_STATS), sizeof(qcel_stats_t), sizeof(qcel_stats_t), 0 },
    { DCMD_ID(DCMD_QCEL_SET_EVENT), sizeof(struct sigevent), sizeof(struct sigevent), 1 },
#ifdef QCEL_TEST_HOOKS
    { DCMD_ID(DCMD_QCEL_TEST), sizeof(qcel_test_t), sizeof(qcel_test_t), 1 },
#endif
};

/* Largest payload any command can carry, for the local copy. */
union payload {
    qcel_version_t version; qcel_caps_t caps; qcel_import_t import; qcel_release_t release;
    qcel_submit_t submit; qcel_wait_t wait; qcel_poll_t poll; qcel_cancel_t cancel; qcel_stats_t stats;
    struct sigevent ev;
#ifdef QCEL_TEST_HOOKS
    qcel_test_t test;
#endif
};

/* The declared size must be one this server knows for the command, fit the receive buffer, be fully
   present in the message actually received (the client's claimed length is not trusted), and, for
   structs that start with the common header, agree with the header. Returns the size, or 0. */
static size_t payload_size(const resmgr_context_t *ctp, const io_devctl_t *msg, size_t *min_out, int *reads, const void *data, int has_hdr)
{
    unsigned i;
    size_t size = get_device_size(msg->i.dcmd);
    for (i = 0; i < sizeof cmds / sizeof cmds[0]; i++) {
        if (cmds[i].id != DCMD_ID(msg->i.dcmd)) continue;
        *min_out = cmds[i].min; *reads = cmds[i].reads;
        if (size < cmds[i].min || size > cmds[i].cur || size > sizeof(union payload)) return 0;
        if (sizeof(msg->i) + size > (size_t)ctp->msg_max_size || sizeof(msg->i) + size > MSG_MAX) return 0;
        if ((size_t)msg->i.nbytes < size) return 0;
        if (cmds[i].reads && (size_t)ctp->info.msglen < sizeof(msg->i) + size) return 0;
        if (has_hdr && cmds[i].reads) {
            qcel_hdr h;
            memcpy(&h, data, sizeof h);
            if (h.size != size || h.abi_major != QCEL_ABI_MAJOR) return 0;
        }
        return size;
    }
    return 0;
}

static int reply(resmgr_context_t *ctp, io_devctl_t *msg, size_t n)
{
    memset(&msg->o, 0, sizeof msg->o);
    msg->o.nbytes = (int)n;
    return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o + n);
}

static void fill_hdr(qcel_hdr *h, size_t size)
{
    h->abi_major = QCEL_ABI_MAJOR; h->abi_minor = QCEL_ABI_MINOR; h->size = (uint32_t)size;
}

static int do_devctl(resmgr_context_t *ctp, io_devctl_t *msg, void *vocb)
{
    iofunc_ocb_t *ocb = vocb;
    int slot = ((qcel_ocb *)vocb)->slot;
    int status = iofunc_devctl_default(ctp, msg, ocb);
    void *data = _DEVCTL_DATA(msg->i);
    union payload m;
    size_t size, min;
    int rc, reads;
    if (status != _RESMGR_DEFAULT) return status;

    /* reply-only commands (version, caps, stats) have no header to check; the rest start with one */
    size = payload_size(ctp, msg, &min, &reads, data, DCMD_ID(msg->i.dcmd) != DCMD_ID(DCMD_QCEL_SET_EVENT));
    if (size == 0) return DCMD_ID(msg->i.dcmd) == 0 ? ENOSYS : EINVAL;
    memset(&m, 0, sizeof m);
    if (reads) memcpy(&m, data, size);

    switch (DCMD_ID(msg->i.dcmd)) {
    case DCMD_ID(DCMD_QCEL_VERSION):
        fill_hdr(&m.version.hdr, size);
        m.version.driver_major = DRIVER_MAJOR; m.version.driver_minor = DRIVER_MINOR;
        m.version.server_pid = (uint32_t)getpid();
        break;
    case DCMD_ID(DCMD_QCEL_CAPS): {
        const qcel_cost_params *p = &srv->dev.cost;
        qcel_caps_t *c = &m.caps;
        fill_hdr(&c->hdr, size);
        c->ops = 7;
        c->queue_depth = srv->dev.jobs.limit;
        c->max_job_cycles = srv->mf.max_job_cycles;
        c->blocking_cycles = srv->blocking_cycles;
        c->blocking_model_ns = 0; /* nominal clock unknown */
        c->macs_per_cycle = p->macs_per_cycle; c->dma_bytes_per_cycle = p->dma_bytes_per_cycle;
        c->job_overhead = p->job_overhead; c->sram_bytes = p->sram_bytes; c->refetch_factor = p->refetch_factor;
        c->confine_mode = srv->mf.strict;
        c->abi_features = 1u
#ifdef QCEL_TEST_HOOKS
            | 2u
#endif
            ;
        break; }
    case DCMD_ID(DCMD_QCEL_STATS):
        qcel_stats_fill(srv, &m.stats);
        break;
    case DCMD_ID(DCMD_QCEL_IMPORT):
        rc = qcel_buf_import(srv, slot, m.import.shm_handle, m.import.size, m.import.flags, &m.import.buf_id);
        if (rc) return rc;
        break;
    case DCMD_ID(DCMD_QCEL_RELEASE):
        rc = qcel_buf_release(srv, slot, m.release.buf_id);
        if (rc) return rc;
        break;
    case DCMD_ID(DCMD_QCEL_SUBMIT):
        rc = qcel_job_submit(srv, slot, ctp->info.priority, &m.submit, &m.submit.job_id, &m.submit.est_cycles);
        if (rc) return rc;
        break;
    case DCMD_ID(DCMD_QCEL_WAIT):
        if (m.wait.timeout_ns != 0) return EINVAL;
        rc = qcel_job_wait(srv, slot, ctp->rcvid, m.wait.job_id, &m.wait);
        if (rc == -1) return _RESMGR_NOREPLY; /* answered when the job completes */
        if (rc) return rc;
        break;
    case DCMD_ID(DCMD_QCEL_POLL):
        rc = qcel_job_poll(srv, slot, m.poll.job_id, &m.poll.state);
        if (rc) return rc;
        break;
    case DCMD_ID(DCMD_QCEL_CANCEL):
        rc = qcel_job_cancel(srv, slot, m.cancel.job_id);
        if (rc) return rc;
        break;
    case DCMD_ID(DCMD_QCEL_SET_EVENT):
        rc = qcel_ctx_set_event(srv, slot, ctp->rcvid, &m.ev);
        if (rc) return rc;
        break;
#ifdef QCEL_TEST_HOOKS
    case DCMD_ID(DCMD_QCEL_TEST):
        rc = qcel_test_hook(srv, slot, m.test.kind, m.test.arg);
        if (rc) return rc;
        break;
#endif
    default:
        return ENOSYS;
    }
    /* reply with the same number of bytes the client sent room for, so an older (shorter) struct works */
    if (DCMD_ID(msg->i.dcmd) == DCMD_ID(DCMD_QCEL_RELEASE) || DCMD_ID(msg->i.dcmd) == DCMD_ID(DCMD_QCEL_CANCEL) ||
        DCMD_ID(msg->i.dcmd) == DCMD_ID(DCMD_QCEL_SET_EVENT)
#ifdef QCEL_TEST_HOOKS
        || DCMD_ID(msg->i.dcmd) == DCMD_ID(DCMD_QCEL_TEST)
#endif
        ) return reply(ctp, msg, 0);
    memcpy(data, &m, size);
    return reply(ctp, msg, size);
}

int qcel_resmgr_run(struct qcel_server *s, const char *path)
{
    static resmgr_connect_funcs_t cf;
    static resmgr_io_funcs_t io;
    static iofunc_attr_t attr;
    static iofunc_funcs_t ocb_funcs;
    static iofunc_mount_t mount;
    thread_pool_attr_t tp = { 0 };
    thread_pool_t *pool;
    dispatch_t *dpp;
    resmgr_attr_t ra = { 0 };
    int id;

    srv = s;
    ocb_funcs.nfuncs = _IOFUNC_NFUNCS;
    ocb_funcs.ocb_calloc = ocb_calloc;
    ocb_funcs.ocb_free = ocb_free;
    mount.funcs = &ocb_funcs;
    dpp = dispatch_create();
    if (!dpp) return -errno;
    ra.nparts_max = 1;
    ra.msg_max_size = MSG_MAX;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &io);
    io.devctl = do_devctl;
    iofunc_attr_init(&attr, S_IFCHR | s->mf.mode, NULL, NULL);
    attr.uid = 0;
    attr.gid = s->mf.gid;
    attr.mount = &mount;
    id = resmgr_attach(dpp, &ra, path, _FTYPE_ANY, 0, &cf, &io, &attr);
    if (id == -1) return -errno;

    tp.handle = dpp;
    tp.context_alloc = (__typeof__(tp.context_alloc))dispatch_context_alloc;
    tp.context_free = (__typeof__(tp.context_free))dispatch_context_free;
    tp.block_func = (__typeof__(tp.block_func))dispatch_block;
    tp.unblock_func = (__typeof__(tp.unblock_func))dispatch_unblock;
    tp.handler_func = (__typeof__(tp.handler_func))dispatch_handler;
    tp.lo_water = 2; tp.hi_water = 4; tp.increment = 1; tp.maximum = 8;
    pool = thread_pool_create(&tp, POOL_FLAG_EXIT_SELF);
    if (!pool) return -errno;
    qcel_log(SLOG2_INFO, "resmgr: serving %s mode %04o gid %u", path, (unsigned)s->mf.mode, (unsigned)s->mf.gid);
    thread_pool_start(pool);
    return -EIO;
}
