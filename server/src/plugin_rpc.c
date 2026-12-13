/* DEV ONLY (-DQCEL_RPC_DEV). A device plug-in that has no device: each job is gathered out of the client's buffers, sent over
   an authenticated link to a host process (rpcdev/qcel-rpcd) that does the INT8 operation on the CPU, and the result is
   written back into the client's output buffer. The same client binary runs against this and against simnpu.

   Labelled for what it is: completion order and timing depend on the host process and the network, so they are NOT
   deterministic, and the cycle counts are the cost model's estimates, not measurements. The link is treated as hostile
   (rpcdev/link.h): everything the host process sends is validated like a device completion, and anything inconsistent makes
   drain report a faulty device, which resets it and fails the jobs in flight with QCEL_E_RESET. */
#ifdef QCEL_RPC_DEV
#include "plugin.h"
#include "server.h"
#include "../../rpcdev/client.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/slog2.h>
#include <sys/socket.h>
#include <time.h>

#define MAX_QUEUED (2 * QCEL_RPC_MAX_INFLIGHT)
#define IO_MS 5000

struct chunk { uint8_t *va; uint32_t len; };
struct pjob { uint8_t used; uint32_t id, out_len; uint64_t cycles; unsigned n; struct chunk ch[QCEL_SG_ENTRIES]; };
struct conn { rpc_client c; int retired; struct rpc_priv *p; };

struct rpc_priv {
    struct qcel_server *s;
    char ip[64];
    unsigned port;
    uint8_t key[32];
    pthread_mutex_t mu;
    pthread_cond_t kick;
    struct conn *cur;                    /* the live connection, NULL when there is none */
    struct pjob pj[QCEL_RPC_MAX_INFLIGHT];
    struct qcel_cqe q[MAX_QUEUED];
    unsigned qh, qt;
    int violation;                       /* the host process misbehaved: the next drain reports a faulty device */
    uint64_t cycles;                     /* completed work in model cycles: advances only when a job finishes */
    uint8_t *inbuf, *wtbuf;
    int notifier;
};

/* ---- finding the server's own mappings from the bus addresses in a descriptor (lock of the server held) ---- */

static int bus_to_va(struct rpc_priv *p, uint64_t bus, uint32_t len, uint8_t **va)
{
    struct qcel_server *s = p->s;
    unsigned i, k;
    if (len == 0) return -1;
    if (bus >= s->sg.bus && bus - s->sg.bus <= s->sg.len && len <= s->sg.len - (bus - s->sg.bus)) { *va = (uint8_t *)s->sg.va + (bus - s->sg.bus); return 0; }
    for (i = 0; i < QCEL_MAX_BUFS; i++) {
        const struct qcel_sbuf *b = &s->sbuf[i];
        uint64_t off = 0;
        if (!s->bufs.bufs[i].used || !b->va) continue;
        for (k = 0; k < b->n_ext; k++) {
            if (bus >= b->ext[k].bus && bus - b->ext[k].bus <= b->ext[k].len && len <= b->ext[k].len - (bus - b->ext[k].bus)) {
                *va = (uint8_t *)b->va + off + (bus - b->ext[k].bus);
                return 0;
            }
            off += b->ext[k].len;
        }
    }
    return -1;
}

/* Reads one scatter-gather table (bus address of the table) into chunks; the chunks must add up to exactly want bytes. */
static int walk_sg(struct rpc_priv *p, uint64_t tab_bus, uint32_t want, struct chunk *ch, unsigned *n)
{
    uint8_t *tab;
    uint64_t total = 0;
    unsigned i;
    if (want == 0) { *n = 0; return 0; }
    if (bus_to_va(p, tab_bus, QCEL_SG_ENTRIES * 16u, &tab) != 0) return -1;
    for (i = 0; i < QCEL_SG_ENTRIES; i++) {
        uint64_t bus;
        uint32_t len, fl;
        memcpy(&bus, tab + (size_t)i * 16, 8); memcpy(&len, tab + (size_t)i * 16 + 8, 4); memcpy(&fl, tab + (size_t)i * 16 + 12, 4);
        if (bus_to_va(p, bus, len, &ch[i].va) != 0) return -1;
        ch[i].len = len;
        total += len;
        if (total > want) return -1;
        if (fl & 1u) { *n = i + 1; return total == want ? 0 : -1; }
    }
    return -1;
}

