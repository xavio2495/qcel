#include "server.h"
#include "../../core/qcel_devctl.h"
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

/* Who is calling, from the message in hand (the open-time lookup is only a first try): the security type the
   kernel attached to the sender and its uid. Fixed for the life of the open once known. */
static void learn_identity(resmgr_context_t *ctp, const qcel_ocb *o)
{
    struct _client_info ci;
    int known;
    pthread_mutex_lock(&srv->lock);
    known = srv->ctx[o->slot].ident_ok;
    pthread_mutex_unlock(&srv->lock);
    if (known) return;
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) return;
    qcel_ctx_identity(srv, o->slot, ctp->info.type_id, (uint32_t)ci.cred.euid);
}

static int is_controller(resmgr_context_t *ctp, const qcel_ocb *o)
{
    int r;
    learn_identity(ctp, o);
    pthread_mutex_lock(&srv->lock);
    r = srv->ctx[o->slot].controller;
    pthread_mutex_unlock(&srv->lock);
    return r;
}

static iofunc_ocb_t *ocb_calloc(resmgr_context_t *ctp, iofunc_attr_t *attr)
{
    qcel_ocb *o = calloc(1, sizeof *o);
    (void)attr;
    if (!o) return NULL;
    if (qcel_ctx_open(srv, ctp->info.pid, &o->slot) != 0) { free(o); return NULL; }
    return &o->base;
}

static void ocb_free(iofunc_ocb_t *ocb)
{
    qcel_ocb *o = (qcel_ocb *)ocb;
    qcel_ctx_close(srv, o->slot); /* cancels queued jobs; buffers on the device are freed after they finish */
    free(o);
}

/* A client blocked in WAIT was signalled or its TimerTimeout fired. The default would leave the server holding a rcvid that no longer
   waits: clear it, and answer the blocked call so it returns at once. */
#ifdef QCEL_TEST_HOOKS
/* The framework locks the attribute before every handler and unlocks it after: this unlock_ocb does the same and counts the unlocks that fail,
   which is what a handler leaving the lock in the wrong state would cause. */
static int attr_unlock_errors;
static int unlock_ocb_checked(resmgr_context_t *ctp, void *reserved, void *vocb)
{
    iofunc_ocb_t *ocb = vocb;
    (void)ctp; (void)reserved;
    if (iofunc_attr_unlock(ocb->attr) != EOK) __atomic_add_fetch(&attr_unlock_errors, 1, __ATOMIC_SEQ_CST);
    return EOK;
}
#endif

static int do_unblock(resmgr_context_t *ctp, io_pulse_t *msg, RESMGR_OCB_T *ocb)
{
    (void)msg;
    (void)qcel_job_unblock(srv, ((qcel_ocb *)ocb)->slot, ctp->rcvid);   /* a WAIT: forget the waiter */
    /* Whatever the client is blocked in, it is answered at once: nothing else would, and a client blocked in a slow call (an IMPORT in
       progress, say) must stay killable. (iofunc_unblock_default answers nothing here and leaves the client blocked.) A pulse for a client
       that has meanwhile been answered finds no rcvid to reply to and does nothing. */
    return _RESMGR_ERRNO(EINTR);
}

/* Largest payload any command can carry, for the local copy. */
union payload {
    qcel_config_t config; qcel_admit_t admit; qcel_contract_t contract; qcel_shed_t shed; qcel_atrisk_t atrisk;
    qcel_subscribe_t subscribe; qcel_thermal_t thermal; qcel_profile_t profile; qcel_hdr hdr;
    qcel_version_t version; qcel_caps_t caps; qcel_import_t import; qcel_release_t release;
    qcel_submit_t submit; qcel_wait_t wait; qcel_poll_t poll; qcel_cancel_t cancel; qcel_stats_t stats;
    struct sigevent ev;
#ifdef QCEL_TEST_HOOKS
    qcel_test_t test;
#endif
};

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

