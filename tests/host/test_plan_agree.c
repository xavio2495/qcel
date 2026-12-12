#include "../../modes/ctl.h"
#include "../../core/modes_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The daemon plans a mode change in single-knob steps (modes/ctl.c); the server's core plans them too, and checks every
   step against the contracts (core/modes_core.c). The two must agree on the steps, or the daemon would ask for a
   transition the server then re-orders. */
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

int main(void)
{
    qcel_env env = { 1000000000ull, 200, 8, 64, 1ull << 40 };
    unsigned it, agreed = 0, same = 0;

    for (it = 0; it < 200000; it++) {
        qcel_cfg a, b, theirs[QCEL_MAX_STEPS];
        qcel_ctl_cfg ma, mb, mine[QCEL_CTL_MAX_STEPS];
        unsigned nt = 0, nm, i;
        qcel_admit_why w;
        int rc;

        a.clk_div = 1 + (uint32_t)(rnd() % 8); a.queue_depth = 1 + (uint32_t)(rnd() % 4);
        a.max_job_cycles = 1 + rnd() % 4 * 100000; a.batch_window_ns = rnd() % 3 * 1000000;
        b.clk_div = 1 + (uint32_t)(rnd() % 8); b.queue_depth = 1 + (uint32_t)(rnd() % 4);
        b.max_job_cycles = 1 + rnd() % 4 * 100000; b.batch_window_ns = rnd() % 3 * 1000000;
        ma.clk_div = a.clk_div; ma.queue_depth = a.queue_depth; ma.max_job_cycles = a.max_job_cycles; ma.batch_window = a.batch_window_ns;
        mb.clk_div = b.clk_div; mb.queue_depth = b.queue_depth; mb.max_job_cycles = b.max_job_cycles; mb.batch_window = b.batch_window_ns;

        nm = qcel_cfg_plan(&ma, &mb, mine);
        rc = qcel_plan_transition(&env, NULL, 0, &a, &b, theirs, &nt, &w);
        CHECK(rc == 0);
        CHECK(nt == nm);
        for (i = 0; i < nm; i++)
            CHECK(theirs[i].clk_div == mine[i].clk_div && theirs[i].queue_depth == mine[i].queue_depth &&
                  theirs[i].max_job_cycles == mine[i].max_job_cycles && theirs[i].batch_window_ns == mine[i].batch_window);
        agreed++;
        same += nm == 0;
    }
    printf("plan_agree: ok (%u random config pairs, identical single-knob steps in the same order; %u were no-ops)\n", agreed, same);
    return 0;
}
