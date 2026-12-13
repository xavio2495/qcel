#include "server.h"
#include "../../core/sched.h"
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <secpol/secpol.h>
#include <string.h>
#include <sys/slog2.h>
#include <time.h>

/* Accelerator modes: the knobs the server enforces, the contracts it holds, the profiles and subscriptions
   pushed by the controller. Everything here that mutates takes s->lock itself unless noted. */

uint64_t qcel_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* The structured admission log: one line per event, a stable grammar the case-file tool parses (see core/casefile.h).
   Free text goes last, quoted, printable ASCII only. */
void qcel_alog_text(const char *in, char *out, size_t cap)
{
    size_t i = 0;
    for (; *in && i + 1 < cap; in++) out[i++] = (*in >= 0x20 && *in < 0x7f && *in != '"') ? *in : '\'';
    out[i] = '\0';
}

void qcel_alog(struct qcel_server *s, const char *fmt, ...)
{
    char body[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof body, fmt, ap);
    va_end(ap);
    qcel_log(SLOG2_INFO, "admission seq=%u %s", ++s->alog_seq, body);
}

static void recompute_blocking(struct qcel_server *s)
{
    uint64_t b;
    if (qcel_blocking_term(s->cfg.max_job_cycles, s->dev.cost.job_overhead, s->cfg.queue_depth, &b) == QCEL_OK) s->blocking_cycles = b;
}

void qcel_modes_init(struct qcel_server *s)
{
    s->env.f_hz = s->mf.f_nominal_hz;
    s->env.ring_overhead_cycles = s->dev.cost.job_overhead;
    s->env.clk_div_max = 8;
    s->env.depth_max = s->dev.jobs.limit;      /* the manifest's queue depth is the ceiling */
    s->env.job_max = s->mf.max_job_cycles;     /* so is its max job size */
    s->cfg.clk_div = 1; s->cfg.queue_depth = s->dev.jobs.limit; s->cfg.max_job_cycles = s->mf.max_job_cycles; s->cfg.batch_window_ns = 0;
    s->generation = 1;
    s->next_contract_id = 0;
    qcel_cond_init_mono(&s->cfgdone);
    s->secpol = secpol_open(NULL, 0); /* NULL without a policy: client types are then all 0 */
    recompute_blocking(s);
    qcel_alog(s, "kind=start f_hz=%llu overhead=%u depth_max=%u job_max=%llu clk_max=%u", (unsigned long long)s->env.f_hz,
              (unsigned)s->env.ring_overhead_cycles, (unsigned)s->env.depth_max, (unsigned long long)s->env.job_max, (unsigned)s->env.clk_div_max);
}

/* ---- who is who ---- */

void qcel_ctx_identity(struct qcel_server *s, int slot, uint32_t type_id, uint32_t uid)
{
    struct qcel_ctxrec *c;
    const char *name = NULL;
    pthread_mutex_lock(&s->lock);
    c = &s->ctx[slot];
    c->type_id = type_id; c->uid = uid; c->ident_ok = 1;
    if (s->secpol && type_id) name = secpol_get_type_name(s->secpol, type_id);
    if (name) { strncpy(c->type_name, name, sizeof c->type_name - 1); c->type_name[sizeof c->type_name - 1] = '\0'; }
    c->controller = (s->mf.controller_type[0] && c->type_name[0] && !strcmp(c->type_name, s->mf.controller_type)) ||
                    (s->mf.has_controller_uid && type_id == 0 && uid == s->mf.controller_uid);
    pthread_mutex_unlock(&s->lock);
}

static const struct qcel_prof *profile_of(const struct qcel_server *s, int slot)
{
    unsigned i;
    const char *t = s->ctx[slot].type_name;
    if (!t[0]) return NULL;
    for (i = 0; i < QCEL_MAX_PROFILES; i++) if (s->profiles[i].used && !strcmp(s->profiles[i].type, t)) return &s->profiles[i];
    return NULL;
}

