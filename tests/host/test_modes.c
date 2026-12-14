#include "../../core/modes_core.h"
#include "../../core/validator.h"
#include "../../modes/ctl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0x1234567;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

static const uint64_t unit_us[] = { 1, 2, 4, 5, 8, 10, 20, 25, 40 };
#define UNIT_NS 20000ull   /* periods are 20 us .. 800 us, so the hyperperiod stays small */

static qcel_env make_env(void)
{
    qcel_env e;
    e.f_hz = 1000000000ull; e.ring_overhead_cycles = (uint32_t)(rnd() % 400); e.clk_div_max = 8; e.depth_max = 4; e.job_max = 4000;
    return e;
}

static qcel_cfg make_cfg(const qcel_env *e)
{
    qcel_cfg c;
    c.clk_div = 1 + (uint32_t)(rnd() % e->clk_div_max);
    c.queue_depth = 1 + (uint32_t)(rnd() % e->depth_max);
    c.max_job_cycles = 50 + rnd() % (e->job_max - 49);
    c.batch_window_ns = (rnd() & 1) ? 0 : (rnd() % 8) * 3000;
    return c;
}

static unsigned make_contracts(qcel_contract_def *c, const qcel_env *e)
{
    unsigned n = 1 + (unsigned)(rnd() % 5), i;
    for (i = 0; i < n; i++) {
        uint64_t period = unit_us[rnd() % 9] * UNIT_NS;
        snprintf(c[i].name, sizeof c[i].name, "c%u", i);
        c[i].prio = 10 + (uint32_t)(rnd() % 4) * 10;
        c[i].period_ns = period;
        c[i].deadline_ns = period - (rnd() % 4) * period / 8;
        c[i].wcet_cycles = 5 + rnd() % (e->job_max / 4);
    }
    return n;
}

static uint64_t gcd(uint64_t a, uint64_t b) { while (b) { uint64_t t = a % b; a = b; b = t; } return a; }
static uint64_t hyper(const qcel_contract_def *c, unsigned n)
{
    uint64_t h = 1;
    unsigned i;
    for (i = 0; i < n; i++) h = h / gcd(h, c[i].period_ns) * c[i].period_ns;
    return h;
}

/* The reference simulator must not see a miss anywhere in a configuration the check accepted. */
static int sim_clean(const qcel_env *e, const qcel_contract_def *c, unsigned n, const qcel_cfg *cfg)
{
    uint64_t ph[QCEL_MAX_CONTRACTS] = { 0 }, h = hyper(c, n);
    unsigned i, trial;
    for (trial = 0; trial < 6; trial++) {
        for (i = 0; i < n; i++) ph[i] = trial == 0 ? 0 : (rnd() % (c[i].period_ns + 1));
        if (qcel_refsim(e, c, n, cfg, ph, 2 * h, NULL) != 0) return 0;
    }
    return 1;
}