static void gather(const struct chunk *ch, unsigned n, uint8_t *dst)
{
    unsigned i;
    for (i = 0; i < n; i++) { memcpy(dst, ch[i].va, ch[i].len); dst += ch[i].len; }
}

/* ---- connection ---- */

static void *receiver(void *arg)
{
    struct conn *cn = arg;
    struct rpc_priv *p = cn->p;
    for (;;) {
        const uint8_t *fp, *data;
        uint32_t n, id, len;
        uint16_t st;
        unsigned i;
        int rc = rpc_client_recv_frame(&cn->c, 500, &fp, &n);
        if (rc == -EAGAIN) {
            pthread_mutex_lock(&p->mu);
            if (cn->retired) { pthread_mutex_unlock(&p->mu); break; }
            pthread_mutex_unlock(&p->mu);
            continue;
        }
        pthread_mutex_lock(&p->mu);
        if (cn->retired) { pthread_mutex_unlock(&p->mu); break; }
        if (rc == 0) rc = rpc_client_match(&cn->c, fp, n, &id, &st, &data, &len);
        if (rc == 0) {
            for (i = 0; i < QCEL_RPC_MAX_INFLIGHT; i++) if (p->pj[i].used && p->pj[i].id == id) break;
            if (i == QCEL_RPC_MAX_INFLIGHT || (st == 0 && len != p->pj[i].out_len)) rc = -EPROTO;   /* the client table and ours must agree */
            else {
                struct qcel_cqe *c = &p->q[p->qt++ % MAX_QUEUED];
                if (st == 0) { unsigned k; const uint8_t *src = data; for (k = 0; k < p->pj[i].n; k++) { memcpy(p->pj[i].ch[k].va, src, p->pj[i].ch[k].len); src += p->pj[i].ch[k].len; } }
                c->job_id = id; c->status = st == 0 ? QCEL_E_OK : QCEL_E_BADDESC; c->reserved = 0; c->cycles = p->pj[i].cycles;
                p->cycles += p->pj[i].cycles;
                p->pj[i].used = 0;
                pthread_cond_signal(&p->kick);
            }
        }
        if (rc != 0) {      /* a lost link or a lying host process: this connection is finished and the device is reported faulty */
            qcel_log(SLOG2_ERROR, "rpc-accel: link to the host process failed (%d): %s", rc, rc == -EPROTO ? "protocol violation" : strerror(-rc));
            cn->retired = 1;
            if (p->cur == cn) p->cur = NULL;
            p->violation = 1;
            pthread_cond_signal(&p->kick);
            pthread_mutex_unlock(&p->mu);
            break;
        }
        pthread_mutex_unlock(&p->mu);
    }
    rpc_client_close(&cn->c);
    free(cn);
    return NULL;
}

/* Opens a connection and starts its receiver. mu held. */
static int connect_locked(struct rpc_priv *p)
{
    struct conn *cn = calloc(1, sizeof *cn);
    pthread_attr_t at;
    pthread_t t;
    int rc;
    if (!cn) return -ENOMEM;
    cn->p = p;
    rc = rpc_client_open(&cn->c, p->ip, p->port, p->key, IO_MS);
    if (rc) { free(cn); return rc; }
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    rc = pthread_create(&t, &at, receiver, cn);
    pthread_attr_destroy(&at);
    if (rc) { rpc_client_close(&cn->c); free(cn); return -rc; }
    p->cur = cn;
    return 0;
}

