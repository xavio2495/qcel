#include "../../core/queue.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* The dispatch order across bands: a contract holder's job first, priority and arrival order inside a band, and with no contracts
   (one band) the same order the queue itself gives. Checked against the queue on random jobs. */
static void bands(void)
{
    enum { M = 40 };
    struct { unsigned band; uint8_t prio; uint64_t id; qcel_qnode n; } b[M];
    unsigned round, i, k;
    qcel_queue q;

    CHECK(qcel_job_before(1, 0, 9, 0, 255, 1));                    /* a holder at priority 0 goes before a non-holder at 255 */
    CHECK(!qcel_job_before(0, 255, 1, 1, 0, 9));
    CHECK(qcel_job_before(1, 5, 9, 1, 4, 1) && !qcel_job_before(1, 4, 1, 1, 5, 9));   /* priority inside a band */
    CHECK(qcel_job_before(0, 5, 1, 0, 5, 2) && !qcel_job_before(0, 5, 2, 0, 5, 1));   /* arrival order among equals */
    CHECK(!qcel_job_before(1, 5, 1, 1, 5, 1));                     /* never before itself */
    for (round = 0; round < 2000; round++) {
        int one_band = round & 1;
        unsigned order[M], n = 0;
        qcel_queue_init(&q);
        for (i = 0; i < M; i++) {
            b[i].band = one_band ? 1 : (rnd() & 1);
            b[i].prio = (rnd() & 1) ? (uint8_t)(rnd() % 4 * 85) : (uint8_t)rnd();
            b[i].id = i + 1;
            memset(&b[i].n, 0, sizeof b[i].n);
            if (one_band) CHECK(qcel_queue_push(&q, &b[i].n, b[i].prio) == 0);
        }
        /* selection by qcel_job_before, repeatedly, as the dispatcher does */
        for (k = 0; k < M; k++) {
            int best = -1;
            for (i = 0; i < M; i++) {
                unsigned used = 0, u;
                for (u = 0; u < n; u++) if (order[u] == i) used = 1;
                if (used) continue;
                if (best < 0 || qcel_job_before(b[i].band, b[i].prio, b[i].id, b[best].band, b[best].prio, b[best].id)) best = (int)i;
            }
            order[n++] = (unsigned)best;
        }
        for (k = 0; k + 1 < M; k++) {   /* the order is total and non-increasing in (band, prio) */
            CHECK(b[order[k]].band >= b[order[k + 1]].band);
            if (b[order[k]].band == b[order[k + 1]].band) {
                CHECK(b[order[k]].prio >= b[order[k + 1]].prio);
                if (b[order[k]].prio == b[order[k + 1]].prio) CHECK(b[order[k]].id < b[order[k + 1]].id);
            }
        }
        if (one_band) for (k = 0; k < M; k++) {   /* one band: the queue pops the same job */
            qcel_qnode *p = qcel_queue_pop(&q);
            CHECK(p == &b[order[k]].n);
        }
    }
}

int main(void)
{
    bands();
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
