#include "../../modes/ctl.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

/* ---- a fake server: records what the controller asks of it ---- */
typedef struct {
    qcel_ctl_cfg applied[64];
    unsigned n_applied;
    unsigned admits, sheds, risks, logs, errors;
    uint64_t max_job;          /* admit refuses a job limit above this (a contract's bound), 0 = no limit */
    uint64_t max_batch;        /* ... and a batch window above this */
    unsigned shed_fixes;       /* shedding lowers max_job to this limit when non-zero */
    int fail_apply_at;         /* the Nth apply call returns an error (1-based), 0 = never */
    unsigned apply_calls;
    char last_risk[QCEL_CTL_WHY];
    char last_log[256];
} fake;

static int f_admit(void *ctx, const qcel_ctl_cfg *cfg, char *why, size_t cap)
{
    fake *f = ctx;
    f->admits++;
    if (f->max_job && cfg->max_job_cycles > f->max_job) { snprintf(why, cap, "contract ctl-loop (period 10 ms) would miss: job limit %llu", (unsigned long long)cfg->max_job_cycles); return 1; }
    if (f->max_batch && cfg->batch_window > f->max_batch) { snprintf(why, cap, "contract ctl-loop (period 10 ms) would miss: batch window exceeds deadline"); return 1; }
    return 0;
}
static int f_apply(void *ctx, const qcel_ctl_cfg *cfg)
{
    fake *f = ctx;
    f->apply_calls++;
    if (f->fail_apply_at && f->apply_calls == (unsigned)f->fail_apply_at) return EIO;
    if (f->n_applied < 64) f->applied[f->n_applied++] = *cfg;
    return 0;
}
static int f_shed(void *ctx, unsigned *n)
{
    fake *f = ctx;
    f->sheds++;
    *n = 3;
    if (f->shed_fixes) f->max_job = 0, f->max_batch = 0;
    return 0;
}
static void f_risk(void *ctx, const char *why) { fake *f = ctx; f->risks++; snprintf(f->last_risk, sizeof f->last_risk, "%s", why); }
static void f_log(void *ctx, int level, const char *msg)
{
    fake *f = ctx;
    f->logs++;
    if (level == QCEL_LOG_ERROR) f->errors++;
    snprintf(f->last_log, sizeof f->last_log, "%s", msg);
}

static const char *modes_part =
    "[mode.eco]\naccel.clk_div = 8\naccel.queue_depth = 1\naccel.max_job_cycles = 300_000\n"
    "[profile.vision_t.quiet]\naccel.max_job_cycles = 400_000\naccel.batch_window = \"0\"\n";
static const char *policy_part =
    "thermal.enter = 70000\nthermal.exit = 60000\nthermal.mode = \"quiet\"\n"
    "power.battery = \"eco\"\ndefault = \"balanced\"\n"
    "machine.carrying = \"deadline-first\"\n";

static qcel_modefile mf;
static fake fk;
static qcel_ctl ctl;

/* extra: more [policy] keys, such as "dwell = 3\n" */
static void setup(const char *extra)
{
    static char text[4096];
    unsigned line;
    qcel_ctl_ops ops = { &fk, f_admit, f_apply, f_shed, f_risk, f_log };
    snprintf(text, sizeof text, "%s[policy]\n%s%s", modes_part, extra ? extra : "", policy_part);
    CHECK(qcel_modes_load(text, strlen(text), &mf, &line) == QCEL_MD_OK);
    memset(&fk, 0, sizeof fk);
    CHECK(qcel_ctl_init(&ctl, &mf, &ops, 0) == 0);
}

static const char *cur(void) { return mf.mode[ctl.cur].name; }

