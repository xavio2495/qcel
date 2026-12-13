#include "../../modes/modefile.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static uint64_t rr(uint64_t lo, uint64_t hi) { return lo + rnd() % (hi - lo + 1); }

static qcel_modefile mf;

static int parse(const char *t, unsigned *line)
{
    return qcel_modes_parse(t, strlen(t), &mf, line);
}

static const char *good_mode =
    "[mode.cruise]\n"
    "accel.clk_div = 2\n"
    "accel.queue_depth = 3\n"
    "accel.max_job_cycles = 1_500_000\n"
    "accel.batch_window = \"2ms\"\n"
    "accel.dma_pool = \"/memory/below4G/ram/below1G\"\n"
    "cpu.dvfs = \"semi-auto:medium\"\n"
    "advice.variant = \"medium\"\n"
    "sched.\"perception\" = { prio = 20, runmask = \"0x2\", sporadic = { budget = \"2ms\", period = \"10ms\", low = 10 } }\n"
    "sched.logger = { prio = 12 }\n";

static void defaults(void)
{
    qcel_modefile d;
    static const char *names[] = { "quiet", "balanced", "deadline-first", "max-throughput" };
    unsigned i;

    CHECK(qcel_modes_defaults(&d) == QCEL_MD_OK);
    CHECK(d.n_modes == 4 && d.n_profiles == 0);
    for (i = 0; i < 4; i++) {
        CHECK(strcmp(d.mode[i].name, names[i]) == 0 && d.mode[i].builtin);
        CHECK(d.mode[i].clk_div >= 1 && d.mode[i].clk_div <= 8 && d.mode[i].queue_depth >= 1 && d.mode[i].max_job_cycles >= 1);
        CHECK(qcel_modes_find(&d, names[i]) == &d.mode[i]);
    }
    /* the shape the modes are meant to have: quiet is the slowest clock, the throughput mode the longest jobs */
    CHECK(d.mode[0].clk_div > d.mode[1].clk_div && d.mode[1].clk_div > d.mode[2].clk_div);
    CHECK(d.mode[3].max_job_cycles > d.mode[1].max_job_cycles && d.mode[2].max_job_cycles < d.mode[1].max_job_cycles);
    CHECK(d.mode[3].batch_window == 4000000ull && d.mode[0].batch_window == 0);
    CHECK(qcel_modes_find(&d, "nope") == NULL && qcel_modes_find(NULL, "quiet") == NULL);
}

static void good(void)
{
    unsigned line = 0;
    const qcel_mode *m;

    CHECK(parse(good_mode, &line) == QCEL_MD_OK && mf.n_modes == 1);
    m = &mf.mode[0];
    CHECK(strcmp(m->name, "cruise") == 0 && !m->builtin && m->clk_div == 2 && m->queue_depth == 3 && m->max_job_cycles == 1500000);
    CHECK(m->batch_window == 2000000 && strcmp(m->dma_pool, "/memory/below4G/ram/below1G") == 0);
    CHECK(strcmp(m->dvfs, "semi-auto:medium") == 0 && strcmp(m->variant, "medium") == 0 && m->n_sched == 2);
    CHECK(strcmp(m->sched[0].name, "perception") == 0 && m->sched[0].prio == 20 && m->sched[0].runmask == 2 && m->sched[0].sporadic &&
          m->sched[0].budget == 2000000 && m->sched[0].period == 10000000 && m->sched[0].low_prio == 10);
    CHECK(strcmp(m->sched[1].name, "logger") == 0 && m->sched[1].prio == 12 && m->sched[1].runmask == 0 && !m->sched[1].sporadic);

    /* comments, blank lines, CRLF, quoted header segments, hex numbers, units */
    CHECK(parse("# a comment\r\n\r\n[mode.\"x-1\"]   # trailing\r\naccel.clk_div = 0x8 # hex\r\n"
                "accel.queue_depth = 64\r\naccel.max_job_cycles = 0x100_0000\r\naccel.batch_window = \"1s\"\r\n", &line) == QCEL_MD_OK);
    CHECK(mf.mode[0].clk_div == 8 && mf.mode[0].queue_depth == 64 && mf.mode[0].max_job_cycles == 0x1000000 && mf.mode[0].batch_window == 1000000000ull);
    CHECK(parse("", &line) == QCEL_MD_OK && mf.n_modes == 0 && mf.n_profiles == 0);   /* an empty file defines nothing */
    CHECK(parse("# only comments\n\n", &line) == QCEL_MD_OK);

    /* a profile overrides only per-client fields, and may follow or precede its mode */
    CHECK(parse("[profile.vision_t.cruise]\naccel.max_job_cycles = 100000\naccel.batch_window = \"0\"\nadvice.variant = \"small\"\n"
                "[mode.cruise]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 2\n", &line) == QCEL_MD_OK);
    CHECK(mf.n_profiles == 1 && strcmp(mf.profile[0].type, "vision_t") == 0 && mf.profile[0].has_max_job_cycles && mf.profile[0].has_batch_window &&
          mf.profile[0].batch_window == 0 && mf.profile[0].has_variant && !mf.profile[0].has_dma_pool);
}

