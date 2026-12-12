#include "../../core/pairing.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

static qcel_pairing P;
static qcel_pair_verdict V[8];
static uint64_t now_;

static unsigned comp(uint64_t ctx, uint64_t job, int dma) { return qcel_pair_completion(&P, ctx, job, dma, now_++, V, 8); }
static unsigned flt(uint64_t addr) { return qcel_pair_fault(&P, addr, 2, now_++, V, 8); }
static void fresh(void) { qcel_pair_init(&P); now_ = 1000; }

static void fixed(void)
{
    unsigned n, i;

    /* the evidence first, then the fault: the context is stopped */
    fresh();
    CHECK(comp(5, 50, 1) == 0);
    n = flt(0x1000);
    CHECK(n == 1 && V[0].kind == QCEL_PAIR_KILL && V[0].ctx_id == 5 && V[0].job_id == 50 && V[0].addr == 0x1000 && V[0].flags == 2);
    /* the fault first, then the evidence (the fault thread ran before the interrupt thread) */
    fresh();
    CHECK(flt(0x2000) == 0 && qcel_pair_pending(&P) == 1);
    n = comp(7, 70, 1);
    CHECK(n == 1 && V[0].kind == QCEL_PAIR_KILL && V[0].ctx_id == 7 && qcel_pair_pending(&P) == 0);
    /* other completions in between do not matter: honest jobs finishing normally are not evidence */
    fresh();
    flt(0x3000);
    for (i = 0; i < 10; i++) CHECK(comp(1 + i % 3, 100 + i, 0) == 0);
    n = comp(9, 90, 1);
    CHECK(n == 1 && V[0].kind == QCEL_PAIR_KILL && V[0].ctx_id == 9);
    /* a fault with no E_DMA anywhere: nobody dies, the fault is counted once the window has passed */
    fresh();
    flt(0x4000);
    for (i = 0; i < QCEL_PAIR_WINDOW; i++) CHECK(comp(2, i, 0) == 0);
    n = comp(2, 99, 0);
    CHECK(n == 1 && V[0].kind == QCEL_PAIR_UNATTRIBUTED && V[0].addr == 0x4000 && P.n_unattributed == 1 && P.n_kill == 0 && qcel_pair_pending(&P) == 0);
    /* ... or by age, when nothing else happens */
    fresh();
    flt(0x5000);
    CHECK(qcel_pair_expire(&P, now_ + 10, 100, V, 8) == 0 && qcel_pair_pending(&P) == 1);
    n = qcel_pair_expire(&P, now_ + 1000, 100, V, 8);
    CHECK(n == 1 && V[0].kind == QCEL_PAIR_UNATTRIBUTED && P.n_kill == 0 && qcel_pair_pending(&P) == 0);
    /* an E_DMA with no fault is just a failed job: it expires, and a later fault does not find it */
    fresh();
    comp(4, 40, 1);
    for (i = 0; i < QCEL_PAIR_WINDOW + 2; i++) comp(1, 1, 0);
    CHECK(P.n_expired == 1);
    flt(0x6000);
    comp(8, 80, 1);
    CHECK(P.n_kill == 1 && P.n_ambiguous == 0);            /* the fault went to ctx 8, not to the stale ctx 4 */
    /* two contexts both reported DMA errors near one fault: nobody is killed, both pieces of evidence are used up */
    fresh();
    comp(4, 40, 1);
    comp(8, 80, 1);
    n = flt(0x7000);
    CHECK(n == 1 && V[0].kind == QCEL_PAIR_AMBIGUOUS && P.n_kill == 0 && P.n_ambiguous == 1);
    n = flt(0x7100);                                       /* nothing left to pair with: not reused */
    CHECK(n == 0 && qcel_pair_pending(&P) == 1);
    /* each piece of evidence is used once */
    fresh();
    comp(6, 60, 1);
    CHECK(flt(0x8000) == 1 && V[0].kind == QCEL_PAIR_KILL);
    CHECK(flt(0x8100) == 0 && P.n_kill == 1 && qcel_pair_pending(&P) == 1);
    /* two jobs of one context with one fault: one kill, one piece of evidence left */
    fresh();
    comp(6, 60, 1); comp(6, 61, 1);
    CHECK(flt(0x9000) == 1 && V[0].kind == QCEL_PAIR_KILL && V[0].job_id == 60 && P.n_kill == 1);
    /* the probe: its fault is not blamed on a client */
    fresh();
    comp(0, 1, 1);
    CHECK(flt(0xa000) == 1 && V[0].kind == QCEL_PAIR_PROBE && P.n_kill == 0 && P.n_probe == 1);
    /* the probe's evidence and a client's near one fault: ambiguous */
    fresh();
    comp(0, 1, 1); comp(3, 30, 1);
    CHECK(flt(0xb000) == 1 && V[0].kind == QCEL_PAIR_AMBIGUOUS);
    /* faults arriving before any completion at all queue up in order, each paired with its own evidence */
    fresh();
    flt(0xc000); flt(0xc100);
    CHECK(comp(1, 10, 1) == 1 && V[0].kind == QCEL_PAIR_KILL && V[0].addr == 0xc000);
    CHECK(comp(2, 20, 1) == 1 && V[0].kind == QCEL_PAIR_KILL && V[0].addr == 0xc100 && V[0].ctx_id == 2);
    /* full tables: the oldest goes, nothing is blamed */
    fresh();
    for (i = 0; i < QCEL_PAIR_FLT + 4; i++) { flt(0xd000 + i); }
    CHECK(P.n_kill == 0 && P.n_dropped >= 4 && qcel_pair_pending(&P) <= QCEL_PAIR_FLT);
    fresh();
    for (i = 0; i < QCEL_PAIR_EV + 4; i++) comp(1 + i, i, 1);
    CHECK(P.n_dropped >= 4 && P.n_kill == 0);
    /* a verdict buffer too small loses verdicts, never memory */
    fresh();
    comp(1, 1, 1); comp(2, 2, 1);
    CHECK(qcel_pair_fault(&P, 1, 0, now_, V, 0) == 0);
}

