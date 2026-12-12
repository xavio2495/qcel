#ifndef QCEL_TUNER_H
#define QCEL_TUNER_H

#include <stddef.h>
#include <stdint.h>
#include "modes_core.h"

/* The commissioning tuner: sweeps the candidate values of each mode field over a declared workload, scores
   every configuration by COUNTS (deadline misses, dropped jobs, shed jobs), and proposes the most preferred
   configuration that does the least damage. It only proposes; applying anything is the integrator's decision. */

#define QCEL_TUNE_MAX_VALUES 8

typedef struct {
    unsigned n_clk, n_depth, n_max, n_batch;
    uint32_t clk[QCEL_TUNE_MAX_VALUES];
    uint32_t depth[QCEL_TUNE_MAX_VALUES];
    uint64_t max_job[QCEL_TUNE_MAX_VALUES];
    uint64_t batch_ns[QCEL_TUNE_MAX_VALUES];
} qcel_space;

typedef struct { uint64_t misses, drops, sheds; } qcel_counts;

/* Which of two equally harmless configurations is preferred. */
enum {
    QCEL_PREF_COOL = 0,  /* the slowest clock, the longest batch window, the shallowest queue, the biggest jobs */
    QCEL_PREF_FAST = 1   /* the fastest clock, no batching, the shallowest queue, the biggest jobs */
};

/* Measures one configuration. Returns 0 and fills *out, or a negative code when it cannot be measured (the
   configuration is then scored as the worst possible). */
typedef int (*qcel_eval_fn)(void *ctx, const qcel_cfg *cfg, qcel_counts *out);

typedef struct {
    qcel_cfg cfg;
    qcel_counts counts;
    unsigned evals;            /* configurations measured, the neighbour probes for the explanation included */
    char why[1024];            /* one line per knob, ending in a newline */
} qcel_tune_result;

/* Sweeps the whole space (at most 8^4 configurations) and fills *res. QCEL_E_INVAL for an empty or oversized
   space, a value outside the ranges qcel_cfg allows, or NULL arguments. */
int qcel_tune_sweep(const qcel_space *space, int pref, qcel_eval_fn eval, void *ctx, qcel_tune_result *res);

/* Total order used by the sweep: less harm first, then preference. Positive when a is better than b. */
int qcel_tune_better(int pref, const qcel_cfg *a, const qcel_counts *ca, const qcel_cfg *b, const qcel_counts *cb);

/* An evaluator for the reference simulator: the contracts, the environment and a few release phases. */
typedef struct {
    const qcel_env *env;
    const qcel_contract_def *contracts;
    unsigned n;
    uint64_t horizon_ns;
} qcel_sim_eval;

int qcel_tune_eval_sim(void *ctx, const qcel_cfg *cfg, qcel_counts *out);

#endif
