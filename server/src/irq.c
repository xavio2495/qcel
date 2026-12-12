#include "hw.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/neutrino.h>
#include <sys/slog2.h>

struct ist { int irq, idx; qcel_irq_fn fn; void *arg; int prio; };

/* Attaches in the thread that waits; the vector is unmasked only after the handler has run, so none are lost. */
static void *ist_main(void *p)
{
    struct ist s = *(struct ist *)p;
    int id;
    free(p);
    if (ThreadCtl(_NTO_TCTL_IO, 0) == -1) {
        qcel_log(SLOG2_ERROR, "irq: ThreadCtl(_NTO_TCTL_IO) failed (%d)", errno);
        return NULL;
    }
    id = InterruptAttachThread(s.irq, _NTO_INTR_FLAGS_TRK_MSK);
    if (id == -1) {
        qcel_log(SLOG2_ERROR, "irq: InterruptAttachThread(%d) failed (%d)", s.irq, errno);
        return NULL;
    }
    qcel_log(SLOG2_INFO, "irq: vector %d attached (id %d)", s.idx, id);
    for (;;) {
        if (InterruptWait(0, NULL) == -1) { qcel_log(SLOG2_INFO, "irq: wait error %d", errno); continue; }
        s.fn(s.arg, s.idx);
        InterruptUnmask(s.irq, id);
    }
    return NULL;
}

int qcel_irq_start(int irq, int vector_index, int priority, qcel_irq_fn fn, void *arg)
{
    pthread_attr_t at;
    struct sched_param sp;
    pthread_t t;
    struct ist *s = calloc(1, sizeof *s);
    int rc;
    if (!s || !fn || priority < 1 || priority > 255) { free(s); return -EINVAL; }
    s->irq = irq; s->idx = vector_index; s->fn = fn; s->arg = arg; s->prio = priority;
    pthread_attr_init(&at);
    pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&at, SCHED_FIFO);
    sp.sched_priority = priority;
    pthread_attr_setschedparam(&at, &sp);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    rc = pthread_create(&t, &at, ist_main, s);
    pthread_attr_destroy(&at);
    if (rc) { free(s); return -rc; }
    qcel_log(SLOG2_INFO, "irq: vector %d (irq %d) served at priority %d", vector_index, irq, priority);
    return 0;
}