/* ---- the transition plan ---- */
static int rank_of(const qcel_ctl_cfg *a, const qcel_ctl_cfg *b)
{
    if (a->max_job_cycles != b->max_job_cycles) return b->max_job_cycles < a->max_job_cycles ? 0 : 5;   /* shrink first, grow later */
    if (a->clk_div != b->clk_div) return b->clk_div < a->clk_div ? 1 : 4;                              /* speed early, slow later */
    if (a->queue_depth != b->queue_depth) return b->queue_depth < a->queue_depth ? 2 : 6;
    return b->batch_window < a->batch_window ? 3 : 7;
}

static void plan(void)
{
    unsigned it;
    for (it = 0; it < 100000; it++) {
        qcel_ctl_cfg a, b, st[QCEL_CTL_MAX_STEPS], prev;
        unsigned n, i;
        int last = -1, same = 0;
        a.clk_div = 1 + (unsigned)(rnd() % 8); a.queue_depth = 1 + (unsigned)(rnd() % 4); a.max_job_cycles = 1 + rnd() % 3; a.batch_window = rnd() % 3;
        b.clk_div = 1 + (unsigned)(rnd() % 8); b.queue_depth = 1 + (unsigned)(rnd() % 4); b.max_job_cycles = 1 + rnd() % 3; b.batch_window = rnd() % 3;
        n = qcel_cfg_plan(&a, &b, st);
        same = a.clk_div == b.clk_div && a.queue_depth == b.queue_depth && a.max_job_cycles == b.max_job_cycles && a.batch_window == b.batch_window;
        CHECK(n <= QCEL_CTL_MAX_STEPS && (n == 0) == same);
        prev = a;
        for (i = 0; i < n; i++) {
            unsigned diff = (prev.clk_div != st[i].clk_div) + (prev.queue_depth != st[i].queue_depth) +
                            (prev.max_job_cycles != st[i].max_job_cycles) + (prev.batch_window != st[i].batch_window);
            int r = rank_of(&prev, &st[i]);
            CHECK(diff == 1 && r >= last);              /* one knob per step, in the safe order */
            last = r;
            prev = st[i];
        }
        if (n) CHECK(prev.clk_div == b.clk_div && prev.queue_depth == b.queue_depth && prev.max_job_cycles == b.max_job_cycles && prev.batch_window == b.batch_window);
    }
}

/* ---- the basics ---- */
static void basics(void)
{
    char s[256];
    setup(NULL);
    CHECK(!strcmp(cur(), "balanced") && ctl.reason == QCEL_SRC_OPERATOR && ctl.seq == 0 && fk.n_applied == 1);
    CHECK(qcel_ctl_status(&ctl, s, sizeof s) > 0 && !strcmp(s, "mode=balanced reason=operator since=0 refused=none\n"));
    CHECK(qcel_ctl_operator(&ctl, "max-throughput", 1) == 0 && !strcmp(cur(), "max-throughput") && ctl.seq == 1 && ctl.reason == QCEL_SRC_OPERATOR);
    CHECK(qcel_ctl_operator(&ctl, "max-throughput", 2) == 0 && ctl.seq == 1);            /* already there: no switch */
    CHECK(qcel_ctl_operator(&ctl, "nothing", 3) == -ENOENT && qcel_ctl_operator(&ctl, "Quiet", 3) == -EINVAL &&
          qcel_ctl_operator(&ctl, "", 3) == -EINVAL && qcel_ctl_operator(&ctl, NULL, 3) == -EINVAL &&
          qcel_ctl_operator(&ctl, "quiet\n", 3) == -EINVAL && qcel_ctl_operator(&ctl, "a b", 3) == -EINVAL);
    CHECK(!strcmp(cur(), "max-throughput") && ctl.seq == 1);
    CHECK(qcel_ctl_machine(&ctl, "Bad State", 3) == -EINVAL && qcel_ctl_machine(&ctl, NULL, 3) == -EINVAL);
    /* status with every too-small buffer */
    {
        int n = qcel_ctl_status(&ctl, s, sizeof s);
        char t[256];
        size_t cap;
        for (cap = 1; cap <= (size_t)n; cap++) CHECK(qcel_ctl_status(&ctl, t, cap) == -1 && t[0] == '\0');
        CHECK(qcel_ctl_status(&ctl, t, (size_t)n + 1) == n && qcel_ctl_status(&ctl, NULL, 4) == -1);
    }
    /* init needs modes */
    {
        qcel_modefile empty;
        qcel_ctl_ops ops = { &fk, f_admit, f_apply, f_shed, f_risk, f_log };
        qcel_ctl c2;
        memset(&empty, 0, sizeof empty);
        CHECK(qcel_ctl_init(&c2, &empty, &ops, 0) == -EINVAL && qcel_ctl_init(NULL, &mf, &ops, 0) == -EINVAL && qcel_ctl_init(&c2, &mf, NULL, 0) == -EINVAL);
    }
}