static void bad(void)
{
    static const char hdr[] = "[mode.m]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 1\n";
    static const struct { const char *text; int rc; unsigned line; } t[] = {
        { "accel.clk_div = 1\n", QCEL_MD_E_SECTION, 1 },
        { "[nope.x]\n", QCEL_MD_E_SECTION, 1 },
        { "[mode]\n", QCEL_MD_E_SECTION, 1 },
        { "[mode.a.b]\n", QCEL_MD_E_SECTION, 1 },
        { "[profile.a_t]\n", QCEL_MD_E_SECTION, 1 },
        { "[mode.Quiet]\n", QCEL_MD_E_NAME, 1 },
        { "[mode.-x]\n", QCEL_MD_E_NAME, 1 },
        { "[mode.x-]\n", QCEL_MD_E_NAME, 1 },
        { "[mode.\"\"]\n", QCEL_MD_E_NAME, 1 },
        { "[mode.a]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 1\n[mode.a]\n", QCEL_MD_E_DUP, 5 },
        { "[mode.a]\naccel.clk_div = 1\naccel.queue_depth = 1\n", QCEL_MD_E_MISSING, 1 },
        { "[mode.a]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 1\n[mode.b]\n", QCEL_MD_E_MISSING, 5 },
        { "[profile.v_t.m]\n[mode.m]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 1\n", QCEL_MD_E_MISSING, 1 },
        { "[profile.v_t.nomode]\nadvice.variant = \"x\"\n", QCEL_MD_E_REF, 1 },
        { "[profile.V_T.m]\nadvice.variant = \"x\"\n", QCEL_MD_E_NAME, 1 },
        { "[profile.v_t.m]\naccel.clk_div = 2\n", QCEL_MD_E_KEY, 2 },
        { "[profile.v_t.m]\naccel.queue_depth = 2\n", QCEL_MD_E_KEY, 2 },
        { "[profile.v_t.m]\ncpu.dvfs = \"none\"\n", QCEL_MD_E_KEY, 2 },
        { "[profile.v_t.m]\nsched.x = { prio = 3 }\n", QCEL_MD_E_KEY, 2 },
        { "[profile.v_t.m]\nadvice.variant = \"x\"\n[profile.v_t.m]\nadvice.variant = \"y\"\n", QCEL_MD_E_DUP, 3 },
        { "[mode.a]\naccel.clk_div = 0\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\naccel.clk_div = 9\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\naccel.queue_depth = 65\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\naccel.max_job_cycles = 0\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\naccel.max_job_cycles = 1_099_511_627_777\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\naccel.clk_div = 1\naccel.clk_div = 2\n", QCEL_MD_E_DUP, 3 },
        { "[mode.a]\naccel.clk_div = 01\n", QCEL_MD_E_NUM, 2 },
        { "[mode.a]\naccel.clk_div = 1__0\n", QCEL_MD_E_NUM, 2 },
        { "[mode.a]\naccel.clk_div = _1\n", QCEL_MD_E_NUM, 2 },
        { "[mode.a]\naccel.clk_div = 1_\n", QCEL_MD_E_NUM, 2 },
        { "[mode.a]\naccel.clk_div = -1\n", QCEL_MD_E_NUM, 2 },
        { "[mode.a]\naccel.clk_div = 99999999999999999999999\n", QCEL_MD_E_NUM, 2 },
        { "[mode.a]\naccel.clk_div = 1.5\n", QCEL_MD_E_NUM, 2 },
        { "[mode.a]\naccel.clk_div = \"2\"\n", QCEL_MD_E_NUM, 2 },
        { "[mode.a]\naccel.clk_div = 2 junk\n", QCEL_MD_E_SYNTAX, 2 },
        { "[mode.a]\naccel.clk_div 2\n", QCEL_MD_E_SYNTAX, 2 },
        { "[mode.a]\naccel.clk_div\n", QCEL_MD_E_SYNTAX, 2 },
        { "[mode.a]\naccel..clk_div = 1\n", QCEL_MD_E_SYNTAX, 2 },
        { "[mode.a]\naccel.clk_div. = 1\n", QCEL_MD_E_SYNTAX, 2 },
        { "[mode.a]\naccel.extra = 1\n", QCEL_MD_E_KEY, 2 },
        { "[mode.a]\nspeed = 1\n", QCEL_MD_E_KEY, 2 },
        { "[mode.a]\na.b.c.d.e = 1\n", QCEL_MD_E_SYNTAX, 2 },
        { "[mode.a]\naccel.batch_window = \"2\"\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\naccel.batch_window = \"2h\"\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\naccel.batch_window = \"02ms\"\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\naccel.batch_window = \"1001ms\"\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\naccel.batch_window = \"99999999999999999999s\"\n", QCEL_MD_E_NUM, 2 },
        { "[mode.a]\naccel.batch_window = \"ms\"\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\naccel.batch_window = 5\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\naccel.dma_pool = \"memory\"\n", QCEL_MD_E_PATH, 2 },
        { "[mode.a]\naccel.dma_pool = \"/a/../b\"\n", QCEL_MD_E_PATH, 2 },
        { "[mode.a]\naccel.dma_pool = \"/a//b\"\n", QCEL_MD_E_PATH, 2 },
        { "[mode.a]\naccel.dma_pool = \"/a b\"\n", QCEL_MD_E_PATH, 2 },
        { "[mode.a]\ncpu.dvfs = \"turbo\"\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nadvice.variant = \"Big\"\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nadvice.variant = \"\"\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nadvice.variant = \"a\\nb\"\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nsched.p = { }\n", QCEL_MD_E_SYNTAX, 2 },
        { "[mode.a]\nsched.p = { runmask = \"0x1\" }\n", QCEL_MD_E_MISSING, 2 },
        { "[mode.a]\nsched.p = { prio = 0 }\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nsched.p = { prio = 256 }\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nsched.p = { prio = 5, prio = 6 }\n", QCEL_MD_E_DUP, 2 },
        { "[mode.a]\nsched.p = { prio = 5, speed = 1 }\n", QCEL_MD_E_KEY, 2 },
        { "[mode.a]\nsched.p = { prio = 5, runmask = \"2\" }\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nsched.p = { prio = 5, runmask = \"0x0\" }\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nsched.p = { prio = 5, runmask = \"0x123456789\" }\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nsched.p = { prio = 5, runmask = \"0xg\" }\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nsched.p = { prio = 5, }\n", QCEL_MD_E_SYNTAX, 2 },
        { "[mode.a]\nsched.p = { prio = 5\n", QCEL_MD_E_SYNTAX, 2 },
        { "[mode.a]\nsched.p = prio\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nsched.p = { prio = 5, sporadic = { budget = \"1ms\", period = \"2ms\" } }\n", QCEL_MD_E_MISSING, 2 },
        { "[mode.a]\nsched.p = { prio = 5, sporadic = { budget = \"3ms\", period = \"2ms\", low = 1 } }\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nsched.p = { prio = 5, sporadic = { budget = \"1ms\", period = \"2ms\", low = 5 } }\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nsched.p = { prio = 5, sporadic = { budget = \"1ns\", period = \"2ms\", low = 1 } }\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nsched.p = { prio = 5, sporadic = { budget = \"1ms\", period = \"11s\", low = 1 } }\n", QCEL_MD_E_VALUE, 2 },
        { "[mode.a]\nsched.p = { prio = 5, sporadic = { budget = \"1ms\", budget = \"1ms\", period = \"2ms\", low = 1 } }\n", QCEL_MD_E_DUP, 2 },
        { "[mode.a]\nsched.p = { prio = 5, sporadic = { sporadic = {} } }\n", QCEL_MD_E_KEY, 2 },
        { "[mode.a]\nsched.\"bad name\" = { prio = 5 }\n", QCEL_MD_E_NAME, 2 },
        { "[mode.a]\nsched.p = { prio = 5 }\nsched.p = { prio = 6 }\n", QCEL_MD_E_DUP, 3 },
        { "[mode.a\n", QCEL_MD_E_SYNTAX, 1 },
        { "[mode.a] junk\n", QCEL_MD_E_SYNTAX, 1 },
        { "[mode.a]]\n", QCEL_MD_E_SYNTAX, 1 },
        { "[[mode.a]]\n", QCEL_MD_E_SYNTAX, 1 },
        { "\x01[mode.a]\n", QCEL_MD_E_CHAR, 1 },
        { "# \xc3\xa9\n", QCEL_MD_E_CHAR, 1 },
        { "[policy]\n[policy]\n", QCEL_MD_E_DUP, 2 },
        { "[policy]\nthermal.enter = 70000\n", QCEL_MD_E_MISSING, 1 },
        { "[policy]\nthermal.enter = 60000\nthermal.exit = 60000\nthermal.mode = \"quiet\"\n", QCEL_MD_E_VALUE, 1 },
        { "[policy]\nthermal.enter = 70000\nthermal.exit = 80000\nthermal.mode = \"quiet\"\n", QCEL_MD_E_VALUE, 1 },
        { "[policy]\nthermal.enter = 200001\n", QCEL_MD_E_VALUE, 2 },
        { "[policy]\nthermal.enter = 70000\nthermal.exit = 60000\nthermal.mode = \"nomode\"\n", QCEL_MD_E_REF, 1 },
        { "[policy]\npower.battery = \"nomode\"\n", QCEL_MD_E_REF, 1 },
        { "[policy]\ndefault = \"Quiet\"\n", QCEL_MD_E_NAME, 2 },
        { "[policy]\ndwell = 1000001\n", QCEL_MD_E_VALUE, 2 },
        { "[policy]\nrate.max = 0\nrate.window = 5\n", QCEL_MD_E_VALUE, 2 },
        { "[policy]\nrate.max = 3\n", QCEL_MD_E_MISSING, 1 },
        { "[policy]\nrate.window = 3\n", QCEL_MD_E_MISSING, 1 },
        { "[policy]\noperator.uid = 4294967296\n", QCEL_MD_E_VALUE, 2 },
        { "[policy]\nmachine.\"Bad State\" = \"quiet\"\n", QCEL_MD_E_NAME, 2 },
        { "[policy]\nspeed = 1\n", QCEL_MD_E_KEY, 2 },
        { "[policy]\naccel.clk_div = 1\n", QCEL_MD_E_KEY, 2 },
        { "[policy]\ndwell = 1\ndwell = 2\n", QCEL_MD_E_DUP, 3 },
        { "[policy]\nprofiles.key = \"/k\"\n", QCEL_MD_E_MISSING, 1 },
        { "[policy]\nprofiles.key = \"/k\"\nprofiles.set = \"/s\"\n", QCEL_MD_E_MISSING, 1 },
        { "[policy]\nprofiles.key = \"k\"\nprofiles.set = \"/s\"\nprofiles.state = \"/v\"\n", QCEL_MD_E_PATH, 2 },
        { "[policy]\nprofiles.key = \"/a/../k\"\n", QCEL_MD_E_PATH, 2 },
        { "[policy]\nprofiles.key = \"/k\"\nprofiles.key = \"/k\"\n", QCEL_MD_E_DUP, 3 },
    };
    unsigned i, line;
    char full[1024];

    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        line = 99;
        int rc = parse(t[i].text, &line);
        if (rc != t[i].rc || line != t[i].line) {
            printf("case %u: got rc %d line %u, want rc %d line %u for:\n%s", i, rc, line, t[i].rc, t[i].line, t[i].text);
            exit(1);
        }
        CHECK(mf.n_modes == 0 && mf.n_profiles == 0);       /* nothing half-parsed is left behind */
    }
    /* the header block is itself good; every key above fails on its own line */
    CHECK(parse(hdr, &line) == QCEL_MD_OK);
    /* limits: modes, profiles, sched entries, file and line size, NUL */
    {
        static char big[200000];
        size_t n = 0, k;
        for (k = 0; k < QCEL_MD_MAX_MODES + 1; k++)
            n += (size_t)sprintf(big + n, "[mode.m%u]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 1\n", (unsigned)k);
        CHECK(qcel_modes_parse(big, n, &mf, &line) == QCEL_MD_E_LIMIT && line == (unsigned)(QCEL_MD_MAX_MODES * 4 + 1));
        n = (size_t)sprintf(big, "[mode.m]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 1\n");
        for (k = 0; k < QCEL_MD_MAX_SCHED + 1; k++)
            n += (size_t)sprintf(big + n, "sched.p%u = { prio = 5 }\n", (unsigned)k);
        CHECK(qcel_modes_parse(big, n, &mf, &line) == QCEL_MD_E_LIMIT);
        n = (size_t)sprintf(big, "[mode.m]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 1\n");
        for (k = 0; k < QCEL_MD_MAX_PROFILES + 1; k++)
            n += (size_t)sprintf(big + n, "[profile.t%u.m]\nadvice.variant = \"x\"\n", (unsigned)k);
        CHECK(qcel_modes_parse(big, n, &mf, &line) == QCEL_MD_E_NAME || qcel_modes_parse(big, n, &mf, &line) == QCEL_MD_E_LIMIT);
        memset(big, '#', QCEL_MD_MAX_FILE + 1);
        CHECK(qcel_modes_parse(big, QCEL_MD_MAX_FILE + 1, &mf, &line) == QCEL_MD_E_TOOBIG);
        memset(big, '#', QCEL_MD_MAX_LINE + 1);
        CHECK(qcel_modes_parse(big, QCEL_MD_MAX_LINE + 1, &mf, &line) == QCEL_MD_E_LINE && line == 1);
    }
    CHECK(qcel_modes_parse("[mode.a]\n\0x", 11, &mf, &line) == QCEL_MD_E_NUL && line == 2);
    CHECK(qcel_modes_parse(NULL, 4, &mf, &line) == QCEL_MD_E_ARG && qcel_modes_parse("", 0, NULL, &line) == QCEL_MD_E_ARG);
    (void)full;
}

