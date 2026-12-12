#ifndef QCEL_CORE_PAIRING_H
#define QCEL_CORE_PAIRING_H

#include <stdint.h>

/* Who is to blame for a DMA fault? The IOMMU reports a fault address and a device, not a job; the job's
   completion carries the DMA error but not the fault. A context is killed only when the two PAIR: an IOMMU
   fault and an E_DMA completion from that context, close together. Never kill on ambiguity: sparing a rogue
   for one round costs nothing (the IOMMU already blocked the write), killing an honest client does.

   Rules
   - Each fault and each piece of evidence (an E_DMA completion) is used at most once.
   - A fault pairs with evidence arriving within QCEL_PAIR_WINDOW events (completions and faults) of it, in
     either order. If the candidates in the window belong to more than one context the fault is AMBIGUOUS:
     nobody is killed and the candidates are consumed.
   - A fault that finds nothing within the window, or waits longer than max_age, is UNATTRIBUTED: counted, never
     blamed on anyone. Evidence that never meets a fault expires; an E_DMA with no fault is just a failed job.
   - The device's own idea of the running job (CUR_JOB_ID) is deliberately not an input: it may name a job the
     device moved on to after the fault.
   Pure C, no clock of its own: the caller passes a monotonic time in nanoseconds. */

#define QCEL_PAIR_EV 16
#define QCEL_PAIR_FLT 16
/* Judgment, not measurement: wide enough for a fault and its completion to arrive in either order past a burst of other
   completions, narrow enough that evidence does not outlive the fault it belongs to. */
#define QCEL_PAIR_WINDOW 16

enum { QCEL_PAIR_KILL = 1, QCEL_PAIR_PROBE, QCEL_PAIR_UNATTRIBUTED, QCEL_PAIR_AMBIGUOUS };

typedef struct {
    int kind;
    uint64_t ctx_id;     /* KILL: the context to stop; PROBE: 0 */
    uint64_t job_id;     /* KILL, PROBE: the job whose completion was the evidence */
    uint64_t addr;       /* the fault address */
    unsigned flags;
} qcel_pair_verdict;

typedef struct {
    struct { uint64_t ctx_id, job_id, clock, t; uint8_t used; } ev[QCEL_PAIR_EV];
    struct { uint64_t addr, clock, t; unsigned flags; uint8_t used; } flt[QCEL_PAIR_FLT];
    uint64_t clock;
    uint64_t n_kill, n_probe, n_unattributed, n_ambiguous, n_expired, n_dropped;
} qcel_pairing;

void qcel_pair_init(qcel_pairing *p);

/* A job completed. dma_error: the completion reported QCEL_E_DMA (and the job really reached the device).
   ctx_id 0 is the server's own probe. Returns the number of verdicts stored (at most max). */
unsigned qcel_pair_completion(qcel_pairing *p, uint64_t ctx_id, uint64_t job_id, int dma_error, uint64_t now,
                              qcel_pair_verdict *out, unsigned max);
/* The IOMMU reported a fault. */
unsigned qcel_pair_fault(qcel_pairing *p, uint64_t addr, unsigned flags, uint64_t now, qcel_pair_verdict *out, unsigned max);
/* Time passing: faults older than max_age become unattributed, evidence older than max_age is dropped. */
unsigned qcel_pair_expire(qcel_pairing *p, uint64_t now, uint64_t max_age, qcel_pair_verdict *out, unsigned max);
/* Faults still waiting for evidence. */
unsigned qcel_pair_pending(const qcel_pairing *p);

#endif
