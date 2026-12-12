#ifndef QCEL_JOBTAB_H
#define QCEL_JOBTAB_H

#include <stdint.h>
#include "validator.h"

#define QCEL_MAX_INFLIGHT 64

typedef struct {
    uint32_t job_id;
    uint32_t ctx;
    uint8_t used;
} qcel_inflight;

/* Jobs handed to the device and not yet completed. Completion records come from
   hardware and are untrusted: only ids found here are accepted, once each. */
typedef struct {
    qcel_inflight s[QCEL_MAX_INFLIGHT];
    unsigned n, limit;
    uint32_t next_id;
} qcel_jobtab;

/* limit is clamped to QCEL_MAX_INFLIGHT; the caller keeps it below the device ring size. */
void qcel_jobtab_init(qcel_jobtab *t, unsigned limit);
/* Allocates a live, non-zero job id for ctx (non-zero). QCEL_E_NOSPC at the limit. */
int qcel_jobtab_add(qcel_jobtab *t, uint32_t ctx, uint32_t *job_id);
/* Removes job_id and returns its ctx; QCEL_E_PERM if it is not in flight. */
int qcel_jobtab_complete(qcel_jobtab *t, uint32_t job_id, uint32_t *ctx);
/* Removes any one job (for failing everything after a reset); QCEL_E_PERM when empty. */
int qcel_jobtab_pop_any(qcel_jobtab *t, uint32_t *job_id, uint32_t *ctx);

#endif