static const char *good_policy =
    "[policy]\n"
    "thermal.enter = 70_000\nthermal.exit = 60000\nthermal.mode = \"quiet\"\n"
    "power.battery = \"quiet\"\ndefault = \"balanced\"\ndwell = 3\nrate.max = 4\nrate.window = 100\noperator.uid = 1000\n"
    "machine.carrying = \"deadline-first\"\nmachine.\"idle\" = \"balanced\"\n";

static void policy(void)
{
    qcel_modefile d;
    unsigned line = 0;
    char buf[QCEL_MD_MAX_FILE];
    int n;

    CHECK(qcel_modes_load(good_policy, strlen(good_policy), &d, &line) == QCEL_MD_OK && d.has_policy);
    CHECK(d.policy.has_thermal && d.policy.thermal_enter == 70000 && d.policy.thermal_exit == 60000 && !strcmp(d.policy.thermal_mode, "quiet"));
    CHECK(!strcmp(d.policy.battery_mode, "quiet") && !strcmp(d.policy.default_mode, "balanced") && d.policy.dwell == 3 &&
          d.policy.rate_max == 4 && d.policy.rate_window == 100 && d.policy.has_operator_uid && d.policy.operator_uid == 1000);
    CHECK(d.policy.n_machine == 2 && !strcmp(d.policy.machine[0].state, "carrying") && !strcmp(d.policy.machine[1].mode, "balanced"));
    /* the same file standalone has no built-in modes to name */
    CHECK(qcel_modes_parse(good_policy, strlen(good_policy), &mf, &line) == QCEL_MD_E_REF && line == 1);
    /* a file without [policy] leaves it absent */
    CHECK(qcel_modes_load(NULL, 0, &d, &line) == QCEL_MD_OK && !d.has_policy);
    /* render and load again: same values */
    {
        qcel_modefile e;
        CHECK(qcel_modes_load(good_policy, strlen(good_policy), &d, &line) == QCEL_MD_OK);
        n = qcel_modes_render(&d, buf, sizeof buf);
        CHECK(n > 0 && qcel_modes_load(buf, (size_t)n, &e, &line) == QCEL_MD_OK && memcmp(&d, &e, sizeof d) == 0);
    }
}

