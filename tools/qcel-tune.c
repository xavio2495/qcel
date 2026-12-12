/*
 * qcel-tune: the commissioning tuner. It reads a declared workload, sweeps the candidate values of the mode
 * fields, scores every configuration by COUNTS (deadline misses, dropped jobs, shed jobs) and PROPOSES the most
 * preferred configuration that does the least damage. It never applies anything: stdout is the proposed
 * per-client profile tables (canonical mode-file text, ready to be signed with qcel-sign), stderr is the
 * explanation and the machine-level settings (clock divider, queue depth) to put in the mode.
 *
 *   qcel-tune --sim|--device --mode NAME [--pref cool|fast] [--f-hz N] [--overhead CYCLES]
 *             --contract NAME:TYPE:PRIO:PERIOD_US:DEADLINE_US:WCET_CYCLES   (repeat)
 *             --clk 1,2,4 --depth 1,2,4 --max 50000,100000 --batch-ns 0,100000
 *
 * --sim scores with the reference simulator (any host). --device measures on the running driver at
 * /dev/qcel/0 (QNX; needs the controller role): every candidate is applied, then the declared jobs are run as a
 * worst-case burst (the device kept full with best-effort jobs, every contract job released together) and each
 * contract's response is read in device cycles. No wall-clock time enters a score.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/tuner.h"
#include "../modes/modefile.h"
#include "../tests/target/qnum.h"
#ifdef __QNX__
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include "../lib/libqcel.c"
#endif

#define MAX_CONTRACTS 16

static char types[MAX_CONTRACTS][QCEL_MD_TYPE_LEN];

static int list_u64(const char *s, uint64_t *out, unsigned *n, uint64_t lo, uint64_t hi)
{
    char buf[256], *tok, *save = NULL;
    unsigned k = 0;
    if (!s || strlen(s) >= sizeof buf) return -1;
    strcpy(buf, s);
    for (tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        unsigned long long v;
        if (k >= QCEL_TUNE_MAX_VALUES || qnum(tok, lo, hi, &v)) return -1;
        out[k++] = v;
    }
    *n = k;
    return k ? 0 : -1;
}

static int parse_contract(const char *s, qcel_contract_def *c, char *type, size_t tcap)
{
    char buf[200], *f[6], *p, *save = NULL;
    unsigned k = 0;
    unsigned long long prio, per, dl, wc;
    if (strlen(s) >= sizeof buf) return -1;
    strcpy(buf, s);
    for (p = strtok_r(buf, ":", &save); p && k < 6; p = strtok_r(NULL, ":", &save)) f[k++] = p;
    if (k != 6 || p) return -1;
    if (strlen(f[0]) >= sizeof c->name || strlen(f[0]) == 0 || strlen(f[1]) >= tcap || strlen(f[1]) == 0) return -1;
    if (qnum(f[2], 1, 255, &prio) || qnum(f[3], 1, 10000000ull, &per) || qnum(f[4], 1, 10000000ull, &dl) || qnum(f[5], 1, 1ull << 40, &wc) || dl > per) return -1;
    memset(c, 0, sizeof *c);
    strcpy(c->name, f[0]); strcpy(type, f[1]);
    c->prio = (uint32_t)prio; c->period_ns = per * 1000; c->deadline_ns = dl * 1000; c->wcet_cycles = wc;
    return 0;
}

#ifdef __QNX__
/* ---- measuring on the device ---- */

struct dev_eval {
    int fd;
    const qcel_env *env;
    const qcel_contract_def *c;
    unsigned n;
    struct { int shm; int8_t *mem; uint32_t id; } buf[3];
    uint64_t overhead;
};

static int buf_new(struct dev_eval *d, int k)
{
    d->buf[k].shm = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (d->buf[k].shm < 0 || ftruncate(d->buf[k].shm, 1 << 20) != 0) return -1;
    d->buf[k].mem = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_SHARED, d->buf[k].shm, 0);
    if (d->buf[k].mem == MAP_FAILED) return -1;
    return qcel_import(d->fd, d->buf[k].shm, 1 << 20, &d->buf[k].id);
}

/* A GEMM job of about `cycles` device cycles: a cube whose MAC count fills them (64 MACs per cycle, 200 overhead). */
static void gemm_req(struct dev_eval *d, qcel_submit_t *r, uint64_t cycles)
{
    uint64_t macs = cycles > 200 ? (cycles - 200) * 64 : 64, side = 1;
    while ((side + 1) * (side + 1) * (side + 1) <= macs && side < 4096) side++;
    if (side * side > (1 << 20)) side = 1024;
    memset(r, 0, sizeof *r);
    r->op = QCEL_OP_GEMM_INT8;
    r->in.buf_id = d->buf[0].id; r->in.len = (uint32_t)(side * side);
    r->wt.buf_id = d->buf[1].id; r->wt.len = (uint32_t)(side * side);
    r->out.buf_id = d->buf[2].id; r->out.len = (uint32_t)(side * side);
    r->dims[0] = r->dims[1] = r->dims[2] = (uint32_t)side;
}

