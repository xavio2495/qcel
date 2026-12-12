#ifndef QCEL_SERVER_H
#define QCEL_SERVER_H

#include <pthread.h>
#include "hw.h"
#include "plugin.h"
#include "../../confine/manifest.h"

struct qcel_server {
    struct qcel_hw hw;
    struct qcel_dev dev;
    qcel_manifest mf;
    struct qcel_dmabuf ring, cq;
    pthread_mutex_t lock;     /* guards dev, counters and the ring */
    pthread_cond_t done;      /* signalled after each drain */
    uint64_t blocking_cycles; /* published blocking term B */
    unsigned next_ctx;
    uint64_t completed, failed; /* completions seen, and those with a non-OK status */
};

size_t qcel_simnpu_priv_size(void);
void qcel_simnpu_state(struct qcel_dev *d, char *buf, size_t n);

/* resmgr.c: attaches /dev/qcel/N and serves clients; returns only on error. */
int qcel_resmgr_run(struct qcel_server *s, const char *path);

#endif