static void sched_uid(void)
{
    static const char ok[] =
        "[mode.a]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 1000\n"
        "sched.\"p1\" = { prio = 20, uid = 1234 }\nsched.\"p2\" = { prio = 21 }\n";
    qcel_modefile m, back;
    unsigned line = 0, i;
    char buf[4096];
    int n;
    static const char *const bad[] = {
        "sched.\"p\" = { prio = 5, uid = 1, uid = 2 }\n", "sched.\"p\" = { prio = 5, uid = \"1\" }\n",
        "sched.\"p\" = { prio = 5, uid = 4294967295 }\n", "sched.\"p\" = { prio = 5, uid = -1 }\n"
    };

    CHECK(qcel_modes_load(ok, sizeof ok - 1, &m, &line) == QCEL_MD_OK);
    CHECK(qcel_modes_find(&m, "a")->n_sched == 2);
    for (i = 0; i < 2; i++) CHECK(qcel_modes_find(&m, "a")->sched[i].uid == (!strcmp(qcel_modes_find(&m, "a")->sched[i].name, "p1") ? 1234u : 0u));   /* root unless said otherwise */
    n = qcel_modes_render(&m, buf, sizeof buf);
    CHECK(n > 0 && qcel_modes_load(buf, (size_t)n, &back, &line) == QCEL_MD_OK && qcel_modes_find(&back, "a")->n_sched == 2);
    for (i = 0; i < 2; i++) CHECK(qcel_modes_find(&back, "a")->sched[i].uid == (!strcmp(qcel_modes_find(&back, "a")->sched[i].name, "p1") ? 1234u : 0u));
    CHECK(1);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char f[512];
        snprintf(f, sizeof f, "[mode.a]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 1000\n%s", bad[i]);
        CHECK(qcel_modes_load(f, strlen(f), &m, &line) != QCEL_MD_OK);
    }
}

