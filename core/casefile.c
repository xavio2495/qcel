#include "casefile.h"
#include "validator.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- parsing the log ---- */

struct cur { const char *p, *end; };

static int is_tok(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-'; }

/* key=<token> into dst, then a space or the end of the line */
static int get_tok(struct cur *c, const char *key, char *dst, size_t cap)
{
    size_t kl = strlen(key), n = 0;
    if ((size_t)(c->end - c->p) < kl + 1 || strncmp(c->p, key, kl) || c->p[kl] != '=') return -1;
    c->p += kl + 1;
    while (c->p + n < c->end && is_tok(c->p[n])) n++;
    if (n == 0 || n >= cap) return -1;
    memcpy(dst, c->p, n); dst[n] = '\0';
    c->p += n;
    if (c->p < c->end) { if (*c->p != ' ') return -1; c->p++; }
    return 0;
}

static int get_num(struct cur *c, const char *key, uint64_t *out)
{
    char t[32];
    uint64_t v = 0;
    size_t i;
    if (get_tok(c, key, t, sizeof t)) return -1;
    if (t[0] == '0' && t[1]) return -1;
    for (i = 0; t[i]; i++) {
        if (t[i] < '0' || t[i] > '9') return -1;
        if (v > (UINT64_MAX - (uint64_t)(t[i] - '0')) / 10) return -1;
        v = v * 10 + (uint64_t)(t[i] - '0');
    }
    *out = v;
    return 0;
}

/* key="text", last on the line */
static int get_quoted(struct cur *c, const char *key, char *dst, size_t cap)
{
    size_t kl = strlen(key), n = 0;
    if ((size_t)(c->end - c->p) < kl + 3 || strncmp(c->p, key, kl) || c->p[kl] != '=' || c->p[kl + 1] != '"') return -1;
    c->p += kl + 2;
    while (c->p + n < c->end && c->p[n] != '"') {
        if (c->p[n] < 0x20 || c->p[n] > 0x7e || n + 1 >= cap) return -1;
        dst[n] = c->p[n]; n++;
    }
    if (c->p + n >= c->end) return -1;
    dst[n] = '\0';
    c->p += n + 1;
    return c->p == c->end ? 0 : -1;
}

static int parse_event(struct cur *c, qcel_cf_event *e)
{
    char kind[24], res[16];
    uint64_t v;
    memset(e, 0, sizeof *e);
    if (get_num(c, "seq", &v) || v == 0 || v > UINT32_MAX) return QCEL_CF_E_SYNTAX;
    e->seq = (uint32_t)v;
    if (get_tok(c, "kind", kind, sizeof kind)) return QCEL_CF_E_SYNTAX;
    if (!strcmp(kind, "start")) {
        e->kind = QCEL_CF_START;
        if (get_num(c, "f_hz", &e->f_hz) || get_num(c, "overhead", &e->overhead) || get_num(c, "depth_max", &e->depth_max) ||
            get_num(c, "job_max", &e->job_max) || get_num(c, "clk_max", &e->clk_max) || c->p != c->end) return QCEL_CF_E_SYNTAX;
    } else if (!strcmp(kind, "contract")) {
        e->kind = QCEL_CF_CONTRACT;
        if (get_tok(c, "result", res, sizeof res) || (strcmp(res, "accepted") && strcmp(res, "refused"))) return QCEL_CF_E_SYNTAX;
        e->accepted = res[0] == 'a';
        if (get_tok(c, "name", e->name, sizeof e->name) || get_num(c, "prio", &v) || v > 255) return QCEL_CF_E_SYNTAX;
        e->prio = (uint32_t)v;
        if (get_num(c, "period_us", &e->period_us) || get_num(c, "deadline_us", &e->deadline_us) || get_num(c, "wcet", &e->wcet)) return QCEL_CF_E_SYNTAX;
        if (e->accepted ? c->p != c->end : get_quoted(c, "why", e->text, sizeof e->text)) return QCEL_CF_E_SYNTAX;
    } else if (!strcmp(kind, "contract_drop")) {
        e->kind = QCEL_CF_CONTRACT_DROP;
        if (get_tok(c, "name", e->name, sizeof e->name) || c->p != c->end) return QCEL_CF_E_SYNTAX;
    } else if (!strcmp(kind, "admit")) {
        e->kind = QCEL_CF_ADMIT;
        if (get_tok(c, "result", res, sizeof res) || (strcmp(res, "accepted") && strcmp(res, "refused"))) return QCEL_CF_E_SYNTAX;
        e->accepted = res[0] == 'a';
        if (get_num(c, "clk", &e->clk) || get_num(c, "depth", &e->depth) || get_num(c, "max", &e->max) || get_num(c, "batch_ns", &e->batch_ns) ||
            get_tok(c, "contract", e->name, sizeof e->name) || get_quoted(c, "why", e->text, sizeof e->text)) return QCEL_CF_E_SYNTAX;
    } else if (!strcmp(kind, "config")) {
        e->kind = QCEL_CF_CONFIG;
        if (get_num(c, "gen", &v) || v > UINT32_MAX) return QCEL_CF_E_SYNTAX;
        e->gen = (uint32_t)v;
        if (get_num(c, "clk", &e->clk) || get_num(c, "depth", &e->depth) || get_num(c, "max", &e->max) || get_num(c, "batch_ns", &e->batch_ns) ||
            get_num(c, "blocking_cycles", &e->blocking) || c->p != c->end) return QCEL_CF_E_SYNTAX;
    } else if (!strcmp(kind, "shed")) {
        e->kind = QCEL_CF_SHED;
        if (get_num(c, "count", &e->count) || c->p != c->end) return QCEL_CF_E_SYNTAX;
    } else if (!strcmp(kind, "at_risk")) {
        e->kind = QCEL_CF_AT_RISK;
        if (get_quoted(c, "text", e->text, sizeof e->text)) return QCEL_CF_E_SYNTAX;
    } else if (!strcmp(kind, "thermal")) {
        e->kind = QCEL_CF_THERMAL;
        if (get_tok(c, "state", e->state, sizeof e->state) || (strcmp(e->state, "hot") && strcmp(e->state, "cool")) || c->p != c->end) return QCEL_CF_E_SYNTAX;
    } else if (!strcmp(kind, "profile_set")) {
        e->kind = QCEL_CF_PROFILE_SET;
        if (get_tok(c, "type", e->type, sizeof e->type) || get_tok(c, "mode", e->mode, sizeof e->mode) || get_num(c, "mask", &v) || v > 15 || c->p != c->end) return QCEL_CF_E_SYNTAX;
        e->mask = (uint32_t)v;
    } else {
        return QCEL_CF_E_KIND;
    }
    return QCEL_CF_OK;
}

int qcel_cf_parse_log(const char *buf, size_t len, qcel_cf_log *out, unsigned *err_line)
{
    static const char marker[] = "admission seq=";
    const char *p = buf, *end = buf + len;
    unsigned line = 0;
    uint32_t last = 0;
    int have_start = 0;

    if (err_line) *err_line = 0;
    if (!out || (!buf && len)) return QCEL_CF_E_ARG;
    memset(out, 0, sizeof *out);
    if (len > QCEL_CF_MAX_LOG) return QCEL_CF_E_TOOBIG;
    while (p < end) {
        const char *nl = p, *m;
        size_t ll, i;
        line++;
        while (nl < end && *nl != '\n') nl++;
        ll = (size_t)(nl - p);
        for (i = 0; i < ll; i++) if (p[i] == '\0') { if (err_line) *err_line = line; memset(out, 0, sizeof *out); return QCEL_CF_E_NUL; }
        m = NULL;
        if (ll >= sizeof marker - 1)
            for (i = 0; i + sizeof marker - 1 <= ll; i++)
                if (!memcmp(p + i, marker, sizeof marker - 1)) { m = p + i; break; }
        if (m) {
            struct cur c;
            qcel_cf_event e;
            int rc;
            size_t tail = (size_t)(nl - m);
            if (ll > QCEL_CF_MAX_LINE) rc = QCEL_CF_E_SYNTAX;
            else {
                c.p = m + 10; /* after "admission " */
                c.end = nl;
                while (c.end > c.p && (c.end[-1] == '\r' || c.end[-1] == ' ')) c.end--; /* a trailing CR or space from a console */
                rc = parse_event(&c, &e);
                if (rc == QCEL_CF_OK && e.kind != QCEL_CF_START && e.seq <= last) rc = QCEL_CF_E_ORDER;
            }
            (void)tail;
            if (rc) { if (err_line) *err_line = line; memset(out, 0, sizeof *out); return rc; }
            if (out->n >= QCEL_CF_MAX_EVENTS) { if (err_line) *err_line = line; memset(out, 0, sizeof *out); return QCEL_CF_E_TOOBIG; }
            if (e.kind == QCEL_CF_START) { /* a new server run: its numbering starts again and the earlier run is superseded */
                if (e.seq != 1) { if (err_line) *err_line = line; memset(out, 0, sizeof *out); return QCEL_CF_E_ORDER; }
                have_start = 1; out->n = 0; out->sessions++;
            }
            last = e.seq;
            out->ev[out->n++] = e;
        }
        p = nl < end ? nl + 1 : end;
    }
    if (!have_start) { memset(out, 0, sizeof *out); return QCEL_CF_E_MISSING; }
    return QCEL_CF_OK;
}

/* ---- rendering ---- */

struct out { char *p; size_t cap, n; int bad; };

static void put(struct out *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void put(struct out *o, const char *fmt, ...)
{
    va_list ap;
    int k;
    if (o->bad) return;
    va_start(ap, fmt);
    k = vsnprintf(o->p + o->n, o->cap - o->n, fmt, ap);
    va_end(ap);
    if (k < 0 || (size_t)k >= o->cap - o->n) { o->bad = 1; return; }
    o->n += (size_t)k;
}

struct cdef { qcel_contract_def c; int live; };

static int cmp_cdef(const void *a, const void *b) { return strcmp(((const qcel_contract_def *)a)->name, ((const qcel_contract_def *)b)->name); }

int qcel_cf_render(const qcel_cf_in *in, char *out, size_t cap)
{
    static qcel_contract_def live[QCEL_MAX_CONTRACTS];
    unsigned nlive = 0, i, j, k;
    const qcel_cf_event *start = NULL;
    qcel_env env;
    struct out o = { out, cap > QCEL_CF_MAX_OUT ? QCEL_CF_MAX_OUT : cap, 0, 0 };
    unsigned c_acc = 0, c_ref = 0, a_acc = 0, a_ref = 0, cfg_n = 0, risk_n = 0, therm_n = 0, prof_n = 0;
    uint64_t shed = 0;
    unsigned order[QCEL_MD_MAX_MODES];

    if (!in || !in->modes || !in->log || !out || cap == 0) return QCEL_CF_E_ARG;
    for (i = 0; i < in->log->n; i++) if (in->log->ev[i].kind == QCEL_CF_START) { start = &in->log->ev[i]; break; }
    if (!start) return QCEL_CF_E_MISSING;
    memset(&env, 0, sizeof env);
    env.f_hz = start->f_hz; env.ring_overhead_cycles = (uint32_t)start->overhead; env.clk_div_max = (uint32_t)start->clk_max;
    env.depth_max = (uint32_t)start->depth_max; env.job_max = start->job_max;

    /* the contracts in force at the end of the log: accepted, minus dropped, by name */
    memset(live, 0, sizeof live);
    for (i = 0; i < in->log->n; i++) {
        const qcel_cf_event *e = &in->log->ev[i];
        if (e->kind == QCEL_CF_CONTRACT && e->accepted) {
            for (j = 0; j < nlive; j++) if (!strcmp(live[j].name, e->name)) break;
            if (j == nlive) { if (nlive >= QCEL_MAX_CONTRACTS) return QCEL_CF_E_TOOBIG; nlive++; }
            memset(&live[j], 0, sizeof live[j]);
            memcpy(live[j].name, e->name, sizeof live[j].name);
            live[j].prio = e->prio; live[j].period_ns = e->period_us * 1000; live[j].deadline_ns = e->deadline_us * 1000; live[j].wcet_cycles = e->wcet;
        } else if (e->kind == QCEL_CF_CONTRACT_DROP) {
            for (j = 0; j < nlive; j++) if (!strcmp(live[j].name, e->name)) { live[j] = live[--nlive]; break; }
        }
    }
    qsort(live, nlive, sizeof live[0], cmp_cdef);

    put(&o, "qcel safety case: degraded modes\nformat: 1\n");
    put(&o, "signed profile set version: %llu (signature verified before this document was produced)\n", (unsigned long long)in->profile_version);
    put(&o, "== environment ==\nnominal clock hz: %llu\nring overhead cycles: %llu\nqueue depth ceiling: %llu\nmax job ceiling cycles: %llu\nclock divider ceiling: %llu\n",
        (unsigned long long)start->f_hz, (unsigned long long)start->overhead, (unsigned long long)start->depth_max,
        (unsigned long long)start->job_max, (unsigned long long)start->clk_max);
    put(&o, "server sessions in the log: %u (the last is exported)\n", in->log->sessions);
    put(&o, "== contracts ==\n");
    for (i = 0; i < nlive; i++)
        put(&o, "contract %s priority %u period_us %llu deadline_us %llu wcet_cycles %llu\n", live[i].name, live[i].prio,
            (unsigned long long)(live[i].period_ns / 1000), (unsigned long long)(live[i].deadline_ns / 1000), (unsigned long long)live[i].wcet_cycles);
    put(&o, "contracts in force: %u\n", nlive);

    put(&o, "== modes ==\n");
    for (i = 0; i < in->modes->n_modes && i < QCEL_MD_MAX_MODES; i++) order[i] = i;
    for (i = 1; i < in->modes->n_modes; i++) { /* by name */
        unsigned t = order[i];
        for (j = i; j > 0 && strcmp(in->modes->mode[order[j - 1]].name, in->modes->mode[t].name) > 0; j--) order[j] = order[j - 1];
        order[j] = t;
    }
    for (k = 0; k < in->modes->n_modes; k++) {
        const qcel_mode *m = &in->modes->mode[order[k]];
        qcel_cfg cfg;
        qcel_admit_why w;
        int rc;
        cfg.clk_div = m->clk_div; cfg.queue_depth = m->queue_depth; cfg.max_job_cycles = m->max_job_cycles; cfg.batch_window_ns = m->batch_window;
        rc = qcel_admit_check(&env, live, nlive, &cfg, &w);
        put(&o, "mode %s%s: clk_div %u queue_depth %u max_job_cycles %llu batch_window_ns %llu\n", m->name, m->builtin ? " (built in)" : "",
            (unsigned)m->clk_div, (unsigned)m->queue_depth, (unsigned long long)m->max_job_cycles, (unsigned long long)m->batch_window);
        if (rc == QCEL_OK) put(&o, "  admission: accepted\n");
        else if (rc == QCEL_E_UNSCHED) put(&o, "  admission: refused (%s): %s\n", w.contract >= 0 ? live[w.contract].name : "-", w.text);
        else put(&o, "  admission: refused (-): %s\n", w.text[0] ? w.text : "configuration outside the driver's ceilings");
    }
    put(&o, "== client profiles (signed) ==\n");
    {
        unsigned idx[QCEL_MD_MAX_PROFILES];
        unsigned np = in->n_profiles > QCEL_MD_MAX_PROFILES ? QCEL_MD_MAX_PROFILES : in->n_profiles;
        for (i = 0; i < np; i++) idx[i] = i;
        for (i = 1; i < np; i++) {
            unsigned t = idx[i];
            for (j = i; j > 0; j--) {
                const qcel_md_profile *a = &in->profiles[idx[j - 1]], *b = &in->profiles[t];
                int c = strcmp(a->type, b->type);
                if (c == 0) c = strcmp(a->mode, b->mode);
                if (c <= 0) break;
                idx[j] = idx[j - 1];
            }
            idx[j] = t;
        }
        for (i = 0; i < np; i++) {
            const qcel_md_profile *p = &in->profiles[idx[i]];
            put(&o, "profile type %s mode %s: max_job_cycles %llu batch_window_ns %llu\n", p->type, p->mode,
                p->has_max_job_cycles ? (unsigned long long)p->max_job_cycles : 0ull, p->has_batch_window ? (unsigned long long)p->batch_window : 0ull);
        }
        put(&o, "profiles in the signed set: %u\n", np);
    }
    put(&o, "== forced switches ==\nprecedence: thermal > power source > machine state > operator\n");
    put(&o, "thermal mode: %s\n", in->modes->has_policy && in->modes->policy.has_thermal && in->modes->policy.thermal_mode[0] ? in->modes->policy.thermal_mode : "none");
    put(&o, "battery mode: %s\n", in->modes->has_policy && in->modes->policy.battery_mode[0] ? in->modes->policy.battery_mode : "none");
    put(&o, "rule: a forced mode that fails a contract first sheds best-effort jobs, then lower job classes, then raises DEADLINE_AT_RISK to contract holders and the supervisor; a contract is never run silently degraded\n");

    put(&o, "== admission log ==\n");
    for (i = 0; i < in->log->n; i++) {
        const qcel_cf_event *e = &in->log->ev[i];
        switch (e->kind) {
        case QCEL_CF_CONTRACT:
            if (e->accepted) { put(&o, "seq %u contract accepted %s\n", e->seq, e->name); c_acc++; }
            else { put(&o, "seq %u contract refused %s: %s\n", e->seq, e->name, e->text); c_ref++; }
            break;
        case QCEL_CF_CONTRACT_DROP: put(&o, "seq %u contract dropped %s\n", e->seq, e->name); break;
        case QCEL_CF_ADMIT:
            put(&o, "seq %u admit %s clk_div %llu queue_depth %llu max_job_cycles %llu batch_window_ns %llu contract %s%s%s\n", e->seq, e->accepted ? "accepted" : "refused",
                (unsigned long long)e->clk, (unsigned long long)e->depth, (unsigned long long)e->max, (unsigned long long)e->batch_ns, e->name, e->accepted ? "" : ": ", e->accepted ? "" : e->text);
            if (e->accepted) a_acc++; else a_ref++;
            break;
        case QCEL_CF_CONFIG:
            put(&o, "seq %u configuration %u in force: clk_div %llu queue_depth %llu max_job_cycles %llu batch_window_ns %llu blocking_cycles %llu\n", e->seq, e->gen,
                (unsigned long long)e->clk, (unsigned long long)e->depth, (unsigned long long)e->max, (unsigned long long)e->batch_ns, (unsigned long long)e->blocking);
            cfg_n++;
            break;
        case QCEL_CF_SHED: put(&o, "seq %u shed %llu\n", e->seq, (unsigned long long)e->count); shed += e->count; break;
        case QCEL_CF_AT_RISK: put(&o, "seq %u at-risk: %s\n", e->seq, e->text); risk_n++; break;
        case QCEL_CF_THERMAL: put(&o, "seq %u thermal %s\n", e->seq, e->state); therm_n++; break;
        case QCEL_CF_PROFILE_SET: put(&o, "seq %u profile set type %s mode %s\n", e->seq, e->type, e->mode); prof_n++; break;
        default: break;
        }
    }
    put(&o, "== counts ==\ncontracts accepted: %u\ncontracts refused: %u\nadmit queries accepted: %u\nadmit queries refused: %u\nconfigurations applied: %u\njobs shed: %llu\nat-risk raised: %u\nthermal edges: %u\nprofiles pushed: %u\n",
        c_acc, c_ref, a_acc, a_ref, cfg_n, (unsigned long long)shed, risk_n, therm_n, prof_n);
    put(&o, "== end ==\n");
    if (o.bad) return QCEL_CF_E_RENDER;
    return (int)o.n;
}

/* ---- checking a rendered document ---- */

static int starts(const char *l, size_t n, const char *prefix) { size_t k = strlen(prefix); return n >= k && !memcmp(l, prefix, k); }

unsigned qcel_cf_check(const char *doc, size_t len)
{
    static const char *const sections[] = { "== environment ==", "== contracts ==", "== modes ==", "== client profiles (signed) ==", "== forced switches ==",
                                            "== admission log ==", "== counts ==", "== end ==" };
    const char *p = doc, *end = doc + len;
    unsigned line = 0, sec = 0, i;
    unsigned prev_seq = 0;

    if (!doc || len == 0 || len > QCEL_CF_MAX_OUT || doc[len - 1] != '\n') return 1;
    for (i = 0; i < len; i++) if ((unsigned char)doc[i] < 0x20 ? doc[i] != '\n' : (unsigned char)doc[i] > 0x7e) return 1;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t n = (size_t)(nl - p);
        line++;
        if (line == 1) { if (n != 32 || memcmp(p, "qcel safety case: degraded modes", 32)) return line; }
        else if (line == 2) { if (n != 9 || memcmp(p, "format: 1", 9)) return line; }
        else if (line == 3) { if (!starts(p, n, "signed profile set version: ")) return line; }
        else if (n >= 5 && starts(p, n, "== ")) {
            if (sec >= sizeof sections / sizeof sections[0] || n != strlen(sections[sec]) || memcmp(p, sections[sec], n)) return line;
            sec++;
        } else if (sec == 0) return line;
        else switch (sec) {
        case 1: if (!starts(p, n, "nominal clock hz: ") && !starts(p, n, "ring overhead cycles: ") && !starts(p, n, "queue depth ceiling: ") &&
                    !starts(p, n, "max job ceiling cycles: ") && !starts(p, n, "clock divider ceiling: ") && !starts(p, n, "server sessions in the log: ")) return line;
            break;
        case 2: if (!starts(p, n, "contract ") && !starts(p, n, "contracts in force: ")) return line;
            break;
        case 3: if (!starts(p, n, "mode ") && !starts(p, n, "  admission: accepted") && !starts(p, n, "  admission: refused (")) return line;
            break;
        case 4: if (!starts(p, n, "profile type ") && !starts(p, n, "profiles in the signed set: ")) return line;
            break;
        case 5: if (!starts(p, n, "precedence: ") && !starts(p, n, "thermal mode: ") && !starts(p, n, "battery mode: ") && !starts(p, n, "rule: ")) return line;
            break;
        case 6: {
            unsigned v = 0, k = 4;
            if (!starts(p, n, "seq ") || n <= 4) return line;
            while (k < n && p[k] >= '0' && p[k] <= '9') v = v * 10 + (unsigned)(p[k++] - '0');
            if (k == 4 || v == 0 || v <= prev_seq || k >= n || p[k] != ' ') return line; /* sequence numbers strictly increase */
            prev_seq = v;
            break;
        }
        case 7: if (!starts(p, n, "contracts accepted: ") && !starts(p, n, "contracts refused: ") && !starts(p, n, "admit queries accepted: ") &&
                    !starts(p, n, "admit queries refused: ") && !starts(p, n, "configurations applied: ") && !starts(p, n, "jobs shed: ") &&
                    !starts(p, n, "at-risk raised: ") && !starts(p, n, "thermal edges: ") && !starts(p, n, "profiles pushed: ")) return line;
            break;
        default: return line; /* anything after the end marker */
        }
        p = nl + 1;
    }
    return sec == sizeof sections / sizeof sections[0] ? 0 : line + 1;
}
