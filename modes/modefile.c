#include "modefile.h"
#include <stdio.h>
#include <string.h>

/* The four modes every installation has. The numbers are judgment, tuned with the commissioning tuner on
   the user's own target; what the parser guarantees is only that they are in range. */
const char qcel_modes_builtin_text[] =
    "[mode.quiet]\n"
    "accel.clk_div = 4\n"
    "accel.queue_depth = 1\n"
    "accel.batch_window = \"0\"\n"
    "accel.max_job_cycles = 1_000_000\n"
    "cpu.dvfs = \"semi-auto:low\"\n"
    "advice.variant = \"small\"\n"
    "\n"
    "[mode.balanced]\n"
    "accel.clk_div = 2\n"
    "accel.queue_depth = 2\n"
    "accel.batch_window = \"1ms\"\n"
    "accel.max_job_cycles = 2_000_000\n"
    "cpu.dvfs = \"semi-auto:medium\"\n"
    "advice.variant = \"medium\"\n"
    "\n"
    "[mode.deadline-first]\n"
    "accel.clk_div = 1\n"
    "accel.queue_depth = 1\n"
    "accel.batch_window = \"0\"\n"
    "accel.max_job_cycles = 500_000\n"
    "cpu.dvfs = \"semi-auto:high\"\n"
    "advice.variant = \"medium\"\n"
    "\n"
    "[mode.max-throughput]\n"
    "accel.clk_div = 1\n"
    "accel.queue_depth = 2\n"
    "accel.batch_window = \"4ms\"\n"
    "accel.max_job_cycles = 8_000_000\n"
    "cpu.dvfs = \"semi-auto:high\"\n"
    "advice.variant = \"large\"\n";

static int is_ws(char c) { return c == ' ' || c == '\t'; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int hexval(char c)
{
    if (is_digit(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static void skip_ws(const char **p) { while (is_ws(**p)) (*p)++; }
static int at_end(const char *p) { while (is_ws(*p)) p++; return *p == '\0' || *p == '#'; }
static int is_delim(char c) { return c == '\0' || is_ws(c) || c == ',' || c == '}' || c == '#'; }

/* Strict unsigned: decimal (no leading zeros, "_" only between digits) or 0x hex. */
static int parse_uint(const char **pp, uint64_t *v)
{
    const char *p = *pp;
    uint64_t acc = 0;
    int base = 10, digits = 0, last_us = 0;

    if (p[0] == '0' && p[1] == 'x') { base = 16; p += 2; }
    else if (p[0] == '0' && (is_digit(p[1]) || p[1] == '_')) return QCEL_MD_E_NUM;
    for (;; p++) {
        int d;
        if (*p == '_') { if (!digits || last_us) return QCEL_MD_E_NUM; last_us = 1; continue; }
        d = base == 16 ? hexval(*p) : (is_digit(*p) ? *p - '0' : -1);
        if (d < 0) break;
        if (acc > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) return QCEL_MD_E_NUM;
        acc = acc * (uint64_t)base + (uint64_t)d;
        digits++; last_us = 0;
    }
    if (!digits || last_us || !is_delim(*p)) return QCEL_MD_E_NUM;
    *v = acc; *pp = p;
    return QCEL_MD_OK;
}

/* "text" without escapes: printable ASCII except quote and backslash. */
static int parse_str(const char **pp, char *dst, size_t cap)
{
    const char *p = *pp;
    size_t n = 0;
    if (*p != '"') return QCEL_MD_E_VALUE;
    for (p++; *p != '"'; p++) {
        if (*p < 0x20 || *p > 0x7e || *p == '\\') return QCEL_MD_E_VALUE;   /* also catches the line's end */
        if (n + 1 >= cap) return QCEL_MD_E_VALUE;
        dst[n++] = *p;
    }
    dst[n] = '\0';
    *pp = p + 1;
    return QCEL_MD_OK;
}

static int mode_name_ok(const char *s)
{
    size_t i, n = strlen(s);
    if (n == 0 || n >= QCEL_MD_NAME_LEN || !(s[0] >= 'a' && s[0] <= 'z')) return 0;
    for (i = 1; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || is_digit(s[i]) || s[i] == '-')) return 0;
    return s[n - 1] != '-';
}

static int type_name_ok(const char *s)
{
    size_t i, n = strlen(s);
    if (n == 0 || n >= QCEL_MD_TYPE_LEN || !(s[0] >= 'a' && s[0] <= 'z')) return 0;
    for (i = 1; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || is_digit(s[i]) || s[i] == '_')) return 0;
    return 1;
}

static int proc_name_ok(const char *s)
{
    size_t i, n = strlen(s);
    if (n == 0 || n >= QCEL_MD_NAME_LEN) return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || is_digit(c) || c == '_' || c == '.' || c == '-')) return 0;
    }
    return 1;
}

static int token_ok(const char *s)
{
    size_t i, n = strlen(s);
    if (n == 0 || n >= QCEL_MD_NAME_LEN) return 0;
    for (i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || is_digit(s[i]) || s[i] == '_' || s[i] == '-')) return 0;
    return 1;
}