/* ---- admission: refuse a request, keep the mode, leave no standing demand ---- */
static void admission(void)
{
    char s[256];
    setup(NULL);
    fk.max_job = 600000;                                  /* balanced runs 2M-cycle jobs: but we are already there */
    CHECK(qcel_ctl_operator(&ctl, "deadline-first", 1) == 0);                          /* 500k <= 600k */
    CHECK(qcel_ctl_operator(&ctl, "max-throughput", 2) == -EBUSY);                     /* 8M breaks the contract */
    CHECK(!strcmp(cur(), "deadline-first") && ctl.seq == 1);
    CHECK(strstr(ctl.refused, "max-throughput: contract ctl-loop (period 10 ms) would miss") != NULL);
    CHECK(qcel_ctl_status(&ctl, s, sizeof s) > 0 && strstr(s, "refused=max-throughput: contract ctl-loop") != NULL);
    /* the refused request is not remembered: when thermal ends we return to the default, not to it */
    qcel_ctl_thermal_flag(&ctl, 1, 3);
    CHECK(!strcmp(cur(), "quiet") && ctl.reason == QCEL_SRC_THERMAL);
    qcel_ctl_thermal_flag(&ctl, 0, 4);
    CHECK(!strcmp(cur(), "deadline-first"));              /* the standing operator request, which was accepted */
    /* every step of a transition is checked, not only the end: an intermediate that breaks a contract refuses it */
    setup(NULL);
    fk.max_batch = 1000000;                               /* balanced has a 1 ms batch window: allowed */
    CHECK(qcel_ctl_operator(&ctl, "max-throughput", 1) == -EBUSY);   /* its 4 ms batch window breaks the bound */
    CHECK(!strcmp(cur(), "balanced") && fk.n_applied == 1);          /* nothing was applied before the check failed */
}

/* ---- dwell and rate limit ---- */
static void dwell_rate(void)
{
    setup("dwell = 3\nrate.max = 2\nrate.window = 20\n");
    CHECK(mf.policy.dwell == 3 && mf.policy.rate_max == 2 && mf.policy.rate_window == 20);
    CHECK(qcel_ctl_operator(&ctl, "quiet", 1) == 0);                    /* the first switch is not held back */
    CHECK(qcel_ctl_operator(&ctl, "balanced", 2) == -EBUSY);            /* only 1 tick since the last switch */
    CHECK(!strcmp(cur(), "quiet") && strstr(ctl.refused, "held back") != NULL);
    CHECK(qcel_ctl_operator(&ctl, "balanced", 4) == 0);                 /* 3 ticks: allowed (that is the second switch in the window) */
    CHECK(qcel_ctl_operator(&ctl, "quiet", 8) == -EBUSY);               /* third switch inside 20 ticks: rate limited */
    CHECK(!strcmp(cur(), "balanced"));
    CHECK(qcel_ctl_operator(&ctl, "quiet", 30) == 0);                   /* the window has passed */
    /* a forced switch ignores both */
    qcel_ctl_thermal_flag(&ctl, 1, 31);
    qcel_ctl_thermal_flag(&ctl, 0, 31);
    qcel_ctl_power(&ctl, 1, 31);
    CHECK(!strcmp(cur(), "eco") && ctl.reason == QCEL_SRC_POWER);
    /* a machine state held back by the dwell time goes ahead on a later tick, with no new input */
    qcel_ctl_power(&ctl, 0, 100);
    CHECK(qcel_ctl_machine(&ctl, "carrying", 101) == 0);
    CHECK(strcmp(cur(), "deadline-first") != 0);                               /* held back: nothing switched yet */
    {
        unsigned seq0 = (unsigned)ctl.seq;
        qcel_ctl_tick(&ctl, 102); qcel_ctl_tick(&ctl, 110);
        CHECK(!strcmp(cur(), "deadline-first") && ctl.reason == QCEL_SRC_MACHINE && ctl.seq >= seq0);
    }
    /* ticks never run backwards */
    qcel_ctl_tick(&ctl, 5);
    CHECK(ctl.tick >= 110);
}

