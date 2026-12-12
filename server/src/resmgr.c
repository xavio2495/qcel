#include "server.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/slog2.h>

#define DRIVER_MAJOR 0
#define DRIVER_MINOR 1

/* One per open(): the client's context. */
typedef struct { iofunc_ocb_t base; uint32_t ctx; } qcel_ocb;

static struct qcel_server *srv;

static iofunc_ocb_t *ocb_calloc(resmgr_context_t *ctp, iofunc_attr_t *attr)
{
    qcel_ocb *o = calloc(1, sizeof *o);
    (void)ctp; (void)attr;
    if (!o) return NULL;
    pthread_mutex_lock(&srv->lock);
    o->ctx = ++srv->next_ctx;
    pthread_mutex_unlock(&srv->lock);
    return &o->base;
}

static void ocb_free(iofunc_ocb_t *ocb) { free(ocb); }

/* Checks the declared size, the sent size and the header of a devctl payload before use. */
static int payload_ok(const io_devctl_t *msg, size_t want, const qcel_hdr *hdr)
{
    if (get_device_size(msg->i.dcmd) != want) return 0;
    if (msg->i.nbytes < want) return 0;
    if (hdr && (hdr->size != want || hdr->abi_major != QCEL_ABI_MAJOR)) return 0;
    return 1;
}

static int reply(resmgr_context_t *ctp, io_devctl_t *msg, size_t n)
{
    memset(&msg->o, 0, sizeof msg->o);
    msg->o.nbytes = (int)n;
    return _RESMGR_PTR(ctp, &msg->o, sizeof msg->o + n);
}

static int do_devctl(resmgr_context_t *ctp, io_devctl_t *msg, void *vocb)
{
    iofunc_ocb_t *ocb = vocb;
    int status = iofunc_devctl_default(ctp, msg, ocb);
    void *data = _DEVCTL_DATA(msg->i);
    if (status != _RESMGR_DEFAULT) return status;

    switch (msg->i.dcmd) {
    case DCMD_QCEL_VERSION: {
        qcel_version_t v;
        if (!payload_ok(msg, sizeof v, NULL)) return EINVAL;
        memset(&v, 0, sizeof v);
        v.hdr.abi_major = QCEL_ABI_MAJOR; v.hdr.abi_minor = QCEL_ABI_MINOR; v.hdr.size = sizeof v;
        v.driver_major = DRIVER_MAJOR; v.driver_minor = DRIVER_MINOR;
        memcpy(data, &v, sizeof v);
        return reply(ctp, msg, sizeof v);
    }
    case DCMD_QCEL_CAPS: {
        qcel_caps_t c;
        const qcel_cost_params *p = &srv->dev.cost;
        if (!payload_ok(msg, sizeof c, NULL)) return EINVAL;
        memset(&c, 0, sizeof c);
        c.hdr.abi_major = QCEL_ABI_MAJOR; c.hdr.abi_minor = QCEL_ABI_MINOR; c.hdr.size = sizeof c;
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
    default:
        return ENOSYS; /* import, submit and the rest arrive with the buffer and queue work */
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
    ra.msg_max_size = 4096;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &io);
    io.devctl = do_devctl;
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);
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
    qcel_log(SLOG2_INFO, "resmgr: serving %s", path);
    thread_pool_start(pool);
    return -EIO;
}
