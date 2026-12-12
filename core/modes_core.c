#include "modes_core.h"
#include "sched.h"
#include <stdio.h>
#include <string.h>

uint64_t qcel_cycles_to_ns(uint64_t cycles, uint32_t clk_div, uint64_t f_hz)
{
    uint64_t x, q, r, ns, frac;
    if (f_hz == 0 || f_hz > 10000000000ull || clk_div == 0) return UINT64_MAX;
    if (clk_div != 0 && cycles > UINT64_MAX / clk_div) return UINT64_MAX;
    x = cycles * clk_div;
    q = x / f_hz; r = x % f_hz;
    if (q > UINT64_MAX / 1000000000ull) return UINT64_MAX;
    ns = q * 1000000000ull;
    frac = (r * 1000000000ull + f_hz - 1) / f_hz; /* r < f_hz <= 1e10, so r * 1e9 < 1e19 fits */
    if (ns > UINT64_MAX - frac) return UINT64_MAX;
    return ns + frac;
}

static int env_ok(const qcel_env *e)
{
    return e && e->f_hz >= 1 && e->f_hz <= 10000000000ull && e->clk_div_max >= 1 && e->clk_div_max <= 8 &&
           e->depth_max >= 1 && e->depth_max <= 64 && e->job_max >= 1;
}

static int cfg_ok(const qcel_env *e, const qcel_cfg *c)
{
    return c && c->clk_div >= 1 && c->clk_div <= e->clk_div_max && c->queue_depth >= 1 && c->queue_depth <= e->depth_max &&
           c->max_job_cycles >= 1 && c->max_job_cycles <= e->job_max && c->batch_window_ns <= 10000000000ull;
}

uint64_t qcel_cfg_blocking_ns(const qcel_env *env, const qcel_cfg *cfg)
{
    uint64_t cycles, ns;
    if (cfg->queue_depth == 1) {
        if (cfg->max_job_cycles > UINT64_MAX - env->ring_overhead_cycles) return UINT64_MAX;
        cycles = cfg->max_job_cycles + env->ring_overhead_cycles;
    } else {
        if (cfg->max_job_cycles > UINT64_MAX / cfg->queue_depth) return UINT64_MAX;
        cycles = cfg->max_job_cycles * cfg->queue_depth;
    }
    ns = qcel_cycles_to_ns(cycles, cfg->clk_div, env->f_hz);
    if (ns > UINT64_MAX - cfg->batch_window_ns) return UINT64_MAX;
    return ns + cfg->batch_window_ns;
}

static void wset(qcel_admit_why *w, int code, int idx)
{
    if (!w) return;
    w->code = code; w->contract = idx;
}

int qcel_admit_check(const qcel_env *env, const qcel_contract_def *c, unsigned n, const qcel_cfg *cfg, qcel_admit_why *w)
{
    qcel_task t[QCEL_MAX_CONTRACTS];
    uint64_t b_ns;
    unsigned i;

    if (w) { memset(w, 0, sizeof *w); w->contract = -1; }
    if (!env_ok(env) || !cfg || (n && !c) || n > QCEL_MAX_CONTRACTS) return QCEL_E_INVAL;
    if (!cfg_ok(env, cfg)) {
        wset(w, QCEL_WHY_RANGE, -1);
        if (w) snprintf(w->text, sizeof w->text, "configuration out of range");
        return QCEL_E_INVAL;
    }
    for (i = 0; i < n; i++) {
        if (c[i].period_ns == 0 || c[i].deadline_ns == 0 || c[i].deadline_ns > c[i].period_ns || c[i].wcet_cycles == 0 ||
            memchr(c[i].name, 0, sizeof c[i].name) == NULL) {
            wset(w, QCEL_WHY_BAD_CONTRACT, (int)i);
            if (w) snprintf(w->text, sizeof w->text, "contract %.23s is not valid", c[i].name[sizeof c[i].name - 1] ? "?" : c[i].name);
            return QCEL_E_INVAL;
        }
        if (c[i].wcet_cycles > cfg->max_job_cycles) {
            wset(w, QCEL_WHY_JOB_TOO_BIG, (int)i);
            if (w) snprintf(w->text, sizeof w->text, "contract %.23s (period %llu us) would miss: its job (%llu cycles) exceeds the max job size (%llu)",
                            c[i].name, (unsigned long long)(c[i].period_ns / 1000), (unsigned long long)c[i].wcet_cycles,
                            (unsigned long long)cfg->max_job_cycles);
            return QCEL_E_UNSCHED;
        }
        t[i].cost = qcel_cycles_to_ns(c[i].wcet_cycles, cfg->clk_div, env->f_hz);
        t[i].period = c[i].period_ns; t[i].deadline = c[i].deadline_ns; t[i].prio = c[i].prio;
        if (t[i].cost == UINT64_MAX) {
            wset(w, QCEL_WHY_MISS, (int)i);
            if (w) snprintf(w->text, sizeof w->text, "contract %.23s (period %llu us) would miss: its job time overflows", c[i].name, (unsigned long long)(c[i].period_ns / 1000));
            return QCEL_E_UNSCHED;
        }
    }
    b_ns = qcel_cfg_blocking_ns(env, cfg);
    for (i = 0; i < n; i++) {
        uint64_t r = 0;
        if (b_ns == UINT64_MAX || qcel_response_time_b(t, n, i, b_ns, &r) != QCEL_OK) {
            wset(w, QCEL_WHY_MISS, (int)i);
            if (w) snprintf(w->text, sizeof w->text, "contract %.23s (period %llu us) would miss: worst-case response exceeds its deadline of %llu us",
                            c[i].name, (unsigned long long)(c[i].period_ns / 1000), (unsigned long long)(c[i].deadline_ns / 1000));
            return QCEL_E_UNSCHED;
        }
    }
    return QCEL_OK;
}

