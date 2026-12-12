#ifndef QCEL_MODES_CORE_H
#define QCEL_MODES_CORE_H

#include <stddef.h>
#include <stdint.h>

/* The accelerator configuration a mode selects. */
typedef struct {
    uint32_t clk_div;           /* clock divider: model time per cycle is clk_div / f_hz */
    uint32_t queue_depth;       /* jobs the device may hold at once */
    uint64_t max_job_cycles;    /* largest job the driver accepts (cycles at clk_div 1) */
    uint64_t batch_window_ns;   /* the dispatcher may hold a job this long before feeding it */
} qcel_cfg;

/* What the check needs to know about the device and the ceilings a configuration may not exceed. */
typedef struct {
    uint64_t f_hz;              /* nominal clock, 1 .. 10^10 */
    uint32_t ring_overhead_cycles;
    uint32_t clk_div_max;       /* 1..8 */
    uint32_t depth_max;         /* ceiling for queue_depth */
    uint64_t job_max;           /* ceiling for max_job_cycles */
} qcel_env;

#define QCEL_MAX_CONTRACTS 32

/* A periodic client's declared need. */
typedef struct {
    char name[24];
    uint32_t prio;
    uint64_t period_ns, deadline_ns;   /* deadline_ns <= period_ns */
    uint64_t wcet_cycles;              /* worst-case job, in cycles at clk_div 1 */
} qcel_contract;

enum { QCEL_WHY_NONE = 0, QCEL_WHY_RANGE, QCEL_WHY_JOB_TOO_BIG, QCEL_WHY_MISS, QCEL_WHY_BAD_CONTRACT };

typedef struct {
    int code;                   /* QCEL_WHY_* */
    int contract;               /* index of the contract named, or -1 */
    char text[256];             /* "contract <name> (period N us) would miss: ..." */
} qcel_admit_why;

/* cycles -> model nanoseconds at this divider, rounded up; UINT64_MAX on overflow. */
uint64_t qcel_cycles_to_ns(uint64_t cycles, uint32_t clk_div, uint64_t f_hz);

/* Blocking term of a configuration in model nanoseconds (what a job can wait behind work already on the
   device): queue depth d > 1 holds d jobs of up to max_job_cycles; depth 1 holds one plus the ring overhead.
   The batch window is added on top, since a job may be held that long before it is fed. */
uint64_t qcel_cfg_blocking_ns(const qcel_env *env, const qcel_cfg *cfg);

/* Admission check: every contract's worst-case response time, under this configuration, is within its
   deadline (non-preemptive fixed priority, equal priority FIFO). Returns 0, QCEL_E_UNSCHED (a contract would
   miss, or a job exceeds the size cap), or QCEL_E_INVAL (bad configuration, environment or contract). w, if
   given, says why and names the contract. */
int qcel_admit_check(const qcel_env *env, const qcel_contract *c, unsigned n, const qcel_cfg *cfg, qcel_admit_why *w);

/* Work counters for the simulator, for tests and diagnosis. */
extern uint64_t qcel_refsim_events;     /* events run by the last qcel_refsim call */
#define QCEL_SIM_MAX_EVENTS 250000u     /* a run that needs more is refused (QCEL_E_2BIG), never cut short */
#define QCEL_SIM_MAX_JOBS 20000u        /* contract jobs per run */

/* Least common multiple of the contract periods, overflow-checked and capped: QCEL_E_2BIG if it exceeds cap_ns. */
int qcel_hyperperiod_ns(const qcel_contract *c, unsigned n, uint64_t cap_ns, uint64_t *out);

#define QCEL_MAX_STEPS 8

/* Plan a -> b as single-knob steps in the safe order: shrink max_job_cycles; speed the clock; shrink queue depth
   and batch window; slow the clock; grow max_job_cycles; grow queue depth and batch window. Every
   intermediate configuration is checked with qcel_admit_check; the plan is refused at the first step that
   would miss, with that step's reason. steps[0..*n_steps) are the configurations to apply in order (each
   differs from the one before in exactly one knob; the last equals b). */
int qcel_plan_transition(const qcel_env *env, const qcel_contract *c, unsigned n, const qcel_cfg *a, const qcel_cfg *b,
                         qcel_cfg steps[QCEL_MAX_STEPS], unsigned *n_steps, qcel_admit_why *w);

/* Reference simulator: runs the queue in model time with worst-case jobs over `horizon_ns`, against an adversarial
   background (the device is always kept full with best-effort jobs of max_job_cycles, and every contract job is held
   for the whole batch window). phase_ns[i] shifts contract i's first release (NULL = all at 0). Fills worst_ns[i]
   (the worst response seen per contract; worst_ns may be NULL) and returns the number of deadline misses, or a
   negative QCEL_E_* code (QCEL_E_2BIG if the run would need too many jobs). */
int qcel_refsim(const qcel_env *env, const qcel_contract *c, unsigned n, const qcel_cfg *cfg, const uint64_t *phase_ns,
                uint64_t horizon_ns, uint64_t *worst_ns);

#endif