static void drop_locked(struct rpc_priv *p)
{
    if (p->cur) { p->cur->retired = 1; if (p->cur->c.link.fd >= 0) shutdown(p->cur->c.link.fd, SHUT_RDWR); p->cur = NULL; }
    memset(p->pj, 0, sizeof p->pj);
    p->qh = p->qt = 0;
}

/* Tells the server that completions are waiting, from a thread that holds none of its locks. */
static void *notifier(void *arg)
{
    struct rpc_priv *p = arg;
    for (;;) {
        pthread_mutex_lock(&p->mu);
        while (p->qh == p->qt && !p->violation) pthread_cond_wait(&p->kick, &p->mu);
        pthread_mutex_unlock(&p->mu);
        qcel_on_irq(p->s, 0);
        {   /* a completion that stays unread (the server is busy resetting) must not spin this thread */
            struct timespec ts = { 0, 1000000 };
            nanosleep(&ts, NULL);
        }
    }
    return NULL;
}

/* ---- the plug-in ---- */

static int r_probe(struct qcel_dev *d)
{
    d->dma_mask_bits = 64;
    d->cost.macs_per_cycle = 64; d->cost.dma_bytes_per_cycle = 16; d->cost.job_overhead = 200;
    d->cost.sram_bytes = 65536; d->cost.refetch_factor = 2;
    d->cost.max_tensor_bytes = QCEL_RPC_DEV_MAX_TENSOR; d->cost.max_dim = QCEL_RPC_DEV_MAX_DIM; d->cost.max_macs = QCEL_RPC_DEV_MAX_MACS;
    return 0;
}

static int r_init(struct qcel_dev *d)
{
    struct rpc_priv *p = d->priv;
    pthread_attr_t at;
    pthread_t t;
    int rc = 0;
    pthread_mutex_lock(&p->mu);
    if (!p->cur) rc = connect_locked(p);
    pthread_mutex_unlock(&p->mu);
    if (rc) { qcel_log(SLOG2_ERROR, "rpc-accel: cannot reach the host process at %s:%u (%d)", p->ip, p->port, rc); return rc; }
    if (!p->notifier) {
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        rc = pthread_create(&t, &at, notifier, p);
        pthread_attr_destroy(&at);
        if (rc) return -rc;
        p->notifier = 1;
    }
    return 0;
}

static int r_submit(struct qcel_dev *d, const struct qcel_desc *desc)
{
    struct rpc_priv *p = d->priv;
    qcel_rpc_job rj;
    struct pjob *pj = NULL;
    unsigned i, nin = 0, nwt = 0;
    static struct chunk in_ch[QCEL_SG_ENTRIES], wt_ch[QCEL_SG_ENTRIES];
    int rc = -EIO;
    uint16_t dm[6];

    memset(&rj, 0, sizeof rj);
    rj.job_id = desc->job_id;
    rj.job.op = desc->op; rj.job.in_len = desc->len[0]; rj.job.wt_len = desc->len[1]; rj.job.out_len = desc->len[2];
    if (desc->op == QCEL_OP_GEMM) { for (i = 0; i < 3; i++) memcpy(&rj.job.d[i], desc->dims + 4 * i, 4); }
    else if (desc->op == QCEL_OP_CONV) { memcpy(dm, desc->dims, 12); for (i = 0; i < 6; i++) rj.job.d[i] = dm[i]; }
    else if (desc->op != QCEL_OP_RELU) return -EINVAL;
    if (rj.job.in_len > d->cost.max_tensor_bytes || rj.job.wt_len > d->cost.max_tensor_bytes || rj.job.out_len > d->cost.max_tensor_bytes) return -EINVAL;

    pthread_mutex_lock(&p->mu);
    for (i = 0; i < QCEL_RPC_MAX_INFLIGHT; i++) if (!p->pj[i].used) { pj = &p->pj[i]; break; }
    if (!pj) { rc = -EBUSY; goto out; }
    if (walk_sg(p, desc->sg[0], desc->len[0], in_ch, &nin) || walk_sg(p, desc->sg[1], desc->len[1], wt_ch, &nwt) ||
        walk_sg(p, desc->sg[2], desc->len[2], pj->ch, &pj->n)) { rc = -EINVAL; goto out; }
    if (!p->cur && (rc = connect_locked(p)) != 0) goto out;
    gather(in_ch, nin, p->inbuf);
    gather(wt_ch, nwt, p->wtbuf);
    rc = rpc_client_submit(&p->cur->c, &rj, p->inbuf, p->wtbuf, IO_MS);
    if (rc) { qcel_log(SLOG2_ERROR, "rpc-accel: send failed (%d)", rc); drop_locked(p); p->violation = 1; rc = -EIO; goto out; }
    pj->used = 1; pj->id = desc->job_id; pj->out_len = desc->len[2];
    pj->cycles = qcel_estimate_cycles(&d->cost, &rj.job);
    rc = 0;
out:
    pthread_mutex_unlock(&p->mu);
    return rc;
}