uint64_t qcel_eff_max_job(struct qcel_server *s, int slot)
{
    const struct qcel_prof *p = profile_of(s, slot);
    uint64_t v = s->cfg.max_job_cycles;
    if (p && (p->mask & QCEL_PROF_MAX_JOB) && p->max_job_cycles >= 1 && p->max_job_cycles < v) v = p->max_job_cycles;   /* a profile only tightens the mode's cap */
    return v;
}

uint64_t qcel_eff_batch_ns(struct qcel_server *s, int slot)
{
    const struct qcel_prof *p = profile_of(s, slot);
    uint64_t v = s->cfg.batch_window_ns;
    if (p && (p->mask & QCEL_PROF_BATCH) && p->batch_ns < v) v = p->batch_ns;                                            /* likewise the batch window */
    return v;
}

int qcel_profile_set_op(struct qcel_server *s, const qcel_profile_t *p)
{
    unsigned i, slot = QCEL_MAX_PROFILES;
    int rc = 0;
    if (memchr(p->type, 0, sizeof p->type) == NULL || p->type[0] == '\0' || (p->present_mask & ~15u)) return EINVAL;
    pthread_mutex_lock(&s->lock);
    if (((p->present_mask & QCEL_PROF_MAX_JOB) && p->max_job_cycles > s->cfg.max_job_cycles) ||
        ((p->present_mask & QCEL_PROF_BATCH) && p->batch_window_ns > s->cfg.batch_window_ns)) {
        /* admission counted on the mode's job size and batch window: a profile may only lower them */
        qcel_log(SLOG2_WARNING, "profile %.47s refused: it loosens the mode's limits (job %llu > %llu or batch %llu > %llu)", p->type,
                 (unsigned long long)p->max_job_cycles, (unsigned long long)s->cfg.max_job_cycles,
                 (unsigned long long)p->batch_window_ns, (unsigned long long)s->cfg.batch_window_ns);
        pthread_mutex_unlock(&s->lock);
        return EINVAL;
    }
    for (i = 0; i < QCEL_MAX_PROFILES; i++) {
        if (s->profiles[i].used && !strcmp(s->profiles[i].type, p->type)) { slot = i; break; }
        if (!s->profiles[i].used && slot == QCEL_MAX_PROFILES) slot = i;
    }
    if (slot == QCEL_MAX_PROFILES) rc = ENOSPC;
    else {
        struct qcel_prof *q = &s->profiles[slot];
        memset(q, 0, sizeof *q);
        q->used = 1; memcpy(q->type, p->type, sizeof q->type); q->mask = p->present_mask;
        q->max_job_cycles = p->max_job_cycles; q->batch_ns = p->batch_window_ns;
        memcpy(q->pool, p->dma_pool, sizeof q->pool); q->pool[sizeof q->pool - 1] = '\0';
        memcpy(q->variant, p->variant, sizeof q->variant); q->variant[sizeof q->variant - 1] = '\0';
        memcpy(q->mode, p->mode, sizeof q->mode); q->mode[sizeof q->mode - 1] = '\0';
        qcel_alog(s, "kind=profile_set type=%.47s mode=%.31s mask=%u", q->type, q->mode[0] ? q->mode : "-", (unsigned)q->mask);
    }
    pthread_mutex_unlock(&s->lock);
    return rc;
}

void qcel_profile_clear_op(struct qcel_server *s)
{
    pthread_mutex_lock(&s->lock);
    memset(s->profiles, 0, sizeof s->profiles);
    pthread_mutex_unlock(&s->lock);
}

/* ---- the configuration ---- */

void qcel_cfg_fill_locked(struct qcel_server *s, qcel_config_t *out)
{
    memset(out, 0, sizeof *out);
    out->hdr.abi_major = QCEL_ABI_MAJOR; out->hdr.abi_minor = QCEL_ABI_MINOR; out->hdr.size = sizeof *out;
    out->cfg = s->cfg;
    out->blocking_cycles = s->blocking_cycles;
    out->blocking_model_ns = qcel_cfg_blocking_ns(&s->env, &s->cfg);
    out->generation = s->generation;
    out->pending = (uint32_t)s->has_pending;
}

