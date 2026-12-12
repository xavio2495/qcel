#include "tuner.h"
#include "validator.h"
#include <stdio.h>
#include <string.h>

#define WORST ((uint64_t)1 << 40)

static int cmp_u64(uint64_t a, uint64_t b) { return a < b ? -1 : a > b; }

/* >0 when a is preferred to b, <0 when b is, 0 when equal on every knob. */
static int prefer(int pref, const qcel_cfg *a, const qcel_cfg *b)
{
    int c;
    c = cmp_u64(a->clk_div, b->clk_div);
    if (c) return pref == QCEL_PREF_COOL ? c : -c;
    c = cmp_u64(a->batch_window_ns, b->batch_window_ns);
    if (c) return pref == QCEL_PREF_COOL ? c : -c;
    c = cmp_u64(a->queue_depth, b->queue_depth);
    if (c) return -c;                  /* shallower is preferred either way: shorter blocking */
    return cmp_u64(a->max_job_cycles, b->max_job_cycles); /* bigger jobs: less per-job overhead */
}

int qcel_tune_better(int pref, const qcel_cfg *a, const qcel_counts *ca, const qcel_cfg *b, const qcel_counts *cb)
{
    if (ca->misses != cb->misses) return ca->misses < cb->misses ? 1 : -1;
    if (ca->drops != cb->drops) return ca->drops < cb->drops ? 1 : -1;
    if (ca->sheds != cb->sheds) return ca->sheds < cb->sheds ? 1 : -1;
    return prefer(pref, a, b);
}

static int space_ok(const qcel_space *s)
{
    unsigned i;
    if (!s || !s->n_clk || !s->n_depth || !s->n_max || !s->n_batch) return 0;
    if (s->n_clk > QCEL_TUNE_MAX_VALUES || s->n_depth > QCEL_TUNE_MAX_VALUES || s->n_max > QCEL_TUNE_MAX_VALUES || s->n_batch > QCEL_TUNE_MAX_VALUES) return 0;
    for (i = 0; i < s->n_clk; i++) if (s->clk[i] < 1 || s->clk[i] > 8) return 0;
    for (i = 0; i < s->n_depth; i++) if (s->depth[i] < 1 || s->depth[i] > 64) return 0;
    for (i = 0; i < s->n_max; i++) if (s->max_job[i] < 1 || s->max_job[i] > ((uint64_t)1 << 40)) return 0;
    for (i = 0; i < s->n_batch; i++) if (s->batch_ns[i] > 1000000000ull) return 0;
    return 1;
}

static void measure(qcel_eval_fn eval, void *ctx, const qcel_cfg *c, qcel_counts *out, unsigned *evals)
{
    (*evals)++;
    if (eval(ctx, c, out) != 0) { out->misses = out->drops = out->sheds = WORST; }
}

int qcel_tune_sweep(const qcel_space *sp, int pref, qcel_eval_fn eval, void *ctx, qcel_tune_result *res)
{
    unsigned a, b, c, d, have = 0, k;
    qcel_cfg best = { 0, 0, 0, 0 };
    qcel_counts bc = { 0, 0, 0 };
    size_t used = 0;
    const char *names[4] = { "clock divider", "queue depth", "max job cycles", "batch window ns" };

    if (!eval || !res || !space_ok(sp) || (pref != QCEL_PREF_COOL && pref != QCEL_PREF_FAST)) return QCEL_E_INVAL;
    memset(res, 0, sizeof *res);
    for (a = 0; a < sp->n_clk; a++)
    for (b = 0; b < sp->n_depth; b++)
    for (c = 0; c < sp->n_max; c++)
    for (d = 0; d < sp->n_batch; d++) {
        qcel_cfg cfg;
        qcel_counts cn;
        cfg.clk_div = sp->clk[a]; cfg.queue_depth = sp->depth[b]; cfg.max_job_cycles = sp->max_job[c]; cfg.batch_window_ns = sp->batch_ns[d];
        measure(eval, ctx, &cfg, &cn, &res->evals);
        if (!have || qcel_tune_better(pref, &cfg, &cn, &best, &bc) > 0) { best = cfg; bc = cn; have = 1; }
    }
    res->cfg = best; res->counts = bc;

    /* why: for each knob, what the next more-preferred value on offer would have cost */
    for (k = 0; k < 4; k++) {
        qcel_cfg alt = best, probe;
        qcel_counts ac;
        unsigned i;
        int found = 0;
        /* the most preferred value that differs from the chosen one, among those offered for this knob, that is
           strictly preferred to it */
        for (i = 0; i < 8; i++) {
            int more = 0;
            probe = best;
            switch (k) {
            case 0: if (i >= sp->n_clk) continue; probe.clk_div = sp->clk[i]; break;
            case 1: if (i >= sp->n_depth) continue; probe.queue_depth = sp->depth[i]; break;
            case 2: if (i >= sp->n_max) continue; probe.max_job_cycles = sp->max_job[i]; break;
            default: if (i >= sp->n_batch) continue; probe.batch_window_ns = sp->batch_ns[i]; break;
            }
            more = prefer(pref, &probe, &best) > 0;
            if (!more) continue;
            if (!found || prefer(pref, &probe, &alt) < 0) { alt = probe; found = 1; } /* the nearest more-preferred value */
            if (found && prefer(pref, &probe, &alt) < 0) alt = probe;
        }
        if (used + 160 >= sizeof res->why) break;
        if (!found) {
            used += (size_t)snprintf(res->why + used, sizeof res->why - used, "%s: the most preferred value offered, kept\n", names[k]);
        } else {
            measure(eval, ctx, &alt, &ac, &res->evals);
            used += (size_t)snprintf(res->why + used, sizeof res->why - used,
                                     "%s: kept at its chosen value because the next more-preferred one gives %llu deadline misses, %llu dropped, %llu shed (the choice gives %llu, %llu, %llu)\n",
                                     names[k], (unsigned long long)(ac.misses >= WORST ? 0 : ac.misses), (unsigned long long)(ac.drops >= WORST ? 0 : ac.drops),
                                     (unsigned long long)(ac.sheds >= WORST ? 0 : ac.sheds), (unsigned long long)bc.misses, (unsigned long long)bc.drops, (unsigned long long)bc.sheds);
        }
    }
    return QCEL_OK;
}

/* ---- reference-simulator evaluator ---- */

int qcel_tune_eval_sim(void *vctx, const qcel_cfg *cfg, qcel_counts *out)
{
    const qcel_sim_eval *e = vctx;
    uint64_t ph[QCEL_MAX_CONTRACTS] = { 0 }, misses = 0;
    unsigned i, trial;

    memset(out, 0, sizeof *out);
    for (i = 0; i < e->n; i++) if (e->contracts[i].wcet_cycles > cfg->max_job_cycles) out->drops++;
    if (out->drops) { out->misses = out->drops; return 0; } /* a contract whose job cannot be accepted misses every release */
    for (trial = 0; trial < 3; trial++) {
        int rc;
        for (i = 0; i < e->n; i++) ph[i] = trial == 0 ? 0 : (e->contracts[i].period_ns * trial) / 3;
        rc = qcel_refsim(e->env, e->contracts, e->n, cfg, ph, e->horizon_ns, NULL);
        if (rc < 0) return rc;
        misses += (uint64_t)rc;
    }
    out->misses = misses;
    return 0;
}
