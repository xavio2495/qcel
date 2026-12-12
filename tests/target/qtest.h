/* Shared helpers for the on-target tests: shared buffers, one-job submit and a bounded wait. */
#ifndef QTEST_H
#define QTEST_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <unistd.h>
#include "../../lib/libqcel.c"
#include "qnum.h"

#define HANG_BOUND_NS 20000000000ull /* only detects a hung test; no check depends on elapsed time */

struct qbuf { int shm; int8_t *mem; uint32_t id; uint64_t size; };

static inline int qbuf_new(int fd, struct qbuf *b, uint64_t size)
{
    b->size = size;
    b->shm = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (b->shm < 0 || ftruncate(b->shm, (off_t)size) != 0) return errno;
    b->mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, b->shm, 0);
    if (b->mem == MAP_FAILED) return errno;
    return qcel_import(fd, b->shm, size, &b->id);
}

static inline void relu_req(qcel_submit_t *r, const struct qbuf *in, const struct qbuf *out, uint32_t len)
{
    memset(r, 0, sizeof *r);
    r->op = QCEL_OP_RELU_INT8;
    r->in.buf_id = in->id; r->in.len = len;
    r->out.buf_id = out->id; r->out.len = len;
}

/* Waits for one job, bounded so a stuck server fails the test instead of hanging it. */
static inline int wait_bounded(int fd, uint64_t id, qcel_wait_t *w)
{
    uint64_t ns = HANG_BOUND_NS;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_REPLY, NULL, &ns, NULL);
    return qcel_wait(fd, id, w);
}

/* Runs one RELU job on fresh data and returns its completion status, or -1 on a call error. */
static inline int run_relu(int fd, const struct qbuf *in, const struct qbuf *out, int *correct)
{
    qcel_submit_t r;
    qcel_wait_t w;
    unsigned i;
    int bad = 0;
    for (i = 0; i < 64; i++) in->mem[i] = (int8_t)(i * 5 - 150);
    memset(out->mem, 0x55, 64);
    relu_req(&r, in, out, 64);
    if (qcel_submit(fd, &r) || wait_bounded(fd, r.job_id, &w)) return -1;
    for (i = 0; i < 64; i++) bad += out->mem[i] != (in->mem[i] > 0 ? in->mem[i] : 0);
    if (correct) *correct = !bad;
    return w.status;
}

#endif