void qcel_cfg_fill(struct qcel_server *s, qcel_config_t *out)
{
    pthread_mutex_lock(&s->lock);
    qcel_cfg_fill_locked(s, out);
    pthread_mutex_unlock(&s->lock);
}

static int cfg_in_range(const struct qcel_server *s, const qcel_cfg *c)
{
    return c->clk_div >= 1 && c->clk_div <= s->env.clk_div_max && c->queue_depth >= 1 && c->queue_depth <= s->env.depth_max &&
           c->max_job_cycles >= 1 && c->max_job_cycles <= s->env.job_max && c->batch_window_ns <= 10000000000ull;
}

static unsigned gather(const struct qcel_server *s, qcel_contract_def *out);
void qcel_at_risk_locked(struct qcel_server *s, const char *text);

int qcel_cfg_request(struct qcel_server *s, const qcel_cfg *want, qcel_config_t *now)
{
    struct timespec ts;
    int rc = 0;
    pthread_mutex_lock(&s->lock);
    if (!cfg_in_range(s, want)) { rc = EINVAL; goto out; }
    if (s->has_pending) { rc = EBUSY; goto out; }
    if (!memcmp(want, &s->cfg, sizeof *want)) goto out; /* nothing to change */
    {   /* a forced change (thermal, power) cannot be refused, but one that breaks a contract is never silent: it is logged and
           raised as at-risk, and a contract registered while it waits is checked against it (qcel_contract_op) */
        qcel_contract_def arr[QCEL_MAX_CONTRACTS];
        qcel_admit_why w;
        unsigned n = gather(s, arr);
        if (qcel_admit_check(&s->env, arr, n, want, &w) != QCEL_OK) {
            char t[100], m[160];
            qcel_alog_text(w.text, t, sizeof t);
            snprintf(m, sizeof m, "configuration applied without admission: %.80s", t);
            qcel_at_risk_locked(s, m);
        }
    }
    s->pending_cfg = *want; s->has_pending = 1; s->cfg_rc = 0;
    pthread_cond_signal(&s->kick);
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += 10; /* liveness bound only: a configuration applies when the device is between jobs */
    while (s->has_pending) {
        if (pthread_cond_timedwait(&s->cfgdone, &s->lock, &ts) != 0) { s->has_pending = 0; rc = EBUSY; break; }
    }
    if (!rc) rc = s->cfg_rc;
out:
    qcel_cfg_fill_locked(s, now);
    pthread_mutex_unlock(&s->lock);
    return rc;
}

void qcel_cfg_apply_pending(struct qcel_server *s)
{
    unsigned i;
    int rc = 0;
    if (s->pending_cfg.clk_div != s->cfg.clk_div) {
        rc = s->dev.ops->set_knob(&s->dev, QCEL_KNOB_CLK_DIV, s->pending_cfg.clk_div);
        if (rc) { qcel_log(SLOG2_ERROR, "mode: the device refused clock divider %u (%d)", s->pending_cfg.clk_div, rc); s->cfg_rc = EIO; goto done; }
    }
    s->cfg = s->pending_cfg;
    s->dev.jobs.limit = s->cfg.queue_depth;
    recompute_blocking(s);
    s->generation++;
    /* jobs accepted under a larger cap that exceed the new one cannot run: they are dropped, with a status */
    for (i = 0; i < QCEL_MAX_JOBS; i++)
        if (s->jobs[i].state == J_QUEUED && s->jobs[i].est > qcel_eff_max_job(s, s->jobs[i].ctx_slot)) qcel_shed_job(s, &s->jobs[i]);
    qcel_log(SLOG2_INFO, "mode: configuration %u in force: clk_div %u, queue depth %u, max job %llu cycles, batch window %llu ns, blocking term %llu cycles",
             s->generation, s->cfg.clk_div, s->cfg.queue_depth, (unsigned long long)s->cfg.max_job_cycles,
             (unsigned long long)s->cfg.batch_window_ns, (unsigned long long)s->blocking_cycles);
    qcel_alog(s, "kind=config gen=%u clk=%u depth=%u max=%llu batch_ns=%llu blocking_cycles=%llu", s->generation, s->cfg.clk_div, s->cfg.queue_depth,
              (unsigned long long)s->cfg.max_job_cycles, (unsigned long long)s->cfg.batch_window_ns, (unsigned long long)s->blocking_cycles);
    qcel_deliver_kind(s, QCEL_SUB_CONFIG);
done:
    s->has_pending = 0;
    pthread_cond_broadcast(&s->cfgdone);
}