static int path_ok(const char *s)
{
    const char *p = s + 1;
    if (s[0] != '/' || !s[1]) return 0;
    for (;;) {
        size_t n = 0;
        while (p[n] && p[n] != '/') {
            char c = p[n];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || is_digit(c) || c == '_' || c == '.' || c == '-')) return 0;
            n++;
        }
        if (n == 0 || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return 0;
        if (!p[n]) return 1;
        p += n + 1;
    }
}

static int dvfs_ok(const char *s)
{
    return !strcmp(s, "none") || !strcmp(s, "semi-auto:low") || !strcmp(s, "semi-auto:medium") || !strcmp(s, "semi-auto:high");
}

/* "0" or digits followed by ns, us, ms or s. */
static int parse_duration(const char *s, uint64_t *ns)
{
    uint64_t v = 0, mult;
    size_t i = 0;
    int digits = 0;

    if (s[0] == '0' && s[1] == '\0') { *ns = 0; return QCEL_MD_OK; }
    if (s[0] == '0') return QCEL_MD_E_VALUE;
    for (; is_digit(s[i]); i++, digits++) {
        if (v > (UINT64_MAX - (uint64_t)(s[i] - '0')) / 10) return QCEL_MD_E_NUM;
        v = v * 10 + (uint64_t)(s[i] - '0');
    }
    if (!digits) return QCEL_MD_E_VALUE;
    if (!strcmp(s + i, "ns")) mult = 1;
    else if (!strcmp(s + i, "us")) mult = 1000;
    else if (!strcmp(s + i, "ms")) mult = 1000000;
    else if (!strcmp(s + i, "s")) mult = 1000000000;
    else return QCEL_MD_E_VALUE;
    if (v > UINT64_MAX / mult) return QCEL_MD_E_NUM;
    *ns = v * mult;
    return QCEL_MD_OK;
}

static int parse_runmask(const char *s, uint32_t *m)
{
    uint32_t v = 0;
    size_t i, n = strlen(s);
    if (n < 3 || n > 10 || s[0] != '0' || s[1] != 'x') return QCEL_MD_E_VALUE;
    for (i = 2; i < n; i++) {
        int d = hexval(s[i]);
        if (d < 0) return QCEL_MD_E_VALUE;
        v = v << 4 | (uint32_t)d;
    }
    if (v == 0) return QCEL_MD_E_VALUE;
    *m = v;
    return QCEL_MD_OK;
}

/* One dotted key or header path: bare segments [A-Za-z0-9_-] or "quoted" ones. */
#define MAX_SEG 4
#define SEG_LEN QCEL_MD_PATH_LEN
static int parse_path(const char **pp, char seg[MAX_SEG][SEG_LEN], int *n)
{
    const char *p = *pp;
    int rc;
    *n = 0;
    for (;;) {
        skip_ws(&p);
        if (*n == MAX_SEG) return QCEL_MD_E_SYNTAX;
        if (*p == '"') {
            if ((rc = parse_str(&p, seg[*n], SEG_LEN)) != 0) return QCEL_MD_E_SYNTAX;
        } else {
            size_t l = 0;
            while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || is_digit(*p) || *p == '_' || *p == '-') {
                if (l + 1 >= SEG_LEN) return QCEL_MD_E_SYNTAX;
                seg[*n][l++] = *p++;
            }
            if (!l) return QCEL_MD_E_SYNTAX;
            seg[*n][l] = '\0';
        }
        (*n)++;
        skip_ws(&p);
        if (*p == '.') { p++; continue; }
        break;
    }
    *pp = p;
    return QCEL_MD_OK;
}

enum { K_CLK = 1, K_QDEPTH = 2, K_JOB = 4, K_BATCH = 8, K_POOL = 16, K_DVFS = 32, K_VARIANT = 64,
       K_TENTER = 128, K_TEXIT = 256, K_TMODE = 512, K_BATT = 1024, K_DEFAULT = 2048, K_DWELL = 4096, K_RMAX = 8192,
       K_RWIN = 16384, K_OPUID = 32768, K_PKEY = 65536, K_PSET = 131072, K_PSTATE = 262144 };

typedef struct {
    qcel_modefile *out;
    int builtin;              /* the text being parsed is the built-in one */
    int profiles_only;        /* a signed profile set: nothing but profile tables */
    int kind;                 /* 0 none, 1 mode, 2 profile, 3 policy */
    qcel_mode *cm;
    qcel_md_profile *cp;
    unsigned seen, sec_line;
    unsigned prof_line[QCEL_MD_MAX_PROFILES];
    unsigned pol_line;
} state;