/* ---- precedence: every pair, every subset, every order ---- */
static const char *want_mode[QCEL_SRC_N] = { "max-throughput", "deadline-first", "eco", "quiet" };

static void raise_input(int src, uint64_t tick)
{
    switch (src) {
    case QCEL_SRC_OPERATOR: CHECK(qcel_ctl_operator(&ctl, "max-throughput", tick) == 0); break;
    case QCEL_SRC_MACHINE: CHECK(qcel_ctl_machine(&ctl, "carrying", tick) == 0); break;
    case QCEL_SRC_POWER: qcel_ctl_power(&ctl, 1, tick); break;
    case QCEL_SRC_THERMAL: qcel_ctl_thermal_flag(&ctl, 1, tick); break;
    }
}
static void clear_input(int src, uint64_t tick)
{
    switch (src) {
    case QCEL_SRC_MACHINE: CHECK(qcel_ctl_machine(&ctl, "idle", tick) == 0); break;   /* any unmapped state clears */
    case QCEL_SRC_POWER: qcel_ctl_power(&ctl, 0, tick); break;
    case QCEL_SRC_THERMAL: qcel_ctl_thermal_flag(&ctl, 0, tick); break;
    default: break;
    }
}

static int highest(unsigned mask)
{
    int s;
    for (s = QCEL_SRC_N - 1; s >= 0; s--) if (mask >> s & 1) return s;
    return -1;
}

static void precedence(void)
{
    static const int perm4[24][4] = {
        {0,1,2,3},{0,1,3,2},{0,2,1,3},{0,2,3,1},{0,3,1,2},{0,3,2,1},{1,0,2,3},{1,0,3,2},{1,2,0,3},{1,2,3,0},{1,3,0,2},{1,3,2,0},
        {2,0,1,3},{2,0,3,1},{2,1,0,3},{2,1,3,0},{2,3,0,1},{2,3,1,0},{3,0,1,2},{3,0,2,1},{3,1,0,2},{3,1,2,0},{3,2,0,1},{3,2,1,0} };
    unsigned subset, p, i, pairs = 0, cases = 0;

    for (subset = 1; subset < 16; subset++) {
        for (p = 0; p < 24; p++) {
            unsigned mask = 0;
            int hi;
            setup(NULL);
            for (i = 0; i < 4; i++) {
                int s = perm4[p][i];
                if (!(subset >> s & 1)) continue;
                raise_input(s, 10 + i);
                mask |= 1u << s;
                hi = highest(mask);
                CHECK(!strcmp(cur(), want_mode[hi]) && ctl.reason == hi);        /* after every single input */
            }
            hi = highest(subset);
            CHECK(!strcmp(cur(), want_mode[hi]) && ctl.reason == hi);
            /* take them away again in this order: the strongest remaining one always holds */
            for (i = 0; i < 4; i++) {
                int s = perm4[p][i];
                if (!(mask >> s & 1) || s == QCEL_SRC_OPERATOR) continue;
                clear_input(s, 50 + i);
                mask &= ~(1u << s);
                hi = highest(mask);
                if (hi < 0) CHECK(!strcmp(cur(), "balanced") && ctl.reason == QCEL_SRC_OPERATOR);   /* nothing left: the default */
                else CHECK(!strcmp(cur(), want_mode[hi]) && ctl.reason == hi);
            }
            cases++;
            if (__builtin_popcount(subset) == 2) pairs++;
        }
    }
    CHECK(pairs == 6 * 24 && cases == 15 * 24);
    /* with no operator request, clearing everything returns to the default */
    setup(NULL);
    qcel_ctl_thermal_flag(&ctl, 1, 1); qcel_ctl_power(&ctl, 1, 2); CHECK(!strcmp(cur(), "quiet"));
    qcel_ctl_thermal_flag(&ctl, 0, 3); CHECK(!strcmp(cur(), "eco") && ctl.reason == QCEL_SRC_POWER);
    qcel_ctl_power(&ctl, 0, 4); CHECK(!strcmp(cur(), "balanced"));
}