/* ---- contracts and admission ---- */

static unsigned gather(const struct qcel_server *s, qcel_contract_def *out)
{
    unsigned i, n = 0;
    for (i = 0; i < QCEL_MAX_CONTRACTS; i++) if (s->contracts[i].used) out[n++] = s->contracts[i].c;
    return n;
}

static void copy_why(char *dst, size_t cap, const qcel_admit_why *w)
{
    size_t n = strnlen(w->text, cap - 1);
    memcpy(dst, w->text, n);
    dst[n] = '\0';
}

int qcel_admit_cfg(struct qcel_server *s, const qcel_cfg *cand, qcel_admit_t *out)
{
    qcel_contract_def arr[QCEL_MAX_CONTRACTS];
    qcel_admit_why w;
    unsigned n;
    int rc;
    pthread_mutex_lock(&s->lock);
    n = gather(s, arr);
    rc = qcel_admit_check(&s->env, arr, n, cand, &w);
    {   char t[160];
        qcel_alog_text(rc == QCEL_OK ? "" : w.text, t, sizeof t);
        qcel_alog(s, "kind=admit result=%s clk=%u depth=%u max=%llu batch_ns=%llu contract=%.23s why=\"%s\"", rc == QCEL_OK ? "accepted" : "refused",
                  cand->clk_div, cand->queue_depth, (unsigned long long)cand->max_job_cycles, (unsigned long long)cand->batch_window_ns,
                  (rc != QCEL_OK && w.contract >= 0 && w.contract < (int)n) ? arr[w.contract].name : "-", t);
    }
    pthread_mutex_unlock(&s->lock);
    out->result = rc == QCEL_OK ? 0 : EBUSY;
    out->contract = w.contract;
    out->why[0] = '\0';
    if (rc != QCEL_OK) copy_why(out->why, sizeof out->why, &w);
    return rc == QCEL_E_INVAL ? EINVAL : 0;
}

/* The name goes into the admission log that qcel-casefile parses: one word of safe characters, and numbers that fit a log line. */
static int contract_ok(const qcel_contract_t *c)
{
    size_t i, n = strnlen(c->name, sizeof c->name);
    if (n == 0 || n >= sizeof c->name) return 0;
    for (i = 0; i < n; i++) {
        char ch = c->name[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '-')) return 0;
    }
    return c->period_ns <= 3600ull * 1000000000ull && c->wcet_cycles <= 1000000000000ull;   /* an hour; 10^12 cycles */
}

