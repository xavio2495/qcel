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
QCEL_STATIC_ASSERT(pl_event, sizeof(io_devctl_t) + sizeof(struct sigevent) <= MSG_MAX);

/* One per open(): the client's context. */
typedef struct { iofunc_ocb_t base; int slot; } qcel_ocb;

static struct qcel_server *srv;

static iofunc_ocb_t *ocb_calloc(resmgr_context_t *ctp, iofunc_attr_t *attr)
{
    qcel_ocb *o = calloc(1, sizeof *o);
    (void)ctp; (void)attr;
    if (!o) return NULL;
    if (qcel_ctx_open(srv, &o->slot) != 0) { free(o); return NULL; }
    return &o->base;
}

static void ocb_free(iofunc_ocb_t *ocb)
{
    qcel_ocb *o = (qcel_ocb *)ocb;
    qcel_ctx_close(srv, o->slot); /* cancels queued jobs; buffers on the device are freed after they finish */
    free(o);
}

/* The payload must be the size the command declares, fully present in the message actually received
   (the client's claimed length is not trusted), and fit the receive buffer. `reads` says whether the
   server parses it; reply-only commands need just the room. */
static int payload_ok(const resmgr_context_t *ctp, const io_devctl_t *msg, size_t want, int reads, const qcel_hdr *hdr)
{
    if (get_device_size(msg->i.dcmd) != want) return 0;
    if (sizeof(msg->i) + want > (size_t)ctp->msg_max_size || sizeof(msg->i) + want > MSG_MAX) return 0;
    if ((size_t)msg->i.nbytes < want) return 0;
    if (reads && (size_t)ctp->info.msglen < sizeof(msg->i) + want) return 0;
    if (hdr && (hdr->size != want || hdr->abi_major != QCEL_ABI_MAJOR)) return 0;
    return 1;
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
    int rc;
    if (status != _RESMGR_DEFAULT) return status;

    switch (msg->i.dcmd) {
    case DCMD_QCEL_VERSION: {
        qcel_version_t v;
        if (!payload_ok(ctp, msg, sizeof v, 0, NULL)) return EINVAL;
        memset(&v, 0, sizeof v);
        fill_hdr(&v.hdr, sizeof v);
        v.driver_major = DRIVER_MAJOR; v.driver_minor = DRIVER_MINOR;
        v.server_pid = (uint32_t)getpid();
        memcpy(data, &v, sizeof v);
        return reply(ctp, msg, sizeof v);
    }
    case DCMD_QCEL_CAPS: {
        qcel_caps_t c;
        const qcel_cost_params *p = &srv->dev.cost;
        if (!payload_ok(ctp, msg, sizeof c, 0, NULL)) return EINVAL;
        memset(&c, 0, sizeof c);
        fill_hdr(&c.hdr, sizeof c);
        c.ops = 7;
        c.queue_depth = srv->dev.jobs.limit;
        c.max_job_cycles = srv->mf.max_job_cycles;
        c.blocking_cycles = srv->blocking_cycles;
        c.blocking_model_ns = 0; /* nominal clock unknown */
        c.macs_per_cycle = p->macs_per_cycle; c.dma_bytes_per_cycle = p->dma_bytes_per_cycle;
        c.job_overhead = p->job_overhead; c.sram_bytes = p->sram_bytes; c.refetch_factor = p->refetch_factor;
        c.confine_mode = srv->mf.strict;
        memcpy(data, &c, sizeof c);
        return reply(ctp, msg, sizeof c);
    }
    case DCMD_QCEL_IMPORT: {
        qcel_import_t m;
        if (!payload_ok(ctp, msg, sizeof m, 1, NULL)) return EINVAL;
        memcpy(&m, data, sizeof m);
        if (!payload_ok(ctp, msg, sizeof m, 1, &m.hdr)) return EINVAL;
        rc = qcel_buf_import(srv, slot, m.shm_handle, m.size, m.flags, &m.buf_id);
        if (rc) return rc;
        memcpy(data, &m, sizeof m);
        return reply(ctp, msg, sizeof m);
    }
    case DCMD_QCEL_RELEASE: {
        qcel_release_t m;
        if (!payload_ok(ctp, msg, sizeof m, 1, NULL)) return EINVAL;
        memcpy(&m, data, sizeof m);
        if (!payload_ok(ctp, msg, sizeof m, 1, &m.hdr)) return EINVAL;
        rc = qcel_buf_release(srv, slot, m.buf_id);
        return rc ? rc : reply(ctp, msg, 0);
    }
    case DCMD_QCEL_SUBMIT: {
        qcel_submit_t m;
        if (!payload_ok(ctp, msg, sizeof m, 1, NULL)) return EINVAL;
        memcpy(&m, data, sizeof m);
        if (!payload_ok(ctp, msg, sizeof m, 1, &m.hdr)) return EINVAL;
        rc = qcel_job_submit(srv, slot, ctp->info.priority, &m, &m.job_id, &m.est_cycles);
        if (rc) return rc;
        memcpy(data, &m, sizeof m);
        return reply(ctp, msg, sizeof m);
    }
    case DCMD_QCEL_WAIT: {
        qcel_wait_t m;
        if (!payload_ok(ctp, msg, sizeof m, 1, NULL)) return EINVAL;
        memcpy(&m, data, sizeof m);
        if (!payload_ok(ctp, msg, sizeof m, 1, &m.hdr) || m.timeout_ns != 0) return EINVAL;
        rc = qcel_job_wait(srv, slot, ctp->rcvid, m.job_id, &m);
        if (rc == -1) return _RESMGR_NOREPLY; /* answered when the job completes */
        if (rc) return rc;
        memcpy(data, &m, sizeof m);
        return reply(ctp, msg, sizeof m);
    }
    case DCMD_QCEL_POLL: {
        qcel_poll_t m;
        if (!payload_ok(ctp, msg, sizeof m, 1, NULL)) return EINVAL;
        memcpy(&m, data, sizeof m);
        if (!payload_ok(ctp, msg, sizeof m, 1, &m.hdr)) return EINVAL;
        rc = qcel_job_poll(srv, slot, m.job_id, &m.state);
        if (rc) return rc;
        memcpy(data, &m, sizeof m);
        return reply(ctp, msg, sizeof m);
    }
    case DCMD_QCEL_CANCEL: {
        qcel_cancel_t m;
        if (!payload_ok(ctp, msg, sizeof m, 1, NULL)) return EINVAL;
        memcpy(&m, data, sizeof m);
        if (!payload_ok(ctp, msg, sizeof m, 1, &m.hdr)) return EINVAL;
        rc = qcel_job_cancel(srv, slot, m.job_id);
        return rc ? rc : reply(ctp, msg, 0);
    }
    case DCMD_QCEL_SET_EVENT: {
        struct sigevent ev;
        if (!payload_ok(ctp, msg, sizeof ev, 1, NULL)) return EINVAL;
        memcpy(&ev, data, sizeof ev);
        rc = qcel_ctx_set_event(srv, slot, ctp->rcvid, &ev);
        return rc ? rc : reply(ctp, msg, 0);
    }
    default:
        return ENOSYS;
    }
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
