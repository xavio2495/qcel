#ifndef QCEL_SCHED_H
#define QCEL_SCHED_H

#include <stdint.h>
#include "validator.h"

/* Blocking term B in cycles: one job in flight gives max_job + ring_overhead;
   queue depth d > 1 gives d * max_job. QCEL_E_INVAL for depth 0 or NULL,
   QCEL_E_2BIG on overflow. */
int qcel_blocking_term(uint64_t max_job_cycles, uint64_t ring_overhead_cycles,
                       uint32_t depth, uint64_t *b_out);

typedef struct {
    uint64_t cost;   /* worst-case job cycles C, > 0 */
    uint64_t period; /* minimum inter-arrival T, > 0 */
    uint64_t deadline;
    uint32_t prio;
} qcel_task;

#define QCEL_RTA_MAX_TASKS 64
/* Work counter: fixed-point iterations run so far (each is one pass over the task set). Per search it is
   bounded by 256, and a search that has not converged by then is reported as unschedulable. */
extern uint64_t qcel_rta_iterations;

/* Non-preemptive fixed-priority response time of task i:
   R = C_i + B_i + sum over higher-priority j of ceil(R / T_j) * C_j,
   with the sum over every other task of equal or higher priority (equal
   priority is FIFO, so it counts) and B_i the largest cost among strictly
   lower-priority tasks. QCEL_OK with *r_out
   set when R <= deadline; QCEL_E_UNSCHED when it exceeds the deadline, the
   arithmetic overflows or the iteration bound is hit; QCEL_E_INVAL for NULL,
   i >= n, n > QCEL_RTA_MAX_TASKS, or zero cost or period. */
int qcel_response_time(const qcel_task *ts, unsigned n, unsigned i, uint64_t *r_out);
/* The same with the blocking term given by the caller (it need not come from the task set: a device with a
   queue holds up to depth jobs of any priority ahead of a new one). */
int qcel_response_time_b(const qcel_task *ts, unsigned n, unsigned i, uint64_t blocking, uint64_t *r_out);

#endif
