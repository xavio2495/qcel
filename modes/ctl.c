#include "ctl.h"
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

const char *qcel_src_name(int src)
{
    switch (src) {
    case QCEL_SRC_OPERATOR: return "operator";
    case QCEL_SRC_MACHINE: return "machine";
    case QCEL_SRC_POWER: return "power";
    case QCEL_SRC_THERMAL: return "thermal";
    }
    return "unknown";
}

void qcel_cfg_of(qcel_ctl_cfg *out, const qcel_mode *m)
{
    out->clk_div = m->clk_div;
    out->queue_depth = m->queue_depth;
    out->max_job_cycles = m->max_job_cycles;
    out->batch_window = m->batch_window;
}

/* ---- transition plan ---- */

unsigned qcel_cfg_plan(const qcel_ctl_cfg *from, const qcel_ctl_cfg *to, qcel_ctl_cfg steps[QCEL_CTL_MAX_STEPS])
{
    qcel_ctl_cfg cur = *from;
    unsigned n = 0;

    /* Each knob changes at most once, so there are at most four steps. Everything that relieves the system comes
       first (a shorter longest job, a faster clock, a shallower queue, a shorter batch window), then what costs
       capacity: the slower clock, and last the longer job limit, deeper queue and longer batch window. This keeps
       "shrink the job limit before slowing the clock" and "speed the clock before growing the queue or batch". */
    if (to->max_job_cycles < cur.max_job_cycles) { cur.max_job_cycles = to->max_job_cycles; steps[n++] = cur; }
    if (to->clk_div < cur.clk_div) { cur.clk_div = to->clk_div; steps[n++] = cur; }
    if (to->queue_depth < cur.queue_depth) { cur.queue_depth = to->queue_depth; steps[n++] = cur; }
    if (to->batch_window < cur.batch_window) { cur.batch_window = to->batch_window; steps[n++] = cur; }
    if (to->clk_div > cur.clk_div) { cur.clk_div = to->clk_div; steps[n++] = cur; }
    if (to->max_job_cycles > cur.max_job_cycles) { cur.max_job_cycles = to->max_job_cycles; steps[n++] = cur; }
    if (to->queue_depth > cur.queue_depth) { cur.queue_depth = to->queue_depth; steps[n++] = cur; }
    if (to->batch_window > cur.batch_window) { cur.batch_window = to->batch_window; steps[n++] = cur; }
    return n;
}

/* ---- the controller ---- */

