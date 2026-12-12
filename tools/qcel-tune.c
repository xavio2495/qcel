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
 * --sim scores with the reference simulator on the declared worst-case job sizes. --device first MEASURES each
 * contract's job on the running driver at /dev/qcel/0 (QNX): the job is run several times alone and the
 * largest cost the device reports, in device cycles, replaces the declared one; the sweep then scores every
 * candidate with the reference simulator on those measured costs. The driver's own configuration is never
 * touched. Scoring is by counts and no wall-clock time enters it (response times are model time, derived from
 * device cycles and the nominal clock).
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

/* One GEMM job of about `cycles` device cycles: a cube whose MAC count fills them (64 MACs per cycle, 200 overhead). */
static void gemm_req(qcel_submit_t *r, const uint32_t id[3], uint64_t cycles)
{
    uint64_t macs = cycles > 200 ? (cycles - 200) * 64 : 64, side = 1;
    while ((side + 1) * (side + 1) * (side + 1) <= macs && side < 1024) side++;
    memset(r, 0, sizeof *r);
    r->op = QCEL_OP_GEMM_INT8;
    r->in.buf_id = id[0]; r->in.len = (uint32_t)(side * side);
    r->wt.buf_id = id[1]; r->wt.len = (uint32_t)(side * side);
    r->out.buf_id = id[2]; r->out.len = (uint32_t)(side * side);
    r->dims[0] = r->dims[1] = r->dims[2] = (uint32_t)side;
}

/* The largest cost the device reports for each contract's job over several solo runs. */
static int measure_wcet(qcel_contract_def *c, unsigned n, unsigned *overhead, unsigned *depth_max)
{
    int fd, shm[3];
    uint32_t id[3];
    unsigned i, k, run;
    qcel_caps_t caps;
    if (qcel_open("/dev/qcel/0", &fd) || qcel_caps(fd, &caps)) return -1;
    for (k = 0; k < 3; k++) {
        int8_t *m;
        shm[k] = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
        if (shm[k] < 0 || ftruncate(shm[k], 1 << 20) != 0) return -1;
        m = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_SHARED, shm[k], 0);
        if (m == MAP_FAILED || qcel_import(fd, shm[k], 1 << 20, &id[k])) return -1;
    }
    for (i = 0; i < n; i++) {
        uint64_t worst = 0;
        for (run = 0; run < 5; run++) {
            qcel_submit_t r;
            qcel_wait_t w;
            gemm_req(&r, id, c[i].wcet_cycles);
            if (qcel_submit(fd, &r) || qcel_wait(fd, r.job_id, &w) || w.status != QCEL_E_OK) return -1;
            if (w.cycles > worst) worst = w.cycles;
        }
        fprintf(stderr, "# contract %s: declared %" PRIu64 " cycles, device measured %" PRIu64 " (largest of 5 solo runs)\n", c[i].name, c[i].wcet_cycles, worst);
        if (worst > c[i].wcet_cycles) c[i].wcet_cycles = worst; /* never score on less than the device showed */
    }
    *overhead = caps.job_overhead;
    *depth_max = caps.queue_depth;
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

    if (use_dev) {
#ifdef __QNX__
        unsigned ovh = 0, dmax = 0;
        if (measure_wcet(c, nc, &ovh, &dmax)) { fprintf(stderr, "qcel-tune: cannot measure on the driver at /dev/qcel/0\n"); return 1; }
        env.ring_overhead_cycles = ovh;
        if (dmax >= 1 && dmax <= 64) env.depth_max = dmax;
#else
        fprintf(stderr, "qcel-tune: --device needs the QNX build\n");
        return 2;
#endif
    }
    {
        qcel_sim_eval se;
        uint64_t h;
        if (qcel_hyperperiod_ns(c, nc, 200000000ull, &h) != 0) { fprintf(stderr, "qcel-tune: the periods have no hyperperiod within the analysis bound\n"); return 1; }
        se.env = &env; se.contracts = c; se.n = nc; se.horizon_ns = 2 * h;
        rc = qcel_tune_sweep(&sp, pref, qcel_tune_eval_sim, &se, &res);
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
