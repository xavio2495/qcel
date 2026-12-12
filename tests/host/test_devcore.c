#include "../../server/src/plugin.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

struct null_view { struct qcel_cqe q[QCEL_MAX_INFLIGHT * 2]; unsigned head, tail, resets; };
static unsigned resets_of(struct qcel_dev *d);

int main(void)
{
    struct qcel_dev d;
    struct qcel_desc desc;
    struct qcel_cqe out[QCEL_MAX_INFLIGHT], bad;
    uint32_t ctxs[QCEL_MAX_INFLIGHT], id[QCEL_MAX_INFLIGHT], x;
    unsigned done = 0, round, i;
    int n;

    CHECK(qcel_null_dev_init(&d, 8) == 0);
    memset(&desc, 0, sizeof desc);

    /* 10000 jobs, a few in flight at a time: every one completes exactly once, never more than ring-1 out */
    for (round = 0; done < 10000; round++) {
        unsigned sub = 0;
        while (qcel_dev_submit(&d, 5 + (round & 1), &desc, &x) == 0) { id[sub++] = x; CHECK(sub < 8); }
        CHECK(sub == 7 && d.jobs.n == 7); /* limit is ring_size - 1 */
        CHECK(qcel_dev_submit(&d, 1, &desc, &x) == QCEL_E_NOSPC);
        n = qcel_dev_drain(&d, out, ctxs);
        CHECK(n == 7);
        for (i = 0; i < 7; i++) CHECK(out[i].status == QCEL_E_OK && out[i].job_id == id[i] && ctxs[i] == 5 + (round & 1));
        done += 7;
        CHECK(d.jobs.n == 0);
    }
    CHECK(d.faults == 0);

    /* misbehaving device: each lie ends in a reset and E_RESET for everything in flight */
    for (round = 0; round < 5; round++) {
        CHECK(qcel_dev_submit(&d, 9, &desc, &id[0]) == 0 && qcel_dev_submit(&d, 9, &desc, &id[1]) == 0);
        memset(&bad, 0, sizeof bad);
        if (round < 4) { struct null_view *v = (struct null_view *)d.priv; v->head = v->tail; } /* device lost both jobs */
        if (round == 0) { bad.job_id = 0; }                          /* job id zero */
        if (round == 1) { bad.job_id = 0xdeadbeef; }                 /* unknown id */
        if (round == 2) { bad.job_id = id[0]; bad.status = 77; }     /* status out of range */
        if (round == 3) { bad.job_id = id[0]; bad.reserved = 1; }    /* reserved bits set */
        if (round == 4) { bad.job_id = id[0]; }                      /* duplicate of the one n_submit queued */
        CHECK(qcel_null_push(&d, &bad) == 0);
        n = qcel_dev_drain(&d, out, ctxs);
        /* round 4: both real completions come first and are delivered; the duplicate then faults */
        CHECK(n == 2 && d.faults == round + 1 && d.jobs.n == 0);
        for (i = 0; i < 2; i++) CHECK(ctxs[i] == 9 && out[i].status == (round < 4 ? QCEL_E_RESET : QCEL_E_OK));
        CHECK(resets_of(&d) == round + 1);
    }

    /* NULL arguments */
    CHECK(qcel_dev_submit(NULL, 1, &desc, &x) == QCEL_E_INVAL && qcel_dev_drain(&d, NULL, ctxs) == QCEL_E_INVAL);
    qcel_null_dev_free(&d);
    printf("devcore: ok (10000 jobs completed once each, 5 hostile completion records each reset the device)\n");
    return 0;
}

/* The null plugin counts resets in the last word of its state; read it through a completion-free path. */
static unsigned resets_of(struct qcel_dev *d) { return ((struct null_view *)d->priv)->resets; }