/* ---- G9: a trace oscillating around one threshold gives one switch ---- */
static void hysteresis(void)
{
    unsigned i;
    uint32_t enter = 70000, exit_ = 60000;
    qcel_ctl_ops ops = { &fk, f_admit, f_apply, f_shed, f_risk, f_log };

    setup("dwell = 5\n");

    for (i = 0; i < 100; i++) qcel_ctl_thermal(&ctl, (i & 1) ? enter + 500 : enter - 500, 10 + i);  /* around the enter threshold */
    CHECK(ctl.n_switch == 1 && !strcmp(cur(), "quiet") && ctl.reason == QCEL_SRC_THERMAL);
    for (i = 0; i < 100; i++) qcel_ctl_thermal(&ctl, (i & 1) ? exit_ + 500 : exit_ + 1, 200 + i);    /* above exit: still hot */
    CHECK(ctl.n_switch == 1);
    qcel_ctl_thermal(&ctl, exit_, 300);                                 /* cools: leaves, after the dwell time has passed */
    CHECK(ctl.n_switch == 2 && !strcmp(cur(), "balanced"));
    for (i = 0; i < 100; i++) qcel_ctl_thermal(&ctl, (i & 1) ? exit_ + 1 : exit_ - 1, 400 + i);      /* around exit while cool */
    CHECK(ctl.n_switch == 2);
    /* a quick re-heat then cool is held by the dwell time on the way out and still ends up in one switch back */
    qcel_ctl_thermal(&ctl, enter, 600);
    CHECK(ctl.n_switch == 3 && !strcmp(cur(), "quiet"));
    qcel_ctl_thermal(&ctl, exit_, 601);                                 /* 1 tick after entering: held back */
    CHECK(ctl.n_switch == 3 && !strcmp(cur(), "quiet"));
    qcel_ctl_tick(&ctl, 603); CHECK(ctl.n_switch == 3);
    qcel_ctl_tick(&ctl, 606);                                           /* dwell over: now it goes */
    CHECK(ctl.n_switch == 4 && !strcmp(cur(), "balanced"));
    /* the device's own HOT flag behaves the same */
    qcel_ctl_thermal_flag(&ctl, 1, 700); qcel_ctl_thermal_flag(&ctl, 1, 701); qcel_ctl_thermal_flag(&ctl, 1, 702);
    CHECK(ctl.n_switch == 5);
    /* a policy without a thermal section ignores thermal input */
    {   unsigned l2;
        static const char none[] = "[policy]\ndefault = \"balanced\"\n";
        CHECK(qcel_modes_load(none, sizeof none - 1, &mf, &l2) == QCEL_MD_OK);
        memset(&fk, 0, sizeof fk);
        CHECK(qcel_ctl_init(&ctl, &mf, &ops, 0) == 0);
        qcel_ctl_thermal(&ctl, 200000, 1); qcel_ctl_thermal_flag(&ctl, 1, 2); qcel_ctl_power(&ctl, 1, 3);
        CHECK(ctl.n_switch == 0 && ctl.n_ignored == 3);
    }
}