int qcel_contract_op(struct qcel_server *s, int slot, int prio, qcel_contract_t *c)
{
    unsigned i, mine = 0, free_i = QCEL_MAX_CONTRACTS;
    int rc = 0;
    pthread_mutex_lock(&s->lock);
    if (c->flags & ~1u) { rc = EINVAL; goto out; }
    if (c->flags & 1u) { /* drop */
        rc = ENOENT;
        for (i = 0; i < QCEL_MAX_CONTRACTS; i++)
            if (s->contracts[i].used && s->contracts[i].id == c->contract_id && s->contracts[i].ctx_slot == slot) {
                qcel_alog(s, "kind=contract_drop name=%.23s", s->contracts[i].c.name);
                s->contracts[i].used = 0; rc = 0; break;
            }
        c->result = 0;
        goto out;
    }
    if (c->period_ns == 0 || c->deadline_ns == 0 || c->deadline_ns > c->period_ns || c->wcet_cycles == 0 || !contract_ok(c)) { rc = EINVAL; goto out; }
    for (i = 0; i < QCEL_MAX_CONTRACTS; i++) {
        if (!s->contracts[i].used) { if (free_i == QCEL_MAX_CONTRACTS) free_i = i; }
        else if (s->contracts[i].ctx_slot == slot) mine++;
    }
    if (free_i == QCEL_MAX_CONTRACTS || mine >= 4) { rc = ENOSPC; goto out; }
    {
        qcel_contract_def arr[QCEL_MAX_CONTRACTS];
        qcel_admit_why w;
        unsigned n = gather(s, arr);
        qcel_contract_def *nc = &arr[n];
        memset(nc, 0, sizeof *nc);
        memcpy(nc->name, c->name, sizeof nc->name);
        nc->prio = (uint32_t)(prio < 0 ? 0 : prio);
        nc->period_ns = c->period_ns; nc->deadline_ns = c->deadline_ns; nc->wcet_cycles = c->wcet_cycles;
        /* the new contract must hold under the configuration in force and, while a change waits to apply, under that one too */
        if (qcel_admit_check(&s->env, arr, n + 1, &s->cfg, &w) != QCEL_OK ||
            (s->has_pending && qcel_admit_check(&s->env, arr, n + 1, &s->pending_cfg, &w) != QCEL_OK)) {
            char t[160];
            c->result = EBUSY; c->contract_id = 0;
            copy_why(c->why, sizeof c->why, &w);
            qcel_alog_text(w.text, t, sizeof t);
            qcel_alog(s, "kind=contract result=refused name=%.23s prio=%u period_us=%llu deadline_us=%llu wcet=%llu why=\"%s\"", nc->name, (unsigned)nc->prio,
                      (unsigned long long)(nc->period_ns / 1000), (unsigned long long)(nc->deadline_ns / 1000), (unsigned long long)nc->wcet_cycles, t);
            goto out;
        }
        s->contracts[free_i].used = 1; s->contracts[free_i].ctx_slot = slot;
        s->contracts[free_i].id = ++s->next_contract_id; s->contracts[free_i].c = *nc;
        c->result = 0; c->contract_id = s->contracts[free_i].id; c->why[0] = '\0';
        qcel_alog(s, "kind=contract result=accepted name=%.23s prio=%u period_us=%llu deadline_us=%llu wcet=%llu", nc->name, (unsigned)nc->prio,
                  (unsigned long long)(nc->period_ns / 1000), (unsigned long long)(nc->deadline_ns / 1000), (unsigned long long)nc->wcet_cycles);
    }
out:
    pthread_mutex_unlock(&s->lock);
    return rc;
}

void qcel_contracts_drop_ctx(struct qcel_server *s, int slot)
{
    unsigned i;
    for (i = 0; i < QCEL_MAX_CONTRACTS; i++)
        if (s->contracts[i].used && s->contracts[i].ctx_slot == slot) {
            qcel_alog(s, "kind=contract_drop name=%.23s", s->contracts[i].c.name);
            s->contracts[i].used = 0;
        }
}

/* ---- subscriptions, at-risk, thermal ---- */

void qcel_deliver_kind(struct qcel_server *s, uint32_t kind)
{
    unsigned i;
    for (i = 0; i < QCEL_MAX_SUBS; i++)
        if (s->subs[i].used && s->subs[i].kind == kind) (void)MsgDeliverEvent(s->subs[i].rcvid, &s->subs[i].ev);
}