/* A simulated machine: honest contexts never report DMA errors; rogue ones report one and a fault comes with it, in
   either order and with other completions in between. Whatever the interleaving, no honest context is ever blamed,
   every blamed context had evidence, and no evidence or fault is used twice. */
static uint64_t sim_used[4096], sim_kills;
static unsigned sim_n_used;

/* Looks at the verdicts of the call that just returned n of them. */
static void inspect(unsigned n)
{
    unsigned i, k;
    for (k = 0; k < n; k++) {
        if (V[k].kind != QCEL_PAIR_KILL) continue;
        CHECK(V[k].ctx_id == 100);                                    /* an honest context is never blamed */
        sim_kills++;
        for (i = 0; i < sim_n_used; i++) CHECK(sim_used[i] != V[k].job_id);   /* evidence is used once */
        if (sim_n_used < 4096) sim_used[sim_n_used++] = V[k].job_id;
    }
}
static void c_(uint64_t ctx, uint64_t job, int dma) { inspect(comp(ctx, job, dma)); }
static void f_(uint64_t addr) { inspect(flt(addr)); }

static void simulate(void)
{
    unsigned round;
    uint64_t faults = 0;

    for (round = 0; round < 20000; round++) {
        uint64_t job = 1;
        unsigned step, steps = 200;
        struct { uint64_t job; int has_fault; } pending_rogue[8];
        unsigned npr = 0;

        fresh();
        sim_n_used = 0;
        for (step = 0; step < steps; step++) {
            unsigned kind = (unsigned)(rnd() % 10);
            if (kind < 6) {                                    /* an honest completion (contexts 1..4), no DMA error */
                c_(1 + rnd() % 4, job++, 0);
            } else if (kind < 8 && npr < 8) {                  /* a rogue job's E_DMA, its fault to follow (or precede) */
                uint64_t rj = job++;
                if (rnd() & 1) { f_(0xf000 + rj); faults++; pending_rogue[npr].job = rj; pending_rogue[npr++].has_fault = 1; }
                else { c_(100, rj, 1); pending_rogue[npr].job = rj; pending_rogue[npr++].has_fault = 0; }
            } else if (npr) {                                  /* the other half of an earlier rogue pair */
                unsigned x = (unsigned)(rnd() % npr);
                if (pending_rogue[x].has_fault) c_(100, pending_rogue[x].job, 1);
                else { f_(0xf000 + pending_rogue[x].job); faults++; }
                pending_rogue[x] = pending_rogue[--npr];
            } else {                                           /* noise: a fault with no job behind it */
                f_(0xe000 + step); faults++;
            }
        }
        CHECK(P.n_kill + P.n_ambiguous + P.n_unattributed + P.n_probe <= faults + 1);   /* a fault ends in one outcome only */
    }
    CHECK(sim_kills > 1000);                                    /* and the pairing does work in this mix */
}

/* Adversarial: honest contexts DO report DMA errors with no fault, and faults come from elsewhere. What may not happen
   is a kill when two contexts' evidence sits in the window of one fault. */
static void adversarial(void)
{
    unsigned it;
    for (it = 0; it < 200000; it++) {
        unsigned n, k, ctxs[3] = { 0, 0, 0 }, distinct;
        uint64_t i;
        fresh();
        for (i = 0; i < 6; i++) { uint64_t c = 1 + rnd() % 3; if (rnd() & 1) { comp(c, i, 1); ctxs[c - 1] = 1; } else comp(c, i, 0); }
        n = flt(0xabc);
        distinct = ctxs[0] + ctxs[1] + ctxs[2];
        for (k = 0; k < n; k++) if (V[k].kind == QCEL_PAIR_KILL) CHECK(distinct == 1);   /* a kill needs exactly one candidate context */
        if (distinct >= 2) CHECK(P.n_kill == 0 && P.n_ambiguous >= 1);
        if (distinct == 0) CHECK(P.n_kill == 0 && qcel_pair_pending(&P) == 1);
    }
}

int main(void)
{
    fixed();
    simulate();
    adversarial();
    printf("pairing: ok (fixed cases, 20000 simulated rogue/honest interleavings, 200000 adversarial evidence mixes)\n");
    return 0;
}