static int dev_eval_fn(void *vctx, const qcel_cfg *cfg, qcel_counts *out)
{
    struct dev_eval *d = vctx;
    qcel_config_t now;
    qcel_cfg c = *cfg;
    unsigned round, i, k;
    uint64_t filler = cfg->max_job_cycles > 520000 ? 520000 : cfg->max_job_cycles; /* the device's own MAC limit caps one job */

    memset(out, 0, sizeof *out);
    for (i = 0; i < d->n; i++) if (d->c[i].wcet_cycles > cfg->max_job_cycles) out->drops++;
    if (out->drops) { out->misses = out->drops; return 0; }
    if (qcel_config_set(d->fd, &c, &now) != 0) return -1;
    for (round = 0; round < 3; round++) {
        qcel_submit_t r[QCEL_MAX_CONTRACTS + 8];
        uint64_t ids[QCEL_MAX_CONTRACTS + 8];
        unsigned nj = 0;
        qcel_wait_t w;
        /* fillers first, at the lowest priority: the queue the contract jobs arrive behind */
        pthread_setschedprio(pthread_self(), 1);
        for (k = 0; k < cfg->queue_depth && nj < 8; k++) {
            gemm_req(d, &r[nj], filler);
            if (qcel_submit(d->fd, &r[nj])) return -1;
            ids[nj] = r[nj].job_id; nj++;
        }
        for (i = 0; i < d->n; i++) {
            pthread_setschedprio(pthread_self(), (int)d->c[i].prio);
            gemm_req(d, &r[nj], d->c[i].wcet_cycles);
            if (qcel_submit(d->fd, &r[nj])) return -1;
            ids[nj] = r[nj].job_id; nj++;
        }
        pthread_setschedprio(pthread_self(), 10);
        for (k = 0; k < nj; k++) {
            uint64_t ns;
            if (qcel_wait(d->fd, ids[k], &w) || w.status != QCEL_E_OK) return -1;
            if (k < nj - d->n) continue; /* a filler */
            i = k - (nj - d->n);
            ns = qcel_cycles_to_ns(w.wait_cycles, cfg->clk_div, d->env->f_hz);
            if (ns == UINT64_MAX || ns + cfg->batch_window_ns > d->c[i].deadline_ns) out->misses++;
        }
    }
    return 0;
}
#endif