static void logf_(qcel_ctl *c, int level, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void logf_(qcel_ctl *c, int level, const char *fmt, ...)
{
    char t[QCEL_CTL_WHY + 96];
    va_list ap;
    if (!c->ops.log) return;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    c->ops.log(c->ops.ctx, level, t);
}

static int find_idx(const qcel_modefile *mf, const char *name)
{
    unsigned i;
    for (i = 0; i < mf->n_modes; i++)
        if (!strcmp(mf->mode[i].name, name)) return (int)i;
    return -1;
}

static void set_refused(qcel_ctl *c, const char *mode, const char *why)
{
    snprintf(c->refused, sizeof c->refused, "%s: %s", mode, why);
    c->n_refused++;
}

static int admit_all(qcel_ctl *c, const qcel_ctl_cfg *steps, unsigned n, char *why, size_t cap)
{
    unsigned i;
    why[0] = '\0';
    if (!c->ops.admit) return 0;
    for (i = 0; i < n; i++) {
        int rc = c->ops.admit(c->ops.ctx, &steps[i], why, cap);
        if (rc) {
            if (!why[0]) snprintf(why, cap, "admission refused (%d)", rc);
            return rc;
        }
    }
    return 0;
}

static void note_tick(qcel_ctl *c, uint64_t tick)
{
    if (tick > c->tick) c->tick = tick;       /* ticks never run backwards */
}

static unsigned recent_switches(const qcel_ctl *c, uint32_t window)
{
    unsigned i, n = c->nhist < QCEL_CTL_HIST ? c->nhist : QCEL_CTL_HIST, cnt = 0;
    for (i = 0; i < n; i++)
        if (c->tick - c->hist[i] < window) cnt++;
    return cnt;
}

/* Brings the mode in force in line with the demands. 0: in line (or switched); -EAGAIN: held back by the dwell
   time or the rate limit, to be retried; -EBUSY: refused by the admission check (c->refused says why);
   -EIO: the server could not apply a step. */
static int settle(qcel_ctl *c)
{
    const qcel_modefile *mf = c->mf;
    const qcel_md_policy *po = &mf->policy;
    int src = -1, s, forced, rc;
    unsigned want, k, nsteps;
    qcel_ctl_cfg target, steps[QCEL_CTL_MAX_STEPS];
    char why[QCEL_CTL_WHY];
    int admitted;

    for (s = QCEL_SRC_N - 1; s >= 0; s--)
        if (c->dem_set[s]) { src = s; break; }
    if (src >= 0) {
        want = c->dem_mode[src];
    } else {                                  /* nothing demands anything: back to the default */
        int d = mf->has_policy && po->default_mode[0] ? find_idx(mf, po->default_mode) : -1;
        if (d < 0) d = find_idx(mf, "balanced");
        want = (unsigned)(d < 0 ? 0 : d);
        src = QCEL_SRC_OPERATOR;
    }
    if (want == c->cur) {
        c->reason = src;                      /* same mode, now wanted by a stronger (or weaker) input */
        return 0;
    }
    forced = src == QCEL_SRC_THERMAL || src == QCEL_SRC_POWER;

    if (!forced && mf->has_policy) {
        if (po->has_dwell && c->n_switch > 0 && c->tick - c->last_switch < po->dwell) {
            if (!c->deferred_logged) {
                logf_(c, QCEL_LOG_INFO, "switch to %s held back: dwell time (%s)", mf->mode[want].name, qcel_src_name(src));
                c->deferred_logged = 1;
            }
            return -EAGAIN;
        }
        if (po->has_rate) {
            uint32_t cap = po->rate_max < QCEL_CTL_HIST ? po->rate_max : QCEL_CTL_HIST;
            if (recent_switches(c, po->rate_window) >= cap) {
                if (!c->deferred_logged) {
                    logf_(c, QCEL_LOG_WARN, "switch to %s held back: rate limit (%s)", mf->mode[want].name, qcel_src_name(src));
                    c->deferred_logged = 1;
                }
                return -EAGAIN;
            }
        }
    }

    qcel_cfg_of(&target, &mf->mode[want]);
    nsteps = qcel_cfg_plan(&c->cfg, &target, steps);
    admitted = admit_all(c, steps, nsteps, why, sizeof why) == 0;
    if (!admitted) {
        if (!forced) {
            set_refused(c, mf->mode[want].name, why);
            logf_(c, QCEL_LOG_WARN, "switch to %s (%s) refused: %s", mf->mode[want].name, qcel_src_name(src), c->refused + strlen(mf->mode[want].name) + 2);
            return -EBUSY;
        }
        /* a forced mode cannot be refused: shed best-effort work, look again, and if it still breaks a contract
           say so loudly instead of running degraded in silence */
        {
            unsigned n = 0;
            if (c->ops.shed && c->ops.shed(c->ops.ctx, &n) == 0 && n) c->n_shed += n;
            logf_(c, QCEL_LOG_WARN, "forced switch to %s (%s): %s; best-effort work shed", mf->mode[want].name, qcel_src_name(src), why);
        }
        admitted = admit_all(c, steps, nsteps, why, sizeof why) == 0;
        if (!admitted) {
            c->n_risk++;
            logf_(c, QCEL_LOG_ERROR, "forced switch to %s (%s) breaks a contract: %s", mf->mode[want].name, qcel_src_name(src), why);
            if (c->ops.at_risk) c->ops.at_risk(c->ops.ctx, why);
        }
        c->n_forced++;
    }

    for (k = 0; k < nsteps; k++) {
        rc = c->ops.apply ? c->ops.apply(c->ops.ctx, &steps[k]) : 0;
        if (rc) {
            unsigned b;
            set_refused(c, mf->mode[want].name, "the server could not apply the change");
            logf_(c, QCEL_LOG_ERROR, "switch to %s (%s): applying step %s failed; rolling back", mf->mode[want].name, qcel_src_name(src), k ? "after the first" : "one");
            for (b = k; b > 0; b--)
                if (c->ops.apply) (void)c->ops.apply(c->ops.ctx, b == 1 ? &c->cfg : &steps[b - 2]);
            if (k == 0) return -EIO;
            return -EIO;
        }
    }
    if (nsteps) c->cfg = steps[nsteps - 1];
    logf_(c, QCEL_LOG_INFO, "mode %s -> %s (reason %s)", mf->mode[c->cur].name, mf->mode[want].name, qcel_src_name(src));
    c->cur = want;
    c->reason = src;
    c->seq++;
    c->n_switch++;
    c->last_switch = c->tick;
    c->hist[c->nhist % QCEL_CTL_HIST] = c->tick;
    c->nhist++;
    c->deferred_logged = 0;
    return 0;
}

int qcel_ctl_init(qcel_ctl *c, const qcel_modefile *mf, const qcel_ctl_ops *ops, uint64_t tick)
{
    int d;
    char why[QCEL_CTL_WHY];

    if (!c) return -EINVAL;
    memset(c, 0, sizeof *c);
    if (!mf || !ops || mf->n_modes == 0) return -EINVAL;
    c->mf = mf;
    c->ops = *ops;
    c->tick = tick;
    c->last_switch = tick;
    d = mf->has_policy && mf->policy.default_mode[0] ? find_idx(mf, mf->policy.default_mode) : -1;
    if (d < 0) d = find_idx(mf, "balanced");
    c->cur = (unsigned)(d < 0 ? 0 : d);
    c->reason = QCEL_SRC_OPERATOR;
    qcel_cfg_of(&c->cfg, &mf->mode[c->cur]);
    if (c->ops.apply) {
        int rc = c->ops.apply(c->ops.ctx, &c->cfg);
        if (rc) return rc > 0 ? -rc : rc;
    }
    if (c->ops.admit && c->ops.admit(c->ops.ctx, &c->cfg, why, sizeof why) != 0) {
        c->n_risk++;
        logf_(c, QCEL_LOG_ERROR, "the starting mode %s breaks a contract: %s", mf->mode[c->cur].name, why);
        if (c->ops.at_risk) c->ops.at_risk(c->ops.ctx, why);
    }
    logf_(c, QCEL_LOG_INFO, "starting in mode %s", mf->mode[c->cur].name);
    return 0;
}

int qcel_ctl_operator(qcel_ctl *c, const char *mode, uint64_t tick)
{
    int idx, rc, had;
    unsigned prev;

    if (!c || !mode || !qcel_modes_name_ok(mode)) return -EINVAL;
    idx = find_idx(c->mf, mode);
    if (idx < 0) return -ENOENT;
    note_tick(c, tick);
    c->blocked = 0;
    had = c->dem_set[QCEL_SRC_OPERATOR];
    prev = c->dem_mode[QCEL_SRC_OPERATOR];
    c->dem_set[QCEL_SRC_OPERATOR] = 1;
    c->dem_mode[QCEL_SRC_OPERATOR] = (unsigned)idx;
    rc = settle(c);
    if (rc == -EAGAIN) {                       /* an operator wants an answer now, not a promise */
        set_refused(c, c->mf->mode[idx].name, "held back (dwell time or rate limit); try again later");
        c->deferred_logged = 0;
        rc = -EBUSY;
    }
    if (rc) {                                  /* a refused request leaves no standing demand */
        c->dem_set[QCEL_SRC_OPERATOR] = had;
        c->dem_mode[QCEL_SRC_OPERATOR] = prev;
        return rc;
    }
    /* the operator's request stands unless a stronger input holds the mode; it is only recorded */
    return 0;
}

int qcel_ctl_machine(qcel_ctl *c, const char *state, uint64_t tick)
{
    unsigned i;
    int idx = -1, rc;

    if (!c || !state || !qcel_modes_token_ok(state)) return -EINVAL;
    note_tick(c, tick);
    c->blocked = 0;
    if (c->mf->has_policy)
        for (i = 0; i < c->mf->policy.n_machine; i++)
            if (!strcmp(c->mf->policy.machine[i].state, state)) idx = find_idx(c->mf, c->mf->policy.machine[i].mode);
    c->dem_set[QCEL_SRC_MACHINE] = idx >= 0;
    c->dem_mode[QCEL_SRC_MACHINE] = idx >= 0 ? (unsigned)idx : 0;
    rc = settle(c);
    if (rc == -EBUSY) c->dem_set[QCEL_SRC_MACHINE] = 0;    /* refused: do not retry every tick */
    return rc == -EAGAIN ? 0 : rc;
}

/* Asks again for a switch that was held back. A refusal is not repeated until an input changes. */
static void retry(qcel_ctl *c)
{
    if (c->blocked) return;
    if (settle(c) == -EBUSY) c->blocked = 1;
}

static void set_hot(qcel_ctl *c, int hot, uint64_t tick)
{
    const qcel_modefile *mf = c->mf;
    int idx;

    note_tick(c, tick);
    c->blocked = 0;
    if (!mf->has_policy || !mf->policy.has_thermal) { c->n_ignored++; return; }
    idx = find_idx(mf, mf->policy.thermal_mode);
    if (idx < 0) { c->n_ignored++; return; }
    c->hot = hot ? 1 : 0;
    c->dem_set[QCEL_SRC_THERMAL] = c->hot;
    c->dem_mode[QCEL_SRC_THERMAL] = (unsigned)idx;
    (void)settle(c);
}

void qcel_ctl_thermal(qcel_ctl *c, uint32_t temp_mc, uint64_t tick)
{
    const qcel_md_policy *po;
    if (!c) return;
    note_tick(c, tick);
    if (!c->mf->has_policy || !c->mf->policy.has_thermal) { c->n_ignored++; return; }
    po = &c->mf->policy;
    if (!c->hot && temp_mc >= po->thermal_enter) set_hot(c, 1, tick);
    else if (c->hot && temp_mc <= po->thermal_exit) set_hot(c, 0, tick);
    else retry(c);                            /* inside the band: nothing changes, but a held-back switch may now go */
}

void qcel_ctl_thermal_flag(qcel_ctl *c, int hot, uint64_t tick)
{
    if (!c) return;
    if ((hot ? 1 : 0) == c->hot) { note_tick(c, tick); retry(c); return; }
    set_hot(c, hot, tick);
}

void qcel_ctl_power(qcel_ctl *c, int on_battery, uint64_t tick)
{
    const qcel_modefile *mf;
    int idx;

    if (!c) return;
    mf = c->mf;
    note_tick(c, tick);
    c->blocked = 0;
    idx = mf->has_policy && mf->policy.battery_mode[0] ? find_idx(mf, mf->policy.battery_mode) : -1;
    if (idx < 0) { c->n_ignored++; return; }
    c->battery = on_battery ? 1 : 0;
    c->dem_set[QCEL_SRC_POWER] = c->battery;
    c->dem_mode[QCEL_SRC_POWER] = (unsigned)idx;
    (void)settle(c);
}

void qcel_ctl_tick(qcel_ctl *c, uint64_t tick)
{
    if (!c) return;
    note_tick(c, tick);
    retry(c);
}

int qcel_ctl_status(const qcel_ctl *c, char *buf, size_t cap)
{
    int n;
    if (!c || !buf || !cap) return -1;
    n = snprintf(buf, cap, "mode=%s reason=%s since=%llu refused=%s\n", c->mf->mode[c->cur].name, qcel_src_name(c->reason),
                 (unsigned long long)c->seq, c->refused[0] ? c->refused : "none");
    if (n < 0 || (size_t)n >= cap) { buf[0] = '\0'; return -1; }
    return n;
}

int qcel_ctl_profile(const qcel_ctl *c, const char *type, char *buf, size_t cap)
{
    const qcel_mode *m;
    const qcel_md_profile *p = NULL;
    unsigned i;
    uint64_t job, batch;
    const char *pool, *variant;
    int n;

    if (!c || !type || !buf || !cap) return -EINVAL;
    m = &c->mf->mode[c->cur];
    for (i = 0; i < c->mf->n_profiles; i++)
        if (!strcmp(c->mf->profile[i].type, type) && !strcmp(c->mf->profile[i].mode, m->name)) p = &c->mf->profile[i];
    if (!p) return -ENOENT;
    job = p->has_max_job_cycles ? p->max_job_cycles : m->max_job_cycles;
    batch = p->has_batch_window ? p->batch_window : m->batch_window;
    pool = p->has_dma_pool ? p->dma_pool : m->dma_pool;
    variant = p->has_variant ? p->variant : m->variant;
    n = snprintf(buf, cap, "type = %s\nmode = %s\naccel.max_job_cycles = %llu\naccel.batch_window = %llu\naccel.dma_pool = %s\nadvice.variant = %s\n",
                 type, m->name, (unsigned long long)job, (unsigned long long)batch, pool[0] ? pool : "-", variant[0] ? variant : "-");
    if (n < 0 || (size_t)n >= cap) { buf[0] = '\0'; return -EINVAL; }
    return n;
}