static int close_section(state *st, unsigned *err_line)
{
    if (st->kind == 1 && (st->seen & (K_CLK | K_QDEPTH | K_JOB)) != (K_CLK | K_QDEPTH | K_JOB)) {
        *err_line = st->sec_line;
        return QCEL_MD_E_MISSING;
    }
    if (st->kind == 2 && !(st->seen & (K_JOB | K_BATCH | K_POOL | K_VARIANT))) {
        *err_line = st->sec_line;
        return QCEL_MD_E_MISSING;
    }
    if (st->kind == 3) {
        const qcel_md_policy *po = &st->out->policy;
        unsigned t = st->seen & (K_TENTER | K_TEXIT | K_TMODE);
        if (t && t != (K_TENTER | K_TEXIT | K_TMODE)) { *err_line = st->sec_line; return QCEL_MD_E_MISSING; }
        if (t && po->thermal_exit >= po->thermal_enter) { *err_line = st->sec_line; return QCEL_MD_E_VALUE; }   /* exit below enter */
        if (!!(st->seen & K_RMAX) != !!(st->seen & K_RWIN)) { *err_line = st->sec_line; return QCEL_MD_E_MISSING; }
        {   unsigned ps = st->seen & (K_PKEY | K_PSET | K_PSTATE);
            if (ps && ps != (K_PKEY | K_PSET | K_PSTATE)) { *err_line = st->sec_line; return QCEL_MD_E_MISSING; }   /* all three or none */
            st->out->policy.has_profile_set = ps ? 1 : 0; }
        st->out->policy.has_thermal = t ? 1 : 0;
        st->pol_line = st->sec_line;
    }
    st->kind = 0;
    return QCEL_MD_OK;
}

static int open_section(state *st, char seg[MAX_SEG][SEG_LEN], int n)
{
    qcel_modefile *o = st->out;
    unsigned i;

    st->seen = 0;
    if (st->profiles_only && !(n == 3 && !strcmp(seg[0], "profile"))) return QCEL_MD_E_SECTION;   /* a signed set holds profiles only */
    if (n == 2 && !strcmp(seg[0], "mode")) {
        if (!mode_name_ok(seg[1])) return QCEL_MD_E_NAME;
        for (i = 0; i < o->n_modes; i++)
            if (!strcmp(o->mode[i].name, seg[1])) return QCEL_MD_E_DUP;
        if (o->n_modes == QCEL_MD_MAX_MODES) return QCEL_MD_E_LIMIT;
        st->cm = &o->mode[o->n_modes++];
        memset(st->cm, 0, sizeof *st->cm);
        memcpy(st->cm->name, seg[1], strlen(seg[1]) + 1);
        st->cm->builtin = (uint8_t)st->builtin;
        st->kind = 1;
        return QCEL_MD_OK;
    }
    if (n == 3 && !strcmp(seg[0], "profile")) {
        if (!type_name_ok(seg[1]) || !mode_name_ok(seg[2])) return QCEL_MD_E_NAME;
        for (i = 0; i < o->n_profiles; i++)
            if (!strcmp(o->profile[i].type, seg[1]) && !strcmp(o->profile[i].mode, seg[2])) return QCEL_MD_E_DUP;
        if (o->n_profiles == QCEL_MD_MAX_PROFILES) return QCEL_MD_E_LIMIT;
        st->prof_line[o->n_profiles] = st->sec_line;
        st->cp = &o->profile[o->n_profiles++];
        memset(st->cp, 0, sizeof *st->cp);
        memcpy(st->cp->type, seg[1], strlen(seg[1]) + 1);
        memcpy(st->cp->mode, seg[2], strlen(seg[2]) + 1);
        st->kind = 2;
        return QCEL_MD_OK;
    }
    if (n == 1 && !strcmp(seg[0], "policy")) {
        if (o->has_policy) return QCEL_MD_E_DUP;
        o->has_policy = 1;
        memset(&o->policy, 0, sizeof o->policy);
        st->kind = 3;
        return QCEL_MD_OK;
    }
    return QCEL_MD_E_SECTION;
}

/* { prio = N, runmask = "0x..", sporadic = { budget = "..", period = "..", low = N } } */
static int parse_sporadic(const char **pp, qcel_md_sched *s)
{
    const char *p = *pp;
    unsigned have = 0;
    uint64_t v;
    char str[32];
    int rc;

    if (*p != '{') return QCEL_MD_E_VALUE;
    p++;
    for (;;) {
        char key[16];
        size_t l = 0;
        skip_ws(&p);
        while (*p >= 'a' && *p <= 'z' && l + 1 < sizeof key) key[l++] = *p++;
        key[l] = '\0';
        skip_ws(&p);
        if (!l || *p != '=') return QCEL_MD_E_SYNTAX;
        p++; skip_ws(&p);
        if (!strcmp(key, "budget") || !strcmp(key, "period")) {
            int budget = key[0] == 'b';
            if (have & (budget ? 1u : 2u)) return QCEL_MD_E_DUP;
            if ((rc = parse_str(&p, str, sizeof str)) != 0 || (rc = parse_duration(str, &v)) != 0) return rc;
            if (v < QCEL_MD_DURATION_MIN_NS || v > QCEL_MD_DURATION_MAX_NS) return QCEL_MD_E_VALUE;
            if (budget) s->budget = v; else s->period = v;
            have |= budget ? 1u : 2u;
        } else if (!strcmp(key, "low")) {
            if (have & 4u) return QCEL_MD_E_DUP;
            if ((rc = parse_uint(&p, &v)) != 0) return rc;
            if (v < 1 || v > 255) return QCEL_MD_E_VALUE;
            s->low_prio = (uint16_t)v;
            have |= 4u;
        } else {
            return QCEL_MD_E_KEY;
        }
        skip_ws(&p);
        if (*p == ',') { p++; continue; }
        if (*p == '}') { p++; break; }
        return QCEL_MD_E_SYNTAX;
    }
    if (have != 7u) return QCEL_MD_E_MISSING;
    if (s->budget > s->period) return QCEL_MD_E_VALUE;
    s->sporadic = 1;
    *pp = p;
    return QCEL_MD_OK;
}

