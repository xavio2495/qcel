#include "../../core/queue.h"
#include <stdio.h>
#include <stdlib.h>

#define N 64
typedef struct { qcel_qnode n; int in_ref; uint8_t prio; unsigned seq; } job;

static uint64_t rs = 88172645463325252ULL;
static unsigned rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (unsigned)(rs >> 11); }

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* Reference: highest prio, then lowest push sequence number. */
static job *ref_pop(job *j, int remove)
{
    job *best = NULL;
    int i;
    for (i = 0; i < N; i++) {
        if (!j[i].in_ref) continue;
        if (!best || j[i].prio > best->prio ||
            (j[i].prio == best->prio && j[i].seq < best->seq)) best = &j[i];
    }
    if (best && remove) best->in_ref = 0;
    return best;
}

int main(void)
{
    static job j[N];
    qcel_queue q;
    unsigned seq = 0, ref_count = 0, round, pops = 0, cancels = 0;

    qcel_queue_init(&q);
    CHECK(qcel_queue_pop(&q) == NULL);

    for (round = 0; round < 200000; round++) {
        unsigned op = rnd() % 3, i = rnd() % N;
        /* few distinct priorities half the time to force FIFO ties; edges often */
        uint8_t prio = (rnd() & 1) ? (uint8_t)(rnd() % 4 * 85) : (uint8_t)rnd();
        if (op == 0) {
            int r = qcel_queue_push(&q, &j[i].n, prio);
            CHECK((r == 0) == !j[i].in_ref);
            if (r == 0) { j[i].in_ref = 1; j[i].prio = prio; j[i].seq = seq++; ref_count++; }
        } else if (op == 1) {
            job *want = ref_pop(j, 1);
            qcel_qnode *got = qcel_queue_pop(&q);
            CHECK((want == NULL) == (got == NULL));
            if (want) { CHECK(got == &want->n); ref_count--; pops++; }
        } else {
            int r = qcel_queue_cancel(&q, &j[i].n);
            CHECK((r == 0) == j[i].in_ref);
            if (r == 0) { j[i].in_ref = 0; ref_count--; cancels++; }
        }
        {   /* highest queued priority always matches the reference */
            job *top = ref_pop(j, 0);
            uint8_t pk = 0;
            CHECK((qcel_queue_peek_prio(&q, &pk) == 0) == (top != NULL));
            if (top) CHECK(pk == top->prio && qcel_queue_peek(&q) == &top->n);
            else CHECK(qcel_queue_peek(&q) == NULL);
        }
        CHECK(q.count == ref_count);
    }
    CHECK(pops > 1000 && cancels > 1000);
    printf("queue: %u rounds, %u pops, %u cancels, all matched reference\n", round, pops, cancels);
    return 0;
}