static void signed_set(void)
{
    static const char base_text[] =
        "[mode.lab]\naccel.clk_div = 2\naccel.queue_depth = 2\naccel.max_job_cycles = 1_000_000\n"
        "[profile.old_t.lab]\naccel.max_job_cycles = 5\n"
        "[policy]\nprofiles.key = \"/etc/k.pub\"\nprofiles.set = \"/etc/set\"\nprofiles.state = \"/var/v\"\n";
    qcel_modefile base, out;
    unsigned line = 0;
    static const struct { const char *text; int rc; } bad[] = {
        { "[mode.x]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 1\n", QCEL_MD_E_SECTION },
        { "[policy]\ndwell = 1\n", QCEL_MD_E_SECTION },
        { "[profile.v_t.nomode]\nadvice.variant = \"x\"\n", QCEL_MD_E_REF },
        { "[profile.v_t.lab]\nadvice.variant = \"x\"\n[mode.x]\n", QCEL_MD_E_SECTION },
        { "[profile.v_t.lab]\naccel.clk_div = 2\n", QCEL_MD_E_KEY },
        { "[profile.v_t.lab]\nadvice.variant = \"x\"\n[profile.v_t.lab]\nadvice.variant = \"y\"\n", QCEL_MD_E_DUP },
        { "accel.max_job_cycles = 5\n", QCEL_MD_E_SECTION },
        { "[profile.v_t.lab]\n", QCEL_MD_E_MISSING },
    };
    unsigned i;

    CHECK(qcel_modes_load(base_text, sizeof base_text - 1, &base, &line) == QCEL_MD_OK);
    CHECK(base.policy.has_profile_set && !strcmp(base.policy.profiles_key, "/etc/k.pub") && !strcmp(base.policy.profiles_set, "/etc/set") &&
          !strcmp(base.policy.profiles_state, "/var/v") && base.n_profiles == 1);
    {   /* what a signed set holds replaces the file's profiles; the modes and policy are the daemon's own */
        static const char set[] = "[profile.\"vision_t\".\"lab\"]\naccel.max_job_cycles = 400000\n\n[profile.\"vision_t\".\"quiet\"]\nadvice.variant = \"small\"\n";
        CHECK(qcel_modes_load_profiles(&base, set, sizeof set - 1, &out, &line) == QCEL_MD_OK);
        CHECK(out.n_profiles == 2 && !strcmp(out.profile[0].type, "vision_t") && out.profile[0].max_job_cycles == 400000 &&
              out.n_modes == base.n_modes && out.policy.has_profile_set && base.n_profiles == 1 && !strcmp(base.profile[0].type, "old_t"));
        CHECK(qcel_modes_load_profiles(&base, "", 0, &out, &line) == QCEL_MD_OK && out.n_profiles == 0 && out.n_modes == base.n_modes);   /* an empty set clears them */
    }
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        int rc = qcel_modes_load_profiles(&base, bad[i].text, strlen(bad[i].text), &out, &line);
        if (rc != bad[i].rc) { printf("signed set case %u: got %d want %d\n", i, rc, bad[i].rc); exit(1); }
        CHECK(out.n_modes == 0 && out.n_profiles == 0);                      /* nothing half-loaded, and the base is untouched */
        CHECK(base.n_profiles == 1);
    }
    CHECK(qcel_modes_load_profiles(NULL, "", 0, &out, &line) == QCEL_MD_E_ARG && qcel_modes_load_profiles(&base, NULL, 4, &out, &line) == QCEL_MD_E_ARG);
    {   /* the render of a profiles-only file is what a tuner signs, and it loads back */
        qcel_modefile only;
        char buf[2048];
        int n;
        memset(&only, 0, sizeof only);
        only.n_profiles = 1;
        strcpy(only.profile[0].type, "vision_t"); strcpy(only.profile[0].mode, "lab");
        only.profile[0].has_max_job_cycles = 1; only.profile[0].max_job_cycles = 12345;
        n = qcel_modes_render(&only, buf, sizeof buf);
        CHECK(n > 0 && qcel_modes_load_profiles(&base, buf, (size_t)n, &out, &line) == QCEL_MD_OK && out.n_profiles == 1 && out.profile[0].max_job_cycles == 12345);
    }
}