static int parse_sched(const char **pp, qcel_md_sched *s)
{
    const char *p = *pp;
    unsigned have = 0;
    uint64_t v;
    char str[32];
    int rc;

    if (*p != '{') return QCEL_MD_E_VALUE;
    p++;
    for (;;) {
        char key[16];
        size_t l = 0;
        skip_ws(&p);
        while (*p >= 'a' && *p <= 'z' && l + 1 < sizeof key) key[l++] = *p++;
        key[l] = '\0';
        skip_ws(&p);
        if (!l || *p != '=') return QCEL_MD_E_SYNTAX;
        p++; skip_ws(&p);
        if (!strcmp(key, "prio")) {
            if (have & 1u) return QCEL_MD_E_DUP;
            if ((rc = parse_uint(&p, &v)) != 0) return rc;
            if (v < 1 || v > 255) return QCEL_MD_E_VALUE;
            s->prio = (uint16_t)v;
            have |= 1u;
        } else if (!strcmp(key, "runmask")) {
            if (have & 2u) return QCEL_MD_E_DUP;
            if ((rc = parse_str(&p, str, sizeof str)) != 0 || (rc = parse_runmask(str, &s->runmask)) != 0) return rc;
            have |= 2u;
        } else if (!strcmp(key, "sporadic")) {
            if (have & 4u) return QCEL_MD_E_DUP;
            if ((rc = parse_sporadic(&p, s)) != 0) return rc;
            have |= 4u;
        } else if (!strcmp(key, "uid")) {
            if (have & 8u) return QCEL_MD_E_DUP;
            if ((rc = parse_uint(&p, &v)) != 0) return rc;
            if (v > 0xfffffffeu) return QCEL_MD_E_VALUE;
            s->uid = (uint32_t)v;
            have |= 8u;
        } else {
            return QCEL_MD_E_KEY;
        }
        skip_ws(&p);
        if (*p == ',') { p++; continue; }
        if (*p == '}') { p++; break; }
        return QCEL_MD_E_SYNTAX;
    }
    if (!(have & 1u)) return QCEL_MD_E_MISSING;
    if (s->sporadic && s->low_prio >= s->prio) return QCEL_MD_E_VALUE;   /* the fallback priority is below the normal one */
    *pp = p;
    return QCEL_MD_OK;
}

