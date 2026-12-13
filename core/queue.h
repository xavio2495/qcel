#ifndef QCEL_QUEUE_H
#define QCEL_QUEUE_H

#include <stdint.h>

#define QCEL_PRIO_LEVELS 256

/* Caller-owned node; embed it in the job. Zero-initialise before the first
   push (push trusts `queued`). Not copyable while queued. */
typedef struct qcel_qnode {
    struct qcel_qnode *prev, *next;
    uint8_t prio;
    uint8_t queued;
} qcel_qnode;

typedef struct {
    qcel_qnode *head[QCEL_PRIO_LEVELS];
    qcel_qnode *tail[QCEL_PRIO_LEVELS];
    uint64_t map[QCEL_PRIO_LEVELS / 64]; /* bit set = bucket non-empty */
    unsigned count;
} qcel_queue;

void qcel_queue_init(qcel_queue *q);
/* Appends to the FIFO of its priority. Returns 0, or -1 if already queued. */
int qcel_queue_push(qcel_queue *q, qcel_qnode *n, uint8_t prio);
/* Removes the oldest node of the highest non-empty priority; NULL if empty. */
qcel_qnode *qcel_queue_pop(qcel_queue *q);
/* The node qcel_queue_pop would return next, without removing it; NULL if empty. */
qcel_qnode *qcel_queue_peek(const qcel_queue *q);
/* Highest priority with a queued node. Returns 0, or -1 if the queue is empty. */
int qcel_queue_peek_prio(const qcel_queue *q, uint8_t *prio);
/* Removes a queued node. Returns 0, or -1 if it is not queued. The node must belong to this queue if queued. */
int qcel_queue_cancel(qcel_queue *q, qcel_qnode *n);

/* Dispatch order across bands. A job is in band 1 when its client holds an admitted contract and in band 0 otherwise; while no
   contract exists every job is in the same band. Returns 1 when job a is to be fed before job b: higher band first, then higher
   priority, then lower id (arrival order). Without contracts this is exactly the order of qcel_queue_pop. */
int qcel_job_before(unsigned band_a, uint8_t prio_a, uint64_t id_a, unsigned band_b, uint8_t prio_b, uint64_t id_b);

#endif