/* ---- G10: a forced switch is never refused and never silent ---- */
static void forced(void)
{
    setup(NULL);
    fk.max_job = 600000;                                              /* quiet's 1M-cycle jobs break the contract */
    qcel_ctl_thermal_flag(&ctl, 1, 1);
    CHECK(!strcmp(cur(), "quiet") && ctl.reason == QCEL_SRC_THERMAL);   /* it went ahead */
    CHECK(fk.sheds == 1 && fk.risks == 1 && ctl.n_risk == 1 && ctl.n_forced == 1 && ctl.n_shed == 3);
    CHECK(strstr(fk.last_risk, "contract ctl-loop") != NULL && fk.errors >= 1);       /* the contract holders were told, and it is logged */
    /* if shedding fixes it, there is no alarm */
    setup(NULL);
    fk.max_job = 600000; fk.shed_fixes = 1;
    qcel_ctl_thermal_flag(&ctl, 1, 1);
    CHECK(!strcmp(cur(), "quiet") && fk.sheds == 1 && fk.risks == 0 && ctl.n_forced == 1 && ctl.n_shed == 3);
    /* a forced switch that fits needs no shedding at all */
    setup(NULL);
    qcel_ctl_thermal_flag(&ctl, 1, 1);
    CHECK(fk.sheds == 0 && fk.risks == 0 && ctl.n_forced == 0);
    /* an operator request for a mode that breaks the same contract is refused, not forced */
    setup(NULL);
    fk.max_job = 600000;
    CHECK(qcel_ctl_operator(&ctl, "quiet", 1) == -EBUSY && fk.sheds == 0 && fk.risks == 0 && !strcmp(cur(), "balanced"));
    /* the starting mode is checked too: a degraded start is announced */
    {
        qcel_ctl_ops ops = { &fk, f_admit, f_apply, f_shed, f_risk, f_log };
        memset(&fk, 0, sizeof fk);
        fk.max_job = 100;
        CHECK(qcel_ctl_init(&ctl, &mf, &ops, 0) == 0 && fk.risks == 1);
    }
}

/* ---- the server cannot apply a step: nothing is left half done ---- */
static void rollback(void)
{
    setup(NULL);                                                      /* init applied once */
    fk.fail_apply_at = 3;                                             /* the second step of the next switch fails */
    CHECK(qcel_ctl_operator(&ctl, "deadline-first", 1) == -EIO || ctl.n_switch == 0);   /* balanced -> deadline-first: clock and job limit change */
    CHECK(!strcmp(cur(), "balanced") && ctl.seq == 0);
    CHECK(fk.n_applied >= 1);
    /* what the server now holds is what the controller believes: the starting configuration */
    {
        qcel_ctl_cfg want;
        qcel_cfg_of(&want, &mf.mode[ctl.cur]);
        CHECK(fk.applied[fk.n_applied - 1].clk_div == want.clk_div && fk.applied[fk.n_applied - 1].max_job_cycles == want.max_job_cycles &&
              fk.applied[fk.n_applied - 1].queue_depth == want.queue_depth && fk.applied[fk.n_applied - 1].batch_window == want.batch_window);
    }
    CHECK(strstr(ctl.refused, "could not apply") != NULL);
}