static int set_policy_key(state *st, char seg[MAX_SEG][SEG_LEN], int n, const char **pp)
{
    qcel_md_policy *po = &st->out->policy;
    const char *p = *pp;
    uint64_t v;
    char str[QCEL_MD_PATH_LEN];
    unsigned bit = 0;
    int rc;

    if (n == 2 && !strcmp(seg[0], "thermal") && !strcmp(seg[1], "enter")) bit = K_TENTER;
    else if (n == 2 && !strcmp(seg[0], "thermal") && !strcmp(seg[1], "exit")) bit = K_TEXIT;
    else if (n == 2 && !strcmp(seg[0], "thermal") && !strcmp(seg[1], "mode")) bit = K_TMODE;
    else if (n == 2 && !strcmp(seg[0], "power") && !strcmp(seg[1], "battery")) bit = K_BATT;
    else if (n == 1 && !strcmp(seg[0], "default")) bit = K_DEFAULT;
    else if (n == 1 && !strcmp(seg[0], "dwell")) bit = K_DWELL;
    else if (n == 2 && !strcmp(seg[0], "rate") && !strcmp(seg[1], "max")) bit = K_RMAX;
    else if (n == 2 && !strcmp(seg[0], "rate") && !strcmp(seg[1], "window")) bit = K_RWIN;
    else if (n == 2 && !strcmp(seg[0], "operator") && !strcmp(seg[1], "uid")) bit = K_OPUID;
    else if (n == 2 && !strcmp(seg[0], "profiles") && !strcmp(seg[1], "key")) bit = K_PKEY;
    else if (n == 2 && !strcmp(seg[0], "profiles") && !strcmp(seg[1], "set")) bit = K_PSET;
    else if (n == 2 && !strcmp(seg[0], "profiles") && !strcmp(seg[1], "state")) bit = K_PSTATE;
    else if (n == 2 && !strcmp(seg[0], "machine")) {
        unsigned i;
        if (!token_ok(seg[1])) return QCEL_MD_E_NAME;
        for (i = 0; i < po->n_machine; i++)
            if (!strcmp(po->machine[i].state, seg[1])) return QCEL_MD_E_DUP;
        if (po->n_machine == QCEL_MD_MAX_MACHINE) return QCEL_MD_E_LIMIT;
        if ((rc = parse_str(&p, str, sizeof str)) != 0) return rc;
        if (!mode_name_ok(str)) return QCEL_MD_E_NAME;
        memcpy(po->machine[po->n_machine].state, seg[1], strlen(seg[1]) + 1);
        memcpy(po->machine[po->n_machine].mode, str, strlen(str) + 1);
        po->n_machine++;
        *pp = p;
        return QCEL_MD_OK;
    } else return QCEL_MD_E_KEY;
    if (st->seen & bit) return QCEL_MD_E_DUP;
    switch (bit) {
    case K_TENTER: case K_TEXIT:
        if ((rc = parse_uint(&p, &v)) != 0) return rc;
        if (v > 200000) return QCEL_MD_E_VALUE;
        if (bit == K_TENTER) po->thermal_enter = (uint32_t)v; else po->thermal_exit = (uint32_t)v;
        break;
    case K_TMODE: case K_BATT: case K_DEFAULT:
        if ((rc = parse_str(&p, str, sizeof str)) != 0) return rc;
        if (!mode_name_ok(str)) return QCEL_MD_E_NAME;
        memcpy(bit == K_TMODE ? po->thermal_mode : bit == K_BATT ? po->battery_mode : po->default_mode, str, strlen(str) + 1);
        break;
    case K_DWELL: case K_RMAX: case K_RWIN:
        if ((rc = parse_uint(&p, &v)) != 0) return rc;
        if (v > QCEL_MD_TICKS_MAX || (bit != K_DWELL && v == 0)) return QCEL_MD_E_VALUE;
        if (bit == K_DWELL) { po->dwell = (uint32_t)v; po->has_dwell = 1; }
        else if (bit == K_RMAX) { po->rate_max = (uint32_t)v; po->has_rate = 1; }
        else po->rate_window = (uint32_t)v;
        break;
    case K_PKEY: case K_PSET: case K_PSTATE:
        if ((rc = parse_str(&p, str, sizeof str)) != 0) return rc;
        if (!path_ok(str)) return QCEL_MD_E_PATH;
        memcpy(bit == K_PKEY ? po->profiles_key : bit == K_PSET ? po->profiles_set : po->profiles_state, str, strlen(str) + 1);
        break;
    case K_OPUID:
        if ((rc = parse_uint(&p, &v)) != 0) return rc;
        if (v > 0xffffffffu) return QCEL_MD_E_VALUE;
        po->operator_uid = (uint32_t)v; po->has_operator_uid = 1;
        break;
    default:
        return QCEL_MD_E_KEY;
    }
    st->seen |= bit;
    *pp = p;
    return QCEL_MD_OK;
}