int main(void)
{
    unsigned round, sim_sees_miss = 0, accepted = 0, refused = 0, plans = 0, plan_refused = 0, step_total = 0;
    qcel_admit_why w;

    /* a worked example with the refusal text of the design notes */
    {
        qcel_env e = { 1000000000ull, 100, 8, 4, 4000 };
        qcel_contract_def c = { "ctl-loop", 50, 10000000ull, 10000000ull, 1000 };
        qcel_cfg ok = { 1, 1, 2000, 0 }, bad = { 1, 1, 2000, 10000000ull };
        CHECK(qcel_admit_check(&e, &c, 1, &ok, &w) == QCEL_OK);
        CHECK(qcel_admit_check(&e, &c, 1, &bad, &w) == QCEL_E_UNSCHED);
        CHECK(w.contract == 0 && strstr(w.text, "contract ctl-loop (period 10000 us) would miss") != NULL);
        bad = ok; bad.max_job_cycles = 500;
        CHECK(qcel_admit_check(&e, &c, 1, &bad, &w) == QCEL_E_UNSCHED && w.code == QCEL_WHY_JOB_TOO_BIG && strstr(w.text, "ctl-loop"));
        bad = ok; bad.clk_div = 0;
        CHECK(qcel_admit_check(&e, &c, 1, &bad, &w) == QCEL_E_INVAL);
        CHECK(qcel_admit_check(NULL, &c, 1, &ok, &w) == QCEL_E_INVAL);
        CHECK(qcel_cycles_to_ns(1000, 2, 1000000000ull) == 2000); /* T4-ok: model-time arithmetic, no clock */
        CHECK(qcel_cycles_to_ns(UINT64_MAX, 8, 1000000000ull) == UINT64_MAX); /* T4-ok: model-time arithmetic, no clock */
        CHECK(qcel_cycles_to_ns(1, 1, 3) == 333333334ull); /* rounds up */ /* T4-ok: model-time arithmetic, no clock */
    }

    for (round = 0; round < 20000; round++) {
        qcel_env e = make_env();
        qcel_contract_def c[QCEL_MAX_CONTRACTS];
        unsigned n = make_contracts(c, &e);
        qcel_cfg a = make_cfg(&e), b = make_cfg(&e);
        unsigned k;
        int rc = qcel_admit_check(&e, c, n, &b, &w);

        if (rc == QCEL_OK) {
            accepted++;
            CHECK(sim_clean(&e, c, n, &b)); /* the safety property: accepted means no miss */
        } else {
            refused++;
            if (!sim_clean(&e, c, n, &b)) sim_sees_miss++; /* the simulator is able to see misses at all */
            CHECK(rc == QCEL_E_UNSCHED && w.contract >= 0 && w.contract < (int)n && strstr(w.text, c[w.contract].name) != NULL);
        }

        {
            qcel_ctl_cfg ca, cb, cs[QCEL_CTL_MAX_STEPS];
            unsigned nc, bad = 0;
            qcel_cfg prev = a;
            ca.clk_div = a.clk_div; ca.queue_depth = a.queue_depth; ca.max_job_cycles = a.max_job_cycles; ca.batch_window = a.batch_window_ns;
            cb.clk_div = b.clk_div; cb.queue_depth = b.queue_depth; cb.max_job_cycles = b.max_job_cycles; cb.batch_window = b.batch_window_ns;
            nc = qcel_cfg_plan(&ca, &cb, cs);
            CHECK(nc <= QCEL_CTL_MAX_STEPS);
            for (k = 0; k < nc && !bad; k++) {
                qcel_cfg st;
                unsigned diff;
                st.clk_div = cs[k].clk_div; st.queue_depth = cs[k].queue_depth;
                st.max_job_cycles = cs[k].max_job_cycles; st.batch_window_ns = cs[k].batch_window;
                diff = (st.clk_div != prev.clk_div) + (st.queue_depth != prev.queue_depth) +
                       (st.max_job_cycles != prev.max_job_cycles) + (st.batch_window_ns != prev.batch_window_ns);
                CHECK(diff == 1);                                          /* one knob per step */
                rc = qcel_admit_check(&e, c, n, &st, &w);
                if (rc == QCEL_OK) CHECK(sim_clean(&e, c, n, &st));        /* an admitted step: the simulator agrees */
                else { bad = 1; CHECK(rc == QCEL_E_UNSCHED && w.contract >= 0 && strstr(w.text, c[w.contract].name) != NULL); }
                prev = st;
            }
            if (!bad) { plans++; step_total += nc; CHECK(nc == 0 ? memcmp(&a, &b, sizeof a) == 0 : memcmp(&prev, &b, sizeof b) == 0); }
            else plan_refused++;
        }
    }
    CHECK(sim_sees_miss > 500 && accepted > 500 && refused > 500 && plans > 300 && plan_refused > 300 && step_total > 300);
    printf("modes: ok (%u configs accepted and simulated clean, %u refused with the contract named, %u of those the simulator also shows missing; %u plans (%u steps) all clean, %u refused)\n",
           accepted, refused, sim_sees_miss, plans, step_total, plan_refused);
    return 0;
}