/* ---- machine state and profiles ---- */
static void machine_profile(void)
{
    char b[512];
    setup(NULL);
    CHECK(qcel_ctl_machine(&ctl, "carrying", 1) == 0 && !strcmp(cur(), "deadline-first") && ctl.reason == QCEL_SRC_MACHINE);
    CHECK(qcel_ctl_machine(&ctl, "carrying", 2) == 0 && ctl.seq == 1);
    CHECK(qcel_ctl_machine(&ctl, "stopped", 3) == 0 && !strcmp(cur(), "balanced"));               /* unmapped: demand cleared */
    /* profiles: the type's overrides apply in the mode they name, nothing elsewhere */
    CHECK(qcel_ctl_profile(&ctl, "vision_t", b, sizeof b) == -ENOENT);
    qcel_ctl_thermal_flag(&ctl, 1, 4);                                                           /* quiet */
    CHECK(qcel_ctl_profile(&ctl, "vision_t", b, sizeof b) > 0);
    CHECK(strstr(b, "accel.max_job_cycles = 400000\n") && strstr(b, "accel.batch_window = 0\n") && strstr(b, "advice.variant = small\n") &&
          strstr(b, "mode = quiet\n"));
    CHECK(qcel_ctl_profile(&ctl, "other_t", b, sizeof b) == -ENOENT && qcel_ctl_profile(&ctl, NULL, b, sizeof b) == -EINVAL);
    CHECK(qcel_ctl_profile(&ctl, "vision_t", b, 8) == -EINVAL && b[0] == '\0');
}

/* ---- hostile sequences: any order of any input keeps the controller consistent ---- */
static void hostile(void)
{
    unsigned it, i;
    static const char *names[] = { "quiet", "balanced", "deadline-first", "max-throughput", "eco", "none", "Quiet", "", "a b" };
    static const char *states[] = { "carrying", "stopped", "idle", "Bad", "" };
    uint64_t tick = 0;

    setup(NULL);
    for (it = 0; it < 300000; it++) {
        qcel_ctl_cfg want;
        tick += rnd() % 4;
        if (rnd() % 50 == 0) tick -= tick > 3 ? 3 : 0;             /* time sometimes goes backwards */
        fk.max_job = rnd() % 5 == 0 ? 600000 : 0;
        switch (rnd() % 7) {
        case 0: (void)qcel_ctl_operator(&ctl, names[rnd() % 9], tick); break;
        case 1: (void)qcel_ctl_machine(&ctl, states[rnd() % 5], tick); break;
        case 2: qcel_ctl_power(&ctl, (int)(rnd() & 1), tick); break;
        case 3: qcel_ctl_thermal(&ctl, (uint32_t)(rnd() % 100000), tick); break;
        case 4: qcel_ctl_thermal_flag(&ctl, (int)(rnd() & 1), tick); break;
        case 5: qcel_ctl_tick(&ctl, tick); break;
        default: qcel_ctl_thermal(&ctl, (uint32_t)rnd(), tick); break;
        }
        CHECK(ctl.cur < mf.n_modes && ctl.reason >= 0 && ctl.reason < QCEL_SRC_N);
        CHECK(ctl.seq == ctl.n_switch);
        qcel_cfg_of(&want, &mf.mode[ctl.cur]);
        CHECK(ctl.cfg.clk_div == want.clk_div && ctl.cfg.queue_depth == want.queue_depth &&
              ctl.cfg.max_job_cycles == want.max_job_cycles && ctl.cfg.batch_window == want.batch_window);   /* believed config == mode */
        CHECK(fk.n_applied <= 64);
        if (fk.n_applied >= 60) { fk.n_applied = 0; }
        for (i = 0; i < 1; i++) { char s[256]; CHECK(qcel_ctl_status(&ctl, s, sizeof s) > 0); }
    }
}

int main(void)
{
    plan();
    basics();
    admission();
    dwell_rate();
    precedence();
    hysteresis();
    forced();
    rollback();
    machine_profile();
    hostile();
    printf("ctl: ok (plan order on 100000 pairs, 360 precedence orders, hysteresis, dwell, rate limit, forced switches, rollback, 300000 hostile inputs)\n");
    return 0;
}