static int set_key(state *st, char seg[MAX_SEG][SEG_LEN], int n, const char **pp)
{
    const char *p = *pp;
    uint64_t v;
    char str[QCEL_MD_PATH_LEN];
    int rc;
    unsigned bit = 0;
    int mode = st->kind == 1;

    if (st->kind == 0) return QCEL_MD_E_SECTION;
    if (st->kind == 3) return set_policy_key(st, seg, n, pp);
    if (n == 2 && !strcmp(seg[0], "accel") && !strcmp(seg[1], "clk_div")) bit = K_CLK;
    else if (n == 2 && !strcmp(seg[0], "accel") && !strcmp(seg[1], "queue_depth")) bit = K_QDEPTH;
    else if (n == 2 && !strcmp(seg[0], "accel") && !strcmp(seg[1], "max_job_cycles")) bit = K_JOB;
    else if (n == 2 && !strcmp(seg[0], "accel") && !strcmp(seg[1], "batch_window")) bit = K_BATCH;
    else if (n == 2 && !strcmp(seg[0], "accel") && !strcmp(seg[1], "dma_pool")) bit = K_POOL;
    else if (n == 2 && !strcmp(seg[0], "cpu") && !strcmp(seg[1], "dvfs")) bit = K_DVFS;
    else if (n == 2 && !strcmp(seg[0], "advice") && !strcmp(seg[1], "variant")) bit = K_VARIANT;
    else if (n == 2 && !strcmp(seg[0], "sched")) bit = 0x100;
    else return QCEL_MD_E_KEY;
    /* the machine-wide knobs and the scheduling of named processes belong to the mode, not to a client */
    if (!mode && (bit == K_CLK || bit == K_QDEPTH || bit == K_DVFS || bit == 0x100)) return QCEL_MD_E_KEY;

    if (bit == 0x100) {
        qcel_md_sched *s;
        unsigned i;
        if (!proc_name_ok(seg[1])) return QCEL_MD_E_NAME;
        for (i = 0; i < st->cm->n_sched; i++)
            if (!strcmp(st->cm->sched[i].name, seg[1])) return QCEL_MD_E_DUP;
        if (st->cm->n_sched == QCEL_MD_MAX_SCHED) return QCEL_MD_E_LIMIT;
        s = &st->cm->sched[st->cm->n_sched];
        memset(s, 0, sizeof *s);
        memcpy(s->name, seg[1], strlen(seg[1]) + 1);
        if ((rc = parse_sched(&p, s)) != 0) return rc;
        st->cm->n_sched++;
        *pp = p;
        return QCEL_MD_OK;
    }
    if (st->seen & bit) return QCEL_MD_E_DUP;
    switch (bit) {
    case K_CLK:
        if ((rc = parse_uint(&p, &v)) != 0) return rc;
        if (v < QCEL_MD_CLK_MIN || v > QCEL_MD_CLK_MAX) return QCEL_MD_E_VALUE;
        st->cm->clk_div = (uint8_t)v;
        break;
    case K_QDEPTH:
        if ((rc = parse_uint(&p, &v)) != 0) return rc;
        if (v < 1 || v > QCEL_MD_QUEUE_MAX) return QCEL_MD_E_VALUE;
        st->cm->queue_depth = (uint32_t)v;
        break;
    case K_JOB:
        if ((rc = parse_uint(&p, &v)) != 0) return rc;
        if (v < 1 || v > QCEL_MD_JOB_CYCLES_MAX) return QCEL_MD_E_VALUE;
        if (mode) st->cm->max_job_cycles = v; else { st->cp->max_job_cycles = v; st->cp->has_max_job_cycles = 1; }
        break;
    case K_BATCH:
        if ((rc = parse_str(&p, str, sizeof str)) != 0 || (rc = parse_duration(str, &v)) != 0) return rc;
        if (v > QCEL_MD_BATCH_MAX_NS) return QCEL_MD_E_VALUE;
        if (mode) st->cm->batch_window = v; else { st->cp->batch_window = v; st->cp->has_batch_window = 1; }
        break;
    case K_POOL:
        if ((rc = parse_str(&p, str, sizeof str)) != 0) return rc;
        if (!path_ok(str)) return QCEL_MD_E_PATH;
        memcpy(mode ? st->cm->dma_pool : st->cp->dma_pool, str, strlen(str) + 1);
        if (!mode) st->cp->has_dma_pool = 1;
        break;
    case K_DVFS:
        if ((rc = parse_str(&p, str, sizeof str)) != 0) return rc;
        if (!dvfs_ok(str)) return QCEL_MD_E_VALUE;
        memcpy(st->cm->dvfs, str, strlen(str) + 1);
        break;
    case K_VARIANT:
        if ((rc = parse_str(&p, str, sizeof str)) != 0) return rc;
        if (!token_ok(str)) return QCEL_MD_E_VALUE;
        memcpy(mode ? st->cm->variant : st->cp->variant, str, strlen(str) + 1);
        if (!mode) st->cp->has_variant = 1;
        break;
    default:
        return QCEL_MD_E_KEY;
    }
    st->seen |= bit;
    *pp = p;
    return QCEL_MD_OK;
}

static int parse_into(qcel_modefile *out, int builtin, int profiles_only, const char *buf, size_t len, unsigned *err_line)
{
    state st;
    size_t pos = 0;
    unsigned line = 0;
    int rc = QCEL_MD_OK;
    unsigned i;
    unsigned first_prof = out->n_profiles;

    memset(&st, 0, sizeof st);
    st.out = out; st.builtin = builtin; st.profiles_only = profiles_only;
    if (len > QCEL_MD_MAX_FILE) { *err_line = 0; return QCEL_MD_E_TOOBIG; }
    if (len && memchr(buf, 0, len)) {
        for (i = 0; i < len && buf[i]; i++) if (buf[i] == '\n') line++;
        *err_line = line + 1;
        return QCEL_MD_E_NUL;
    }
    while (pos < len) {
        char t[QCEL_MD_MAX_LINE + 1];
        const char *p = t;
        size_t n = 0;
        char seg[MAX_SEG][SEG_LEN];
        int nseg;

        while (pos + n < len && buf[pos + n] != '\n') n++;
        line++;
        if (n > QCEL_MD_MAX_LINE) { rc = QCEL_MD_E_LINE; goto fail; }
        for (i = 0; i < n; i++) {
            unsigned char c = (unsigned char)buf[pos + i];
            if (c >= 0x80 || (c < 0x20 && c != '\t' && c != '\r')) { rc = QCEL_MD_E_CHAR; goto fail; }
            t[i] = (char)c;
        }
        t[n] = '\0';
        if (n && t[n - 1] == '\r') t[n - 1] = '\0';
        pos += n + 1;
        skip_ws(&p);
        if (*p == '\0' || *p == '#') continue;
        if (*p == '[') {
            if ((rc = close_section(&st, err_line)) != 0) return rc;
            p++;
            if ((rc = parse_path(&p, seg, &nseg)) != 0) goto fail;
            skip_ws(&p);
            if (*p != ']') { rc = QCEL_MD_E_SYNTAX; goto fail; }
            p++;
            if (!at_end(p)) { rc = QCEL_MD_E_SYNTAX; goto fail; }
            st.sec_line = line;
            if ((rc = open_section(&st, seg, nseg)) != 0) goto fail;
            continue;
        }
        if ((rc = parse_path(&p, seg, &nseg)) != 0) goto fail;
        skip_ws(&p);
        if (*p != '=') { rc = QCEL_MD_E_SYNTAX; goto fail; }
        p++; skip_ws(&p);
        if ((rc = set_key(&st, seg, nseg, &p)) != 0) goto fail;
        if (!at_end(p)) { rc = QCEL_MD_E_SYNTAX; goto fail; }
    }
    if ((rc = close_section(&st, err_line)) != 0) return rc;
    for (i = first_prof; i < out->n_profiles; i++) {   /* every profile names a mode that exists */
        if (!qcel_modes_find(out, out->profile[i].mode)) { *err_line = st.prof_line[i]; return QCEL_MD_E_REF; }
    }
    if (out->has_policy) {          /* every mode the policy names exists */
        const qcel_md_policy *po = &out->policy;
        const char *names[3 + QCEL_MD_MAX_MACHINE];
        unsigned nn = 0;
        if (po->has_thermal) names[nn++] = po->thermal_mode;
        if (po->battery_mode[0]) names[nn++] = po->battery_mode;
        if (po->default_mode[0]) names[nn++] = po->default_mode;
        for (i = 0; i < po->n_machine; i++) names[nn++] = po->machine[i].mode;
        for (i = 0; i < nn; i++)
            if (!qcel_modes_find(out, names[i])) { *err_line = st.pol_line; return QCEL_MD_E_REF; }
    }
    return QCEL_MD_OK;
fail:
    *err_line = line;
    return rc;
}