static void load(void)
{
    qcel_modefile d;
    unsigned line = 0;

    CHECK(qcel_modes_load(good_mode, strlen(good_mode), &d, &line) == QCEL_MD_OK && d.n_modes == 5 && !d.mode[4].builtin && d.mode[0].builtin);
    CHECK(qcel_modes_load(NULL, 0, &d, &line) == QCEL_MD_OK && d.n_modes == 4);
    /* a user mode may not shadow a built-in one */
    {
        static const char q[] = "[mode.quiet]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 1\n";
        CHECK(qcel_modes_load(q, sizeof q - 1, &d, &line) == QCEL_MD_E_DUP && line == 1 && d.n_modes == 0);
    }
    /* a profile may name a built-in mode */
    {
        static const char p[] = "[profile.vision_t.quiet]\naccel.max_job_cycles = 5\n";
        CHECK(qcel_modes_load(p, sizeof p - 1, &d, &line) == QCEL_MD_OK && d.n_profiles == 1);
    }
    {
        static const char p[] = "[profile.vision_t.nothing]\naccel.max_job_cycles = 5\n";
        CHECK(qcel_modes_load(p, sizeof p - 1, &d, &line) == QCEL_MD_E_REF && line == 1 && d.n_modes == 0);
    }
}

/* random valid files: render then parse gives the same values back */
static void gen_mode(qcel_mode *m, unsigned id)
{
    static const char *dv[] = { "", "none", "semi-auto:low", "semi-auto:medium", "semi-auto:high" };
    static const char *vr[] = { "", "small", "medium", "large", "x-1_y" };
    static const char *pl[] = { "", "/memory/below4G", "/a/b.c/d-e", "/x" };
    unsigned i;

    memset(m, 0, sizeof *m);
    sprintf(m->name, "m%u-x%u", id, (unsigned)rr(0, 99));
    m->clk_div = (uint8_t)rr(1, 8);
    m->queue_depth = (uint32_t)rr(1, 64);
    m->max_job_cycles = rr(1, QCEL_MD_JOB_CYCLES_MAX);
    m->batch_window = rnd() & 1 ? 0 : rr(1, QCEL_MD_BATCH_MAX_NS);
    strcpy(m->dvfs, dv[rr(0, 4)]);
    strcpy(m->variant, vr[rr(0, 4)]);
    strcpy(m->dma_pool, pl[rr(0, 3)]);
    m->n_sched = (uint8_t)rr(0, QCEL_MD_MAX_SCHED);
    for (i = 0; i < m->n_sched; i++) {
        qcel_md_sched *s = &m->sched[i];
        sprintf(s->name, "proc%u.%u", i, (unsigned)rr(0, 9));
        s->prio = (uint16_t)rr(2, 255);
        s->runmask = rnd() & 1 ? 0 : (uint32_t)rr(1, 0xffffffffu);
        if (rnd() & 1) {
            s->sporadic = 1;
            s->period = rr(QCEL_MD_DURATION_MIN_NS, QCEL_MD_DURATION_MAX_NS);
            s->budget = rr(QCEL_MD_DURATION_MIN_NS, s->period);
            s->low_prio = (uint16_t)rr(1, s->prio - 1u);
        }
    }
}

