#include "../../core/tuner.h"
#include "../../core/validator.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0xABCDEF;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

/* ---- a planted optimum: a model whose best configuration is known by construction ---- */

/* One contract; its worst response follows the blocking-term formula, so the best configuration under the
   "cool" preference (slowest clock, longest batch window, shallowest queue, biggest jobs) can be worked out by hand:
   contract: job 2000 cycles, deadline 700 us, device clock 1 GHz, 100 cycles per job of overhead.
   clk 4 is the slowest clock offered at which anything meets the deadline; at that clock the longest window that
   still fits is 400 us, and with it only depth 1 with 50000-cycle jobs does. */
static int planted_eval(void *ctx, const qcel_cfg *c, qcel_counts *out)
{
    uint64_t b_cycles = c->queue_depth == 1 ? c->max_job_cycles + 100 : c->max_job_cycles * c->queue_depth;
    uint64_t resp_ns = (b_cycles + 2000) * c->clk_div + c->batch_window_ns;
    (void)ctx;
    memset(out, 0, sizeof *out);
    out->misses = resp_ns > 700000 ? 1 : 0;
    return 0;
}

static unsigned evals_planted;
static int counting_planted(void *ctx, const qcel_cfg *c, qcel_counts *out) { evals_planted++; return planted_eval(ctx, c, out); }

int main(void)
{
    qcel_space sp;
    qcel_tune_result r;
    unsigned round, equal = 0;

    memset(&sp, 0, sizeof sp);
    sp.n_clk = 3; sp.clk[0] = 1; sp.clk[1] = 2; sp.clk[2] = 4;
    sp.n_depth = 3; sp.depth[0] = 1; sp.depth[1] = 2; sp.depth[2] = 4;
    sp.n_max = 4; sp.max_job[0] = 50000; sp.max_job[1] = 100000; sp.max_job[2] = 200000; sp.max_job[3] = 400000;
    sp.n_batch = 3; sp.batch_ns[0] = 0; sp.batch_ns[1] = 100000; sp.batch_ns[2] = 400000;

    CHECK(qcel_tune_sweep(&sp, QCEL_PREF_COOL, counting_planted, NULL, &r) == QCEL_OK);
    CHECK(r.cfg.clk_div == 4 && r.cfg.queue_depth == 1 && r.cfg.max_job_cycles == 50000 && r.cfg.batch_window_ns == 400000); /* T4-ok: model-time arithmetic, no clock */
    CHECK(r.counts.misses == 0 && r.evals == evals_planted && r.evals >= 3 * 3 * 4 * 3 && strstr(r.why, "clock divider") && strstr(r.why, "batch window"));
    /* under the "fast" preference the same workload gives the fastest, unbatched configuration */
    CHECK(qcel_tune_sweep(&sp, QCEL_PREF_FAST, planted_eval, NULL, &r) == QCEL_OK);
    CHECK(r.cfg.clk_div == 1 && r.cfg.batch_window_ns == 0 && r.cfg.queue_depth == 1 && r.cfg.max_job_cycles == 400000); /* T4-ok: model-time arithmetic, no clock */

    /* bad input */
    CHECK(qcel_tune_sweep(NULL, QCEL_PREF_COOL, planted_eval, NULL, &r) == QCEL_E_INVAL);
    sp.clk[0] = 9; CHECK(qcel_tune_sweep(&sp, QCEL_PREF_COOL, planted_eval, NULL, &r) == QCEL_E_INVAL); sp.clk[0] = 1;
    sp.n_batch = 0; CHECK(qcel_tune_sweep(&sp, QCEL_PREF_COOL, planted_eval, NULL, &r) == QCEL_E_INVAL); sp.n_batch = 3;
    CHECK(qcel_tune_sweep(&sp, 7, planted_eval, NULL, &r) == QCEL_E_INVAL);

    /* with nothing feasible the tuner proposes the least harmful configuration, by counts */
    {
        qcel_space s2 = sp;
        s2.n_clk = 1; s2.clk[0] = 8; s2.n_batch = 1; s2.batch_ns[0] = 400000; s2.n_depth = 1; s2.depth[0] = 4;
        CHECK(qcel_tune_sweep(&s2, QCEL_PREF_COOL, planted_eval, NULL, &r) == QCEL_OK && r.counts.misses == 1);
    }

    /* against the reference simulator on random workloads: the proposal is a configuration the simulator shows
       as harmless whenever any configuration in the space is, and the sweep's pick matches an independent scan */
    for (round = 0; round < 60; round++) {
        qcel_env e = { 1000000000ull, 100, 8, 4, 4000 };
        qcel_contract_def c[3];
        memset(c, 0, sizeof c);
        qcel_sim_eval se;
        unsigned n = 1 + (unsigned)(rnd() % 3), i, a, b, d, m, best_found = 0;
        qcel_space s;
        qcel_counts best_c = { 0, 0, 0 }, cn;
        qcel_cfg best_cfg = { 1, 1, 1, 0 };

        for (i = 0; i < n; i++) {
            uint64_t period = (rnd() % 4 + 1) * 40000;
            snprintf(c[i].name, sizeof c[i].name, "c%u", i);
            c[i].prio = 10 + (uint32_t)i * 10; c[i].period_ns = period; c[i].deadline_ns = period - (rnd() % 3) * period / 8;
            c[i].wcet_cycles = 50 + rnd() % 400;
        }
        se.env = &e; se.contracts = c; se.n = n; se.horizon_ns = 400000;
        memset(&s, 0, sizeof s);
        s.n_clk = 3; s.clk[0] = 1; s.clk[1] = 2; s.clk[2] = 4;
        s.n_depth = 2; s.depth[0] = 1; s.depth[1] = 3;
        s.n_max = 3; s.max_job[0] = 500; s.max_job[1] = 1500; s.max_job[2] = 4000;
        s.n_batch = 2; s.batch_ns[0] = 0; s.batch_ns[1] = 20000;
        CHECK(qcel_tune_sweep(&s, QCEL_PREF_COOL, qcel_tune_eval_sim, &se, &r) == QCEL_OK);
        for (a = 0; a < s.n_clk; a++) for (b = 0; b < s.n_depth; b++) for (m = 0; m < s.n_max; m++) for (d = 0; d < s.n_batch; d++) {
            qcel_cfg cfg = { s.clk[a], s.depth[b], s.max_job[m], s.batch_ns[d] };
            CHECK(qcel_tune_eval_sim(&se, &cfg, &cn) == 0);
            if (!best_found || qcel_tune_better(QCEL_PREF_COOL, &cfg, &cn, &best_cfg, &best_c) > 0) { best_cfg = cfg; best_c = cn; best_found = 1; }
        }
        CHECK(!memcmp(&best_cfg, &r.cfg, sizeof best_cfg) && best_c.misses == r.counts.misses);
        equal++;
    }
    printf("tuner: ok (planted optimum found in %u measurements, %u simulator workloads matched an independent scan)\n", evals_planted, equal);
    return 0;
}