int qcel_modes_parse(const char *buf, size_t len, qcel_modefile *out, unsigned *err_line)
{
    unsigned dummy, *e = err_line ? err_line : &dummy;
    int rc;
    *e = 0;
    if (!out) return QCEL_MD_E_ARG;
    memset(out, 0, sizeof *out);
    if (!buf && len) return QCEL_MD_E_ARG;
    rc = parse_into(out, 0, 0, buf, len, e);
    if (rc) memset(out, 0, sizeof *out);
    return rc;
}

int qcel_modes_defaults(qcel_modefile *out)
{
    unsigned line;
    int rc;
    if (!out) return QCEL_MD_E_ARG;
    memset(out, 0, sizeof *out);
    rc = parse_into(out, 1, 0, qcel_modes_builtin_text, strlen(qcel_modes_builtin_text), &line);
    if (rc) memset(out, 0, sizeof *out);
    return rc;
}

int qcel_modes_load(const char *user, size_t len, qcel_modefile *out, unsigned *err_line)
{
    unsigned dummy, *e = err_line ? err_line : &dummy;
    int rc;
    *e = 0;
    if (!out) return QCEL_MD_E_ARG;
    if (!user && len) { memset(out, 0, sizeof *out); return QCEL_MD_E_ARG; }
    if ((rc = qcel_modes_defaults(out)) != 0) return rc;
    rc = parse_into(out, 0, 0, user ? user : "", len, e);
    if (rc) memset(out, 0, sizeof *out);
    return rc;
}

int qcel_modes_load_profiles(const qcel_modefile *base, const char *text, size_t len, qcel_modefile *out, unsigned *err_line)
{
    unsigned dummy, *e = err_line ? err_line : &dummy;
    int rc;

    *e = 0;
    if (!out) return QCEL_MD_E_ARG;
    if (!base || (!text && len)) { memset(out, 0, sizeof *out); return QCEL_MD_E_ARG; }
    *out = *base;
    out->n_profiles = 0;
    memset(out->profile, 0, sizeof out->profile);
    rc = parse_into(out, 0, 1, text ? text : "", len, e);
    if (rc) memset(out, 0, sizeof *out);
    return rc;
}

int qcel_modes_name_ok(const char *s) { return s && mode_name_ok(s); }
int qcel_modes_token_ok(const char *s) { return s && token_ok(s); }

const qcel_mode *qcel_modes_find(const qcel_modefile *m, const char *name)
{
    unsigned i;
    if (!m || !name) return NULL;
    for (i = 0; i < m->n_modes; i++)
        if (!strcmp(m->mode[i].name, name)) return &m->mode[i];
    return NULL;
}

/* ---- canonical text ---- */

typedef struct { char *b; size_t cap, len; int over; } sbuf;

static void put(sbuf *s, const char *t)
{
    size_t l = strlen(t);
    if (s->over || l >= s->cap - s->len) { s->over = 1; return; }
    memcpy(s->b + s->len, t, l + 1);
    s->len += l;
}

static void putf(sbuf *s, const char *fmt, unsigned long long a, unsigned long long b)
{
    char t[96];
    snprintf(t, sizeof t, fmt, a, b);
    put(s, t);
}