int main(int argc, char **argv)
{
    qcel_space sp;
    qcel_env env = { 1000000000ull, 200, 8, 8, 1ull << 40 };
    qcel_contract_def c[MAX_CONTRACTS];
    unsigned nc = 0, i;
    int use_dev = -1, pref = QCEL_PREF_COOL, a;
    const char *mode = NULL;
    qcel_tune_result res;
    int rc;

    memset(&sp, 0, sizeof sp);
    for (a = 1; a < argc; a++) {
        const char *o = argv[a], *v = a + 1 < argc ? argv[a + 1] : NULL;
        unsigned long long n;
        if (!strcmp(o, "--sim")) use_dev = 0;
        else if (!strcmp(o, "--device")) use_dev = 1;
        else if (!v) goto usage;
        else if (!strcmp(o, "--mode")) { mode = v; a++; }
        else if (!strcmp(o, "--pref")) { if (!strcmp(v, "cool")) pref = QCEL_PREF_COOL; else if (!strcmp(v, "fast")) pref = QCEL_PREF_FAST; else goto usage; a++; }
        else if (!strcmp(o, "--f-hz")) { if (qnum(v, 1000, 10000000000ull, &n)) goto usage; env.f_hz = n; a++; }
        else if (!strcmp(o, "--overhead")) { if (qnum(v, 0, 100000, &n)) goto usage; env.ring_overhead_cycles = (uint32_t)n; a++; }
        else if (!strcmp(o, "--contract")) { if (nc >= MAX_CONTRACTS || parse_contract(v, &c[nc], types[nc], sizeof types[nc])) goto usage; nc++; a++; }
        else if (!strcmp(o, "--clk")) { uint64_t t[8]; if (list_u64(v, t, &sp.n_clk, 1, 8)) goto usage; for (i = 0; i < sp.n_clk; i++) sp.clk[i] = (uint32_t)t[i]; a++; }
        else if (!strcmp(o, "--depth")) { uint64_t t[8]; if (list_u64(v, t, &sp.n_depth, 1, 64)) goto usage; for (i = 0; i < sp.n_depth; i++) sp.depth[i] = (uint32_t)t[i]; a++; }
        else if (!strcmp(o, "--max")) { if (list_u64(v, sp.max_job, &sp.n_max, 1, 1ull << 40)) goto usage; a++; }
        else if (!strcmp(o, "--batch-ns")) { if (list_u64(v, sp.batch_ns, &sp.n_batch, 0, 1000000000ull)) goto usage; a++; }
        else goto usage;
    }
    if (use_dev < 0 || !mode || !nc || !qcel_modes_name_ok(mode)) goto usage;
    env.depth_max = 64;

    if (!use_dev) {
        qcel_sim_eval se;
        uint64_t h;
        if (qcel_hyperperiod_ns(c, nc, 200000000ull, &h) != 0) { fprintf(stderr, "qcel-tune: the periods have no hyperperiod within the analysis bound\n"); return 1; }
        se.env = &env; se.contracts = c; se.n = nc; se.horizon_ns = 2 * h;
        rc = qcel_tune_sweep(&sp, pref, qcel_tune_eval_sim, &se, &res);
    } else {
#ifdef __QNX__
        struct dev_eval d;
        qcel_caps_t caps;
        memset(&d, 0, sizeof d);
        d.env = &env; d.c = c; d.n = nc;
        if (qcel_open("/dev/qcel/0", &d.fd) || qcel_caps(d.fd, &caps)) { fprintf(stderr, "qcel-tune: cannot open the driver\n"); return 1; }
        for (i = 0; i < 3; i++) if (buf_new(&d, (int)i)) { fprintf(stderr, "qcel-tune: cannot share buffers with the driver\n"); return 1; }
        env.ring_overhead_cycles = caps.job_overhead;
        env.depth_max = caps.queue_depth;
        rc = qcel_tune_sweep(&sp, pref, dev_eval_fn, &d, &res);
        {   qcel_config_t keep; /* leave the driver as it was found: the widest configuration */
            qcel_cfg wide = { 1, caps.queue_depth, caps.max_job_cycles, 0 };
            (void)qcel_config_get(d.fd, &keep); (void)qcel_config_set(d.fd, &wide, &keep);
        }
#else
        fprintf(stderr, "qcel-tune: --device needs the QNX build\n");
        return 2;
#endif
    }
    if (rc) { fprintf(stderr, "qcel-tune: the sweep could not run (%d)\n", rc); return 1; }

    {   /* the proposal: one profile per client type, carrying the tuned per-client fields for this mode */
        qcel_modefile *m = calloc(1, sizeof *m);
        char out[8192];
        int len;
        if (!m) return 1;
        for (i = 0; i < nc; i++) {
            unsigned j, seen = 0;
            qcel_md_profile *p;
            for (j = 0; j < m->n_profiles; j++) if (!strcmp(m->profile[j].type, types[i])) seen = 1;
            if (seen) continue;
            if (m->n_profiles >= QCEL_MD_MAX_PROFILES) break;
            p = &m->profile[m->n_profiles++];
            strcpy(p->type, types[i]); strcpy(p->mode, mode);
            p->has_max_job_cycles = 1; p->max_job_cycles = res.cfg.max_job_cycles;
            p->has_batch_window = 1; p->batch_window = res.cfg.batch_window_ns;
        }
        len = qcel_modes_render(m, out, sizeof out);
        if (len < 0) { fprintf(stderr, "qcel-tune: cannot render the proposal\n"); return 1; }
        fwrite(out, 1, (size_t)len, stdout);
        free(m);
    }
    fprintf(stderr, "# proposed for mode %s: clk_div %u, queue_depth %u (set these in the mode); max_job_cycles %" PRIu64 " and batch window %" PRIu64 " ns as client profiles\n",
            mode, res.cfg.clk_div, res.cfg.queue_depth, res.cfg.max_job_cycles, res.cfg.batch_window_ns);
    fprintf(stderr, "# counts at the proposal: %" PRIu64 " deadline misses, %" PRIu64 " dropped, %" PRIu64 " shed; %u configurations measured\n",
            res.counts.misses, res.counts.drops, res.counts.sheds, res.evals);
    fputs(res.why, stderr);
    fputs("# nothing has been applied: review, sign (qcel-sign) and install the profiles yourself\n", stderr);
    return 0;
usage:
    fprintf(stderr, "usage: qcel-tune --sim|--device --mode NAME [--pref cool|fast] [--f-hz N] [--overhead C] --contract NAME:TYPE:PRIO:PERIOD_US:DEADLINE_US:WCET\n"
                    "                 [--contract ...] --clk L --depth L --max L --batch-ns L     (L = comma-separated numbers, at most 8)\n");
    return 2;
}