static int r_drain(struct qcel_dev *d, struct qcel_cqe *out, int max)
{
    struct rpc_priv *p = d->priv;
    int n = 0;
    pthread_mutex_lock(&p->mu);
    if (p->violation) { p->violation = 0; pthread_mutex_unlock(&p->mu); return -1; }     /* reported as an inconsistent device */
    while (n < max && p->qh != p->qt) out[n++] = p->q[p->qh++ % MAX_QUEUED];
    pthread_mutex_unlock(&p->mu);
    return n;
}

static int r_reset(struct qcel_dev *d)
{
    struct rpc_priv *p = d->priv;
    pthread_mutex_lock(&p->mu);
    drop_locked(p);
    p->violation = 0;
    pthread_mutex_unlock(&p->mu);
    return 0;       /* the next submit connects again */
}

static int r_knob(struct qcel_dev *d, enum qcel_knob k, uint32_t v) { (void)d; return k == QCEL_KNOB_CLK_DIV && v >= 1 && v <= 8 ? 0 : -EINVAL; }
static uint64_t r_est(const struct qcel_dev *d, const qcel_job *j) { return qcel_estimate_cycles(&d->cost, j); }

static uint64_t r_cycles(struct qcel_dev *d)
{
    struct rpc_priv *p = d->priv;
    uint64_t c;
    pthread_mutex_lock(&p->mu);
    c = p->cycles;
    pthread_mutex_unlock(&p->mu);
    return c;
}

static int r_thermal(struct qcel_dev *d, unsigned *hot, unsigned *temp_mc) { (void)d; (void)hot; (void)temp_mc; return -ENOTSUP; }

const struct qcel_dev_ops qcel_rpc_ops = { r_probe, r_init, r_submit, r_drain, r_reset, r_knob, r_est, r_cycles, NULL, NULL, NULL, r_thermal };

int qcel_rpc_dev_attach(struct qcel_dev *d, struct qcel_server *s, const char *ip, unsigned port, const uint8_t key[32])
{
    struct rpc_priv *p = calloc(1, sizeof *p);
    if (!p) return -ENOMEM;
    p->inbuf = malloc(QCEL_RPC_DEV_MAX_TENSOR); p->wtbuf = malloc(QCEL_RPC_DEV_MAX_TENSOR);
    if (!p->inbuf || !p->wtbuf || strlen(ip) >= sizeof p->ip) { free(p->inbuf); free(p->wtbuf); free(p); return -ENOMEM; }
    p->s = s; p->port = port;
    strcpy(p->ip, ip); memcpy(p->key, key, 32);
    pthread_mutex_init(&p->mu, NULL); pthread_cond_init(&p->kick, NULL);
    d->ops = &qcel_rpc_ops;
    d->priv = p;
    qcel_log(SLOG2_WARNING, "rpc-accel: DEVELOPMENT ONLY. Jobs run on the host process at %s:%u; timing and completion order are NOT deterministic and cycle counts are estimates, not measurements", ip, port);
    return 0;
}
#endif