static int devctl_body(resmgr_context_t *ctp, io_devctl_t *msg, void *vocb)
{
    int slot = ((qcel_ocb *)vocb)->slot;
    void *data = _DEVCTL_DATA(msg->i);
    union payload m;
    struct qcel_devctl_in in;
    struct qcel_devctl_out dec;
    size_t size;
    int rc, v;

    /* every size and length here came from the client; the pure decoder decides whether to go on */
    in.dcmd = msg->i.dcmd;
    in.claimed = msg->i.nbytes > 0 ? (uint64_t)msg->i.nbytes : 0;
    in.received = (size_t)ctp->info.msglen > sizeof(msg->i) ? (size_t)ctp->info.msglen - sizeof(msg->i) : 0;
    in.room = (size_t)ctp->msg_max_size > sizeof(msg->i) ? (size_t)ctp->msg_max_size - sizeof(msg->i) : 0;
#ifdef QCEL_TEST_HOOKS
    in.test_hooks = 1;
#else
    in.test_hooks = 0;
#endif
    v = qcel_devctl_decode(&in, data, &dec);
    if (v == QCEL_E_NOSPC) return ENOSYS;
    if (v != QCEL_OK || dec.size > sizeof m) return EINVAL;
    size = dec.size;
    learn_identity(ctp, (qcel_ocb *)vocb);
    memset(&m, 0, sizeof m);
    if (dec.reads) memcpy(&m, data, size);

    switch (dec.cmd) {
    case QCEL_CMD_VERSION:
        fill_hdr(&m.version.hdr, size);
        m.version.driver_major = DRIVER_MAJOR; m.version.driver_minor = DRIVER_MINOR;
        m.version.server_pid = (uint32_t)getpid();
        break;
    case QCEL_CMD_CAPS: {
        const qcel_cost_params *p = &srv->dev.cost;
        qcel_caps_t *c = &m.caps;
        fill_hdr(&c->hdr, size);
        c->ops = 7;
        c->queue_depth = srv->dev.jobs.limit;
        pthread_mutex_lock(&srv->lock);
        c->max_job_cycles = srv->cfg.max_job_cycles;
        c->blocking_cycles = srv->blocking_cycles;
        c->blocking_model_ns = qcel_cfg_blocking_ns(&srv->env, &srv->cfg);
        c->queue_depth = srv->dev.jobs.limit;
        pthread_mutex_unlock(&srv->lock);
        c->macs_per_cycle = p->macs_per_cycle; c->dma_bytes_per_cycle = p->dma_bytes_per_cycle;
        c->job_overhead = p->job_overhead; c->sram_bytes = p->sram_bytes; c->refetch_factor = p->refetch_factor;
        c->confine_mode = srv->mf.strict;
        c->abi_features = 1u
#ifdef QCEL_TEST_HOOKS
            | 2u
#endif
            ;
        break; }
    case QCEL_CMD_STATS:
        qcel_stats_fill(srv, &m.stats);
        break;
    case QCEL_CMD_IMPORT:
        rc = qcel_buf_import(srv, slot, (int)ctp->info.pid, m.import.shm_handle, m.import.size, m.import.flags, &m.import.buf_id);
        if (rc) return rc;
        break;
    case QCEL_CMD_RELEASE:
        rc = qcel_buf_release(srv, slot, m.release.buf_id);
        if (rc) return rc;
        break;
    case QCEL_CMD_SUBMIT:
        rc = qcel_job_submit(srv, slot, ctp->info.priority, &m.submit, &m.submit.job_id, &m.submit.est_cycles);
        if (rc) return rc;
        break;
    case QCEL_CMD_WAIT:
        if (m.wait.timeout_ns != 0) return EINVAL;
        rc = qcel_job_wait(srv, slot, ctp->rcvid, m.wait.job_id, &m.wait);
        if (rc == -1) return _RESMGR_NOREPLY; /* answered when the job completes */
        if (rc) return rc;
        break;
    case QCEL_CMD_POLL:
        rc = qcel_job_poll(srv, slot, m.poll.job_id, &m.poll.state);
        if (rc) return rc;
        break;
    case QCEL_CMD_CANCEL:
        rc = qcel_job_cancel(srv, slot, m.cancel.job_id);
        if (rc) return rc;
        break;
    case QCEL_CMD_SET_EVENT:
        rc = qcel_ctx_set_event(srv, slot, ctp->rcvid, &m.ev);
        if (rc) return rc;
        break;
    case QCEL_CMD_CONFIG_GET:
        qcel_cfg_fill(srv, &m.config);
        break;
    case QCEL_CMD_CONFIG_SET:
        if (!is_controller(ctp, (qcel_ocb *)vocb)) return EPERM;
        rc = qcel_cfg_request(srv, &m.config.cfg, &m.config);
        if (rc) return rc;
        break;
    case QCEL_CMD_ADMIT:
        if (!is_controller(ctp, (qcel_ocb *)vocb)) return EPERM;
        rc = qcel_admit_cfg(srv, &m.admit.cfg, &m.admit);
        if (rc) return rc;
        break;
    case QCEL_CMD_CONTRACT:
        rc = qcel_contract_op(srv, slot, ctp->info.priority, &m.contract);
        if (rc) return rc;
        break;
    case QCEL_CMD_SHED:
        if (!is_controller(ctp, (qcel_ocb *)vocb)) return EPERM;
        rc = qcel_shed_best_effort(srv, &m.shed.count);
        if (rc) return rc;
        break;
    case QCEL_CMD_AT_RISK:
        if (!is_controller(ctp, (qcel_ocb *)vocb)) return EPERM;
        m.atrisk.text[sizeof m.atrisk.text - 1] = '\0';
        rc = qcel_at_risk_raise(srv, m.atrisk.text);
        if (rc) return rc;
        break;
    case QCEL_CMD_SUBSCRIBE:
        if (m.subscribe.kind == QCEL_SUB_THERMAL && !is_controller(ctp, (qcel_ocb *)vocb)) return EPERM;
        rc = qcel_subscribe_op(srv, slot, ctp->rcvid, m.subscribe.kind, m.subscribe.ev);
        if (rc) return rc;
        break;
    case QCEL_CMD_THERMAL_GET:
        qcel_thermal_fill(srv, &m.thermal);
        break;
    case QCEL_CMD_PROFILE_SET:
        if (!is_controller(ctp, (qcel_ocb *)vocb)) return EPERM;
        rc = qcel_profile_set_op(srv, &m.profile);
        if (rc) return rc;
        break;
    case QCEL_CMD_PROFILE_CLEAR:
        if (!is_controller(ctp, (qcel_ocb *)vocb)) return EPERM;
        qcel_profile_clear_op(srv);
        break;
#ifdef QCEL_TEST_HOOKS
    case QCEL_CMD_TEST:
        if (m.test.kind == QCEL_TEST_ATTR_UNLOCK_CHECK) rc = __atomic_load_n(&attr_unlock_errors, __ATOMIC_SEQ_CST) ? EIO : 0;
        else rc = qcel_test_hook(srv, slot, m.test.kind, m.test.arg);
        if (rc) return rc;
        break;
#endif
    default:
        return ENOSYS;
    }
    /* reply with the same number of bytes the client sent room for, so an older (shorter) struct works */
    if (dec.cmd == QCEL_CMD_RELEASE || dec.cmd == QCEL_CMD_CANCEL || dec.cmd == QCEL_CMD_SET_EVENT || dec.cmd == QCEL_CMD_TEST ||
        dec.cmd == QCEL_CMD_AT_RISK || dec.cmd == QCEL_CMD_SUBSCRIBE || dec.cmd == QCEL_CMD_PROFILE_SET || dec.cmd == QCEL_CMD_PROFILE_CLEAR)
        return reply(ctp, msg, 0);
    memcpy(data, &m, size);
    return reply(ctp, msg, size);
}

/* The framework locks the attribute before every handler and unlocks it after (lock_ocb, unlock_ocb), so a slow devctl would make every
   client's devctl wait for it. The server keeps its own lock for its own state, so the attribute lock is released for the length of the
   work and taken again before returning, which is what the framework expects of a handler that lets it go. */
static int do_devctl(resmgr_context_t *ctp, io_devctl_t *msg, void *vocb)
{
    iofunc_ocb_t *ocb = vocb;
    int status = iofunc_devctl_default(ctp, msg, ocb);
    int r;
    if (status != _RESMGR_DEFAULT) return status;
    iofunc_attr_unlock(ocb->attr);
    r = devctl_body(ctp, msg, vocb);
    iofunc_attr_lock(ocb->attr);
    return r;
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
    io.unblock = do_unblock;
#ifdef QCEL_TEST_HOOKS
    io.unlock_ocb = unlock_ocb_checked;
#endif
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
