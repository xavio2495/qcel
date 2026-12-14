#include "queue.h"
#include <stddef.h>

static void set_bit(qcel_queue *q, unsigned p, int on)
{
    uint64_t m = (uint64_t)1 << (p & 63);
    if (on) q->map[p >> 6] |= m; else q->map[p >> 6] &= ~m;
}

void qcel_queue_init(qcel_queue *q)
{
    unsigned i;
    for (i = 0; i < QCEL_PRIO_LEVELS; i++) q->head[i] = q->tail[i] = NULL;
    for (i = 0; i < QCEL_PRIO_LEVELS / 64; i++) q->map[i] = 0;
    q->count = 0;
}

int qcel_queue_push(qcel_queue *q, qcel_qnode *n, uint8_t prio)
{
    if (n->queued) return -1;
    n->prio = prio;
    n->next = NULL;
    n->prev = q->tail[prio];
    if (n->prev) n->prev->next = n; else q->head[prio] = n;
    q->tail[prio] = n;
    set_bit(q, prio, 1);
    n->queued = 1;
    q->count++;
    return 0;
}

int qcel_queue_cancel(qcel_queue *q, qcel_qnode *n)
{
    unsigned p = n->prio;
    if (!n->queued) return -1;
    if (n->prev) n->prev->next = n->next; else q->head[p] = n->next;
    if (n->next) n->next->prev = n->prev; else q->tail[p] = n->prev;
    if (!q->head[p]) set_bit(q, p, 0);
    n->prev = n->next = NULL;
    n->queued = 0;
    q->count--;
    return 0;
}

qcel_qnode *qcel_queue_pop(qcel_queue *q)
{
    int w, b;
    qcel_qnode *n;
    for (w = QCEL_PRIO_LEVELS / 64 - 1; w >= 0; w--) {
        if (!q->map[w]) continue;
        b = 63;
        while (!(q->map[w] >> b & 1)) b--;
        n = q->head[w * 64 + b];
        qcel_queue_cancel(q, n);
        return n;
    }
    return NULL;
}

int qcel_queue_peek_prio(const qcel_queue *q, uint8_t *prio)
{
    int w, b;
    for (w = QCEL_PRIO_LEVELS / 64 - 1; w >= 0; w--) {
        if (!q->map[w]) continue;
        b = 63;
        while (!(q->map[w] >> b & 1)) b--;
        *prio = (uint8_t)(w * 64 + b);
        return 0;
    }
    return -1;
}

qcel_qnode *qcel_queue_peek(const qcel_queue *q)
{
    uint8_t p;
    return qcel_queue_peek_prio(q, &p) == 0 ? q->head[p] : NULL;
}

int qcel_job_before(unsigned band_a, uint8_t prio_a, uint64_t id_a, unsigned band_b, uint8_t prio_b, uint64_t id_b)
{
    if (band_a != band_b) return band_a > band_b;
    if (prio_a != prio_b) return prio_a > prio_b;
    return id_a < id_b;
}