/* One knob at a time, in the safe order. */
enum { K_JOB_DOWN, K_CLK_FAST, K_DEPTH_DOWN, K_BATCH_DOWN, K_CLK_SLOW, K_JOB_UP, K_DEPTH_UP, K_BATCH_UP, K_N };

int qcel_plan_transition(const qcel_env *env, const qcel_contract_def *c, unsigned n, const qcel_cfg *a, const qcel_cfg *b,
                         qcel_cfg steps[QCEL_MAX_STEPS], unsigned *n_steps, qcel_admit_why *w)
{
    qcel_cfg cur;
    int k, rc;
    if (n_steps) *n_steps = 0;
    if (!env_ok(env) || !a || !b || !steps || !n_steps) return QCEL_E_INVAL;
    if (!cfg_ok(env, a) || !cfg_ok(env, b)) {
        if (w) { memset(w, 0, sizeof *w); w->code = QCEL_WHY_RANGE; w->contract = -1; snprintf(w->text, sizeof w->text, "configuration out of range"); }
        return QCEL_E_INVAL;
    }
    cur = *a;
    /* the endpoint must be admissible on its own; the start is the configuration already running */
    rc = qcel_admit_check(env, c, n, b, w);
    if (rc) return rc;
    for (k = 0; k < K_N; k++) {
        qcel_cfg next = cur;
        switch (k) {
        case K_JOB_DOWN:   if (b->max_job_cycles < cur.max_job_cycles) next.max_job_cycles = b->max_job_cycles; break;
        case K_CLK_FAST:   if (b->clk_div < cur.clk_div) next.clk_div = b->clk_div; break;
        case K_DEPTH_DOWN: if (b->queue_depth < cur.queue_depth) next.queue_depth = b->queue_depth; break;
        case K_BATCH_DOWN: if (b->batch_window_ns < cur.batch_window_ns) next.batch_window_ns = b->batch_window_ns; break;
        case K_CLK_SLOW:   if (b->clk_div > cur.clk_div) next.clk_div = b->clk_div; break;
        case K_JOB_UP:     if (b->max_job_cycles > cur.max_job_cycles) next.max_job_cycles = b->max_job_cycles; break;
        case K_DEPTH_UP:   if (b->queue_depth > cur.queue_depth) next.queue_depth = b->queue_depth; break;
        default:           if (b->batch_window_ns > cur.batch_window_ns) next.batch_window_ns = b->batch_window_ns; break;
        }
        if (!memcmp(&next, &cur, sizeof cur)) continue;
        rc = qcel_admit_check(env, c, n, &next, w);
        if (rc) return rc;
        if (*n_steps >= QCEL_MAX_STEPS) return QCEL_E_2BIG;
        steps[(*n_steps)++] = next;
        cur = next;
    }
    return QCEL_OK;
}

/* ---- reference simulator ---- */

uint64_t qcel_refsim_events;
#define SIM_MAX_JOBS QCEL_SIM_MAX_JOBS

static uint64_t gcd64(uint64_t a, uint64_t b) { while (b) { uint64_t t = a % b; a = b; b = t; } return a; }

int qcel_hyperperiod_ns(const qcel_contract_def *c, unsigned n, uint64_t cap_ns, uint64_t *out)
{
    uint64_t h = 1;
    unsigned i;
    if ((n && !c) || !out || n > QCEL_MAX_CONTRACTS) return QCEL_E_INVAL;
    for (i = 0; i < n; i++) {
        uint64_t g, step;
        if (c[i].period_ns == 0) return QCEL_E_INVAL;
        g = gcd64(h, c[i].period_ns);
        step = c[i].period_ns / g;
        if (h > UINT64_MAX / step || h * step > cap_ns) return QCEL_E_2BIG;
        h *= step;
    }
    *out = h;
    return QCEL_OK;
}

struct sj { uint64_t eligible, release, cost; int who; uint32_t prio; };