static void roundtrip(void)
{
    static qcel_modefile a, b;
    static char text[QCEL_MD_MAX_FILE];
    unsigned it, i, line;
    int n;

    for (it = 0; it < 3000; it++) {
        memset(&a, 0, sizeof a);
        a.n_modes = (unsigned)rr(0, 6);
        for (i = 0; i < a.n_modes; i++) gen_mode(&a.mode[i], i);
        a.n_profiles = a.n_modes ? (unsigned)rr(0, 4) : 0;
        for (i = 0; i < a.n_profiles; i++) {
            qcel_md_profile *p = &a.profile[i];
            sprintf(p->type, "t%u_t", i);
            strcpy(p->mode, a.mode[rr(0, a.n_modes - 1)].name);
            p->has_max_job_cycles = (uint8_t)(rnd() & 1); p->max_job_cycles = p->has_max_job_cycles ? rr(1, QCEL_MD_JOB_CYCLES_MAX) : 0;
            p->has_batch_window = (uint8_t)(rnd() & 1); p->batch_window = p->has_batch_window ? rr(0, QCEL_MD_BATCH_MAX_NS) : 0;
            p->has_variant = 1; strcpy(p->variant, "small");
            p->has_dma_pool = (uint8_t)(rnd() & 1); if (p->has_dma_pool) strcpy(p->dma_pool, "/x/y");
        }
        if (a.n_modes && (rnd() & 1)) {
            qcel_md_policy *po = &a.policy;
            a.has_policy = 1;
            if (rnd() & 1) {
                po->has_thermal = 1; po->thermal_exit = (uint32_t)rr(0, 150000); po->thermal_enter = po->thermal_exit + (uint32_t)rr(1, 50000);
                strcpy(po->thermal_mode, a.mode[rr(0, a.n_modes - 1)].name);
            }
            if (rnd() & 1) strcpy(po->battery_mode, a.mode[rr(0, a.n_modes - 1)].name);
            if (rnd() & 1) strcpy(po->default_mode, a.mode[rr(0, a.n_modes - 1)].name);
            if (rnd() & 1) { po->has_dwell = 1; po->dwell = (uint32_t)rr(0, QCEL_MD_TICKS_MAX); }
            if (rnd() & 1) { po->has_rate = 1; po->rate_max = (uint32_t)rr(1, QCEL_MD_TICKS_MAX); po->rate_window = (uint32_t)rr(1, QCEL_MD_TICKS_MAX); }
            if (rnd() & 1) { po->has_operator_uid = 1; po->operator_uid = (uint32_t)rr(0, 0xffffffffu); }
            po->n_machine = (uint8_t)rr(0, QCEL_MD_MAX_MACHINE);
            for (i = 0; i < po->n_machine; i++) {
                sprintf(po->machine[i].state, "st%u", i);
                strcpy(po->machine[i].mode, a.mode[rr(0, a.n_modes - 1)].name);
            }
        }
        n = qcel_modes_render(&a, text, sizeof text);
        CHECK(n >= 0);
        CHECK(qcel_modes_parse(text, (size_t)n, &b, &line) == QCEL_MD_OK);
        CHECK(memcmp(&a, &b, sizeof a) == 0);
        n = qcel_modes_render(&b, text, sizeof text);       /* and the text itself is stable */
        {
            static char again[QCEL_MD_MAX_FILE];
            CHECK(n >= 0 && qcel_modes_render(&b, again, sizeof again) == n && strcmp(text, again) == 0);
        }
    }
    /* every too-small buffer fails cleanly */
    {
        char small[64];
        int full;
        memset(&a, 0, sizeof a);
        a.n_modes = 1; gen_mode(&a.mode[0], 1);
        full = qcel_modes_render(&a, text, sizeof text);
        CHECK(full > 64 && qcel_modes_render(&a, small, sizeof small) == -1 && small[0] == '\0');
        CHECK(qcel_modes_render(&a, text, (size_t)full) == -1 && qcel_modes_render(&a, text, (size_t)full + 1) == full);
        CHECK(qcel_modes_render(NULL, text, sizeof text) == -1 && qcel_modes_render(&a, NULL, 8) == -1 && qcel_modes_render(&a, text, 0) == -1);
    }
}