int qcel_subscribe_op(struct qcel_server *s, int slot, rcvid_t rcvid, uint32_t kind, const void *ev64)
{
    struct sigevent ev;
    unsigned i, at = QCEL_MAX_SUBS;
    int rc = 0;
    if (kind < QCEL_SUB_THERMAL || kind > QCEL_SUB_CONFIG || sizeof ev > 64) return EINVAL;
    memcpy(&ev, ev64, sizeof ev);
    if ((ev.sigev_notify & SIGEV_TYPE_MASK) != SIGEV_PULSE) return EINVAL;
    pthread_mutex_lock(&s->lock);
    for (i = 0; i < QCEL_MAX_SUBS; i++) {
        if (s->subs[i].used && s->subs[i].ctx_slot == slot && s->subs[i].kind == kind) { at = i; break; }
        if (!s->subs[i].used && at == QCEL_MAX_SUBS) at = i;
    }
    if (at != QCEL_MAX_SUBS && !s->subs[at].used && !s->ctx[slot].controller) {   /* a new subscription by anyone but the controller */
        unsigned used = 0;
        for (i = 0; i < QCEL_MAX_SUBS; i++) used += s->subs[i].used;
        if (used + QCEL_SUBS_RESERVED >= QCEL_MAX_SUBS) at = QCEL_MAX_SUBS;   /* the last slot is kept for the controller */
    }
    if (at == QCEL_MAX_SUBS) rc = ENOSPC;
    else { s->subs[at].used = 1; s->subs[at].ctx_slot = slot; s->subs[at].kind = kind; s->subs[at].ev = ev; s->subs[at].rcvid = rcvid; }
    pthread_mutex_unlock(&s->lock);
    return rc;
}

void qcel_subs_drop_ctx(struct qcel_server *s, int slot)
{
    unsigned i;
    for (i = 0; i < QCEL_MAX_SUBS; i++) if (s->subs[i].used && s->subs[i].ctx_slot == slot) s->subs[i].used = 0;
}

/* Lock held. */
void qcel_at_risk_locked(struct qcel_server *s, const char *text)
{
    qcel_log(SLOG2_WARNING, "deadline at risk: %.95s", text);
    {   char t[100];
        qcel_alog_text(text, t, sizeof t);
        qcel_alog(s, "kind=at_risk text=\"%s\"", t);
    }
    qcel_deliver_kind(s, QCEL_SUB_AT_RISK);
}

int qcel_at_risk_raise(struct qcel_server *s, const char *text)
{
    pthread_mutex_lock(&s->lock);
    qcel_at_risk_locked(s, text);
    pthread_mutex_unlock(&s->lock);
    return 0;
}

/* Lock held. One pulse per hot/cool edge of the device's own hysteresis. */
void qcel_thermal_event(struct qcel_server *s)
{
    unsigned hot = 0, t = 0;
    if (!s->dev.ops->read_thermal || s->dev.ops->read_thermal(&s->dev, &hot, &t) != 0) return;
    s->thermal_temp_mc = t;
    if (!s->thermal_seen || hot != s->thermal_hot) {
        s->thermal_seen = 1; s->thermal_hot = hot; s->thermal_gen++;
        qcel_log(SLOG2_INFO, "thermal: device is %s", hot ? "hot" : "cool");
        qcel_alog(s, "kind=thermal state=%s", hot ? "hot" : "cool");
        qcel_deliver_kind(s, QCEL_SUB_THERMAL);
    }
}

void qcel_thermal_fill(struct qcel_server *s, qcel_thermal_t *out)
{
    unsigned hot = 0, t = 0;
    pthread_mutex_lock(&s->lock);
    memset(out, 0, sizeof *out);
    out->hdr.abi_major = QCEL_ABI_MAJOR; out->hdr.abi_minor = QCEL_ABI_MINOR; out->hdr.size = sizeof *out;
    if (s->dev.ops->read_thermal && s->dev.ops->read_thermal(&s->dev, &hot, &t) == 0) {
        out->available = 1; out->hot = hot; out->temp_mc = t;
    }
    out->generation = s->thermal_gen;
    pthread_mutex_unlock(&s->lock);
}
