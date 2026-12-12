#include "pairing.h"
#include <string.h>

void qcel_pair_init(qcel_pairing *p)
{
    memset(p, 0, sizeof *p);
}

typedef struct { qcel_pair_verdict *out; unsigned n, max; } sink;

static void emit(sink *s, int kind, uint64_t ctx, uint64_t job, uint64_t addr, unsigned flags)
{
    if (s->n < s->max) {
        s->out[s->n].kind = kind;
        s->out[s->n].ctx_id = ctx;
        s->out[s->n].job_id = job;
        s->out[s->n].addr = addr;
        s->out[s->n].flags = flags;
        s->n++;
    }
}

static uint64_t dist(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

static int oldest_fault(const qcel_pairing *p)
{
    int best = -1;
    unsigned i;
    for (i = 0; i < QCEL_PAIR_FLT; i++)
        if (p->flt[i].used && (best < 0 || p->flt[i].clock < p->flt[best].clock)) best = (int)i;
    return best;
}

/* Pairs pending faults with evidence, oldest fault first, until no fault has a candidate left. */
static void pair_all(qcel_pairing *p, sink *s)
{
    for (;;) {
        int f = oldest_fault(p), first = -1, multi = 0;
        unsigned i;

        if (f < 0) return;
        for (i = 0; i < QCEL_PAIR_EV; i++) {
            if (!p->ev[i].used || dist(p->ev[i].clock, p->flt[f].clock) > QCEL_PAIR_WINDOW) continue;
            if (first < 0) first = (int)i;
            else if (p->ev[i].ctx_id != p->ev[first].ctx_id) multi = 1;
            if (p->ev[i].clock < p->ev[first].clock) first = (int)i;   /* the oldest candidate */
        }
        if (first < 0) return;                     /* nothing yet: the evidence may still arrive */
        if (multi) {                               /* several contexts could be to blame: nobody is */
            for (i = 0; i < QCEL_PAIR_EV; i++)
                if (p->ev[i].used && dist(p->ev[i].clock, p->flt[f].clock) <= QCEL_PAIR_WINDOW) p->ev[i].used = 0;
            emit(s, QCEL_PAIR_AMBIGUOUS, 0, 0, p->flt[f].addr, p->flt[f].flags);
            p->n_ambiguous++;
        } else if (p->ev[first].ctx_id == 0) {
            emit(s, QCEL_PAIR_PROBE, 0, p->ev[first].job_id, p->flt[f].addr, p->flt[f].flags);
            p->n_probe++;
            p->ev[first].used = 0;
        } else {
            emit(s, QCEL_PAIR_KILL, p->ev[first].ctx_id, p->ev[first].job_id, p->flt[f].addr, p->flt[f].flags);
            p->n_kill++;
            p->ev[first].used = 0;
        }
        p->flt[f].used = 0;
    }
}

static void expire_events(qcel_pairing *p, sink *s)
{
    unsigned i;
    for (i = 0; i < QCEL_PAIR_EV; i++)
        if (p->ev[i].used && p->clock - p->ev[i].clock > QCEL_PAIR_WINDOW) { p->ev[i].used = 0; p->n_expired++; }
    for (i = 0; i < QCEL_PAIR_FLT; i++)
        if (p->flt[i].used && p->clock - p->flt[i].clock > QCEL_PAIR_WINDOW) {
            emit(s, QCEL_PAIR_UNATTRIBUTED, 0, 0, p->flt[i].addr, p->flt[i].flags);
            p->n_unattributed++;
            p->flt[i].used = 0;
        }
}

unsigned qcel_pair_completion(qcel_pairing *p, uint64_t ctx_id, uint64_t job_id, int dma_error, uint64_t now,
                              qcel_pair_verdict *out, unsigned max)
{
    sink s = { out, 0, max };
    unsigned i, slot = QCEL_PAIR_EV;

    p->clock++;
    if (dma_error) {
        for (i = 0; i < QCEL_PAIR_EV; i++) {
            if (!p->ev[i].used) { slot = i; break; }
            if (slot == QCEL_PAIR_EV || p->ev[i].clock < p->ev[slot].clock) slot = i;
        }
        if (p->ev[slot].used) p->n_dropped++;     /* full: the oldest evidence goes */
        p->ev[slot].used = 1;
        p->ev[slot].ctx_id = ctx_id;
        p->ev[slot].job_id = job_id;
        p->ev[slot].clock = p->clock;
        p->ev[slot].t = now;
    }
    pair_all(p, &s);
    expire_events(p, &s);
    return s.n;
}

unsigned qcel_pair_fault(qcel_pairing *p, uint64_t addr, unsigned flags, uint64_t now, qcel_pair_verdict *out, unsigned max)
{
    sink s = { out, 0, max };
    unsigned i, slot = QCEL_PAIR_FLT;

    p->clock++;
    for (i = 0; i < QCEL_PAIR_FLT; i++) {
        if (!p->flt[i].used) { slot = i; break; }
        if (slot == QCEL_PAIR_FLT || p->flt[i].clock < p->flt[slot].clock) slot = i;
    }
    if (p->flt[slot].used) {                       /* full: the oldest fault is given up, counted, never blamed */
        emit(&s, QCEL_PAIR_UNATTRIBUTED, 0, 0, p->flt[slot].addr, p->flt[slot].flags);
        p->n_unattributed++;
        p->n_dropped++;
    }
    p->flt[slot].used = 1;
    p->flt[slot].addr = addr;
    p->flt[slot].flags = flags;
    p->flt[slot].clock = p->clock;
    p->flt[slot].t = now;
    pair_all(p, &s);
    expire_events(p, &s);
    return s.n;
}

unsigned qcel_pair_expire(qcel_pairing *p, uint64_t now, uint64_t max_age, qcel_pair_verdict *out, unsigned max)
{
    sink s = { out, 0, max };
    unsigned i;

    for (i = 0; i < QCEL_PAIR_EV; i++)
        if (p->ev[i].used && now >= p->ev[i].t && now - p->ev[i].t > max_age) { p->ev[i].used = 0; p->n_expired++; }
    for (i = 0; i < QCEL_PAIR_FLT; i++)
        if (p->flt[i].used && now >= p->flt[i].t && now - p->flt[i].t > max_age) {
            emit(&s, QCEL_PAIR_UNATTRIBUTED, 0, 0, p->flt[i].addr, p->flt[i].flags);
            p->n_unattributed++;
            p->flt[i].used = 0;
        }
    return s.n;
}

unsigned qcel_pair_pending(const qcel_pairing *p)
{
    unsigned i, n = 0;
    for (i = 0; i < QCEL_PAIR_FLT; i++) n += p->flt[i].used;
    return n;
}