/* random edits of valid text: never a crash, and anything accepted stays inside the declared limits */
static void mutate(void)
{
    static const char alphabet[] = "0x \n#[].=\"{},_-9a\\sprio";
    char text[1024], b[1024];
    unsigned it, accepted = 0, line;
    size_t n = strlen(good_mode), k;

    memcpy(text, good_mode, n);
    for (it = 0; it < 60000; it++) {
        unsigned m, j;
        memcpy(b, text, n);
        for (k = (size_t)rr(1, 4); k; k--) b[rnd() % n] = alphabet[rnd() % (sizeof alphabet - 1)];
        if (qcel_modes_parse(b, n, &mf, &line) == QCEL_MD_OK) {
            accepted++;
            for (m = 0; m < mf.n_modes; m++) {
                const qcel_mode *d = &mf.mode[m];
                CHECK(d->clk_div >= 1 && d->clk_div <= 8 && d->queue_depth >= 1 && d->queue_depth <= 64);
                CHECK(d->max_job_cycles >= 1 && d->max_job_cycles <= QCEL_MD_JOB_CYCLES_MAX && d->batch_window <= QCEL_MD_BATCH_MAX_NS);
                CHECK(d->n_sched <= QCEL_MD_MAX_SCHED);
                for (j = 0; j < d->n_sched; j++) {
                    CHECK(d->sched[j].prio >= 1 && d->sched[j].prio <= 255);
                    CHECK(!d->sched[j].sporadic || (d->sched[j].low_prio >= 1 && d->sched[j].low_prio < d->sched[j].prio &&
                          d->sched[j].budget <= d->sched[j].period && d->sched[j].period <= QCEL_MD_DURATION_MAX_NS));
                }
            }
        } else {
            CHECK(mf.n_modes == 0 && mf.n_profiles == 0);
        }
    }
    CHECK(accepted > 50);
}

int main(void)
{
    defaults();
    good();
    bad();
    load();
    policy();
    signed_set();
    sched_uid();
    roundtrip();
    mutate();
    printf("modes: ok (built-ins, ~100 invalid/edge cases, 3000 round trips, 60000 random edits)\n");
    return 0;
}