static void put_dur(sbuf *s, uint64_t ns)
{
    if (ns == 0) put(s, "\"0\"");
    else putf(s, "\"%lluns\"%.0llu", ns, 0);
}

int qcel_modes_render(const qcel_modefile *m, char *buf, size_t cap)
{
    sbuf s;
    unsigned i, k;
    if (!m || !buf || cap == 0) return -1;
    s.b = buf; s.cap = cap; s.len = 0; s.over = 0;
    buf[0] = '\0';
    for (i = 0; i < m->n_modes; i++) {
        const qcel_mode *d = &m->mode[i];
        if (d->builtin) continue;
        put(&s, "[mode.\""); put(&s, d->name); put(&s, "\"]\n");
        putf(&s, "accel.clk_div = %llu%.0llu\n", d->clk_div, 0);
        putf(&s, "accel.queue_depth = %llu%.0llu\n", d->queue_depth, 0);
        putf(&s, "accel.max_job_cycles = %llu%.0llu\n", d->max_job_cycles, 0);
        put(&s, "accel.batch_window = "); put_dur(&s, d->batch_window); put(&s, "\n");
        if (d->dma_pool[0]) { put(&s, "accel.dma_pool = \""); put(&s, d->dma_pool); put(&s, "\"\n"); }
        if (d->dvfs[0]) { put(&s, "cpu.dvfs = \""); put(&s, d->dvfs); put(&s, "\"\n"); }
        if (d->variant[0]) { put(&s, "advice.variant = \""); put(&s, d->variant); put(&s, "\"\n"); }
        for (k = 0; k < d->n_sched; k++) {
            const qcel_md_sched *c = &d->sched[k];
            put(&s, "sched.\""); put(&s, c->name); put(&s, "\" = { ");
            putf(&s, "prio = %llu%.0llu", c->prio, 0);
            if (c->uid) putf(&s, ", uid = %llu%.0llu", c->uid, 0);
            if (c->runmask) putf(&s, ", runmask = \"0x%llx\"%.0llu", c->runmask, 0);
            if (c->sporadic) {
                put(&s, ", sporadic = { budget = "); put_dur(&s, c->budget);
                put(&s, ", period = "); put_dur(&s, c->period);
                putf(&s, ", low = %llu%.0llu }", c->low_prio, 0);
            }
            put(&s, " }\n");
        }
        put(&s, "\n");
    }
    for (i = 0; i < m->n_profiles; i++) {
        const qcel_md_profile *p = &m->profile[i];
        put(&s, "[profile.\""); put(&s, p->type); put(&s, "\".\""); put(&s, p->mode); put(&s, "\"]\n");
        if (p->has_max_job_cycles) putf(&s, "accel.max_job_cycles = %llu%.0llu\n", p->max_job_cycles, 0);
        if (p->has_batch_window) { put(&s, "accel.batch_window = "); put_dur(&s, p->batch_window); put(&s, "\n"); }
        if (p->has_dma_pool) { put(&s, "accel.dma_pool = \""); put(&s, p->dma_pool); put(&s, "\"\n"); }
        if (p->has_variant) { put(&s, "advice.variant = \""); put(&s, p->variant); put(&s, "\"\n"); }
        put(&s, "\n");
    }
    if (m->has_policy) {
        const qcel_md_policy *po = &m->policy;
        put(&s, "[policy]\n");
        if (po->has_thermal) {
            putf(&s, "thermal.enter = %llu%.0llu\n", po->thermal_enter, 0);
            putf(&s, "thermal.exit = %llu%.0llu\n", po->thermal_exit, 0);
            put(&s, "thermal.mode = \""); put(&s, po->thermal_mode); put(&s, "\"\n");
        }
        if (po->battery_mode[0]) { put(&s, "power.battery = \""); put(&s, po->battery_mode); put(&s, "\"\n"); }
        if (po->default_mode[0]) { put(&s, "default = \""); put(&s, po->default_mode); put(&s, "\"\n"); }
        if (po->has_dwell) putf(&s, "dwell = %llu%.0llu\n", po->dwell, 0);
        if (po->has_rate) {
            putf(&s, "rate.max = %llu%.0llu\n", po->rate_max, 0);
            putf(&s, "rate.window = %llu%.0llu\n", po->rate_window, 0);
        }
        if (po->has_operator_uid) putf(&s, "operator.uid = %llu%.0llu\n", po->operator_uid, 0);
        if (po->has_profile_set) {
            put(&s, "profiles.key = \""); put(&s, po->profiles_key); put(&s, "\"\n");
            put(&s, "profiles.set = \""); put(&s, po->profiles_set); put(&s, "\"\n");
            put(&s, "profiles.state = \""); put(&s, po->profiles_state); put(&s, "\"\n");
        }
        for (i = 0; i < po->n_machine; i++) {
            put(&s, "machine.\""); put(&s, po->machine[i].state); put(&s, "\" = \""); put(&s, po->machine[i].mode); put(&s, "\"\n");
        }
        put(&s, "\n");
    }
    if (s.over) { buf[0] = '\0'; return -1; }
    return (int)s.len;
}