int qcel_refsim(const qcel_env *env, const qcel_contract_def *c, unsigned n, const qcel_cfg *cfg, const uint64_t *phase_ns,
                uint64_t horizon_ns, uint64_t *worst_ns)
{
    static struct sj fifo[64];
    uint64_t next_rel[QCEL_MAX_CONTRACTS], cost[QCEL_MAX_CONTRACTS], blocker_cost, t = 0, busy_until = 0;
    /* contract jobs released but not yet fed to the device; a small array suffices because a job that cannot be fed
       within its own period has already missed and the run counts it and goes on */
    static struct sj pend[256];
    unsigned fcount = 0, pcount = 0, i, total = 0;
    int misses = 0;
    int dev_running = 0;
    uint64_t events = 0;

    qcel_refsim_events = 0;

    if (!env_ok(env) || !cfg_ok(env, cfg) || (n && !c) || n > QCEL_MAX_CONTRACTS) return QCEL_E_INVAL;
    blocker_cost = qcel_cycles_to_ns(cfg->max_job_cycles, cfg->clk_div, env->f_hz);
    if (blocker_cost == UINT64_MAX || blocker_cost == 0 || horizon_ns / blocker_cost > 200000) return QCEL_E_2BIG; /* bounded work */
    for (i = 0; i < n; i++) {
        cost[i] = qcel_cycles_to_ns(c[i].wcet_cycles, cfg->clk_div, env->f_hz);
        if (cost[i] == UINT64_MAX || c[i].period_ns == 0) return QCEL_E_INVAL;
        next_rel[i] = phase_ns ? phase_ns[i] : 0;
        if (worst_ns) worst_ns[i] = 0;
        if (horizon_ns / c[i].period_ns + 1 > SIM_MAX_JOBS) return QCEL_E_2BIG;
        total += (unsigned)(horizon_ns / c[i].period_ns + 1);
        if (total > SIM_MAX_JOBS) return QCEL_E_2BIG;
    }
    for (;;) {
        uint64_t t_next = UINT64_MAX;
        int progressed;
        if (++events > QCEL_SIM_MAX_EVENTS) { qcel_refsim_events = events; return QCEL_E_2BIG; }
        /* releases up to now */
        for (i = 0; i < n; i++)
            while (next_rel[i] <= t && next_rel[i] <= horizon_ns) {
                if (pcount < sizeof pend / sizeof pend[0]) {
                    pend[pcount].release = next_rel[i];
                    pend[pcount].eligible = next_rel[i] + cfg->batch_window_ns;
                    pend[pcount].cost = cost[i]; pend[pcount].who = (int)i; pend[pcount].prio = c[i].prio;
                    pcount++;
                } else {
                    misses++; /* an unbounded backlog is a miss by any definition */
                }
                next_rel[i] += c[i].period_ns;
            }
        do { /* dispatcher: fill the device queue with the highest-priority eligible job, else a background job */
            progressed = 0;
            if (fcount < cfg->queue_depth) {
                int best = -1;
                unsigned k;
                for (k = 0; k < pcount; k++) {
                    if (pend[k].eligible > t) continue;
                    if (best < 0 || pend[k].prio > pend[best].prio || (pend[k].prio == pend[best].prio && pend[k].release < pend[best].release)) best = (int)k;
                }
                if (best >= 0) {
                    fifo[fcount++] = pend[best];
                    pend[best] = pend[--pcount];
                } else {
                    fifo[fcount].who = -1; fifo[fcount].cost = blocker_cost; fifo[fcount].release = t; fifo[fcount].prio = 0; fcount++;
                }
                progressed = 1;
            }
            if (!dev_running && fcount) { /* the device starts the head of its queue */
                dev_running = 1;
                busy_until = t + fifo[0].cost;
            }
        } while (progressed);
        /* next event: the device finishing, a release, a held job becoming eligible */
        t_next = dev_running ? busy_until : UINT64_MAX;
        for (i = 0; i < n; i++) if (next_rel[i] <= horizon_ns && next_rel[i] < t_next) t_next = next_rel[i];
        {
            unsigned k;
            for (k = 0; k < pcount; k++) if (pend[k].eligible > t && pend[k].eligible < t_next) t_next = pend[k].eligible;
        }
        {   /* done when nothing contract-related is left */
            int open = pcount > 0;
            for (i = 0; i < n; i++) if (next_rel[i] <= horizon_ns) open = 1;
            for (i = 0; i < fcount; i++) if (fifo[i].who >= 0) open = 1;
            if (!open) break;
        }
        if (t_next == UINT64_MAX) break;
        t = t_next;
        while (dev_running && busy_until <= t) { /* completions */
            struct sj done = fifo[0];
            unsigned k;
            for (k = 1; k < fcount; k++) fifo[k - 1] = fifo[k];
            fcount--;
            if (done.who >= 0) {
                uint64_t resp = busy_until - done.release;
                if (worst_ns && resp > worst_ns[done.who]) worst_ns[done.who] = resp;
                if (resp > c[done.who].deadline_ns) misses++;
            }
            if (fcount) busy_until += fifo[0].cost; else dev_running = 0;
        }
    }
    qcel_refsim_events = events;
    return misses;
}
