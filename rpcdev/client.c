#define _POSIX_C_SOURCE 200809L
#include "client.h"
#include <errno.h>
#include <string.h>

int rpc_client_open(rpc_client *c, const char *ip, unsigned port, const uint8_t key[32], int timeout_ms)
{
    int fd, rc;
    memset(c, 0, sizeof *c);
    c->link.fd = -1;
    fd = rpc_tcp_connect(ip, port, timeout_ms);
    if (fd < 0) return fd;
    rpc_link_init(&c->link, fd, key);
    rc = rpc_link_connect(&c->link, timeout_ms);
    if (rc) rpc_link_close(&c->link);
    return rc;
}

void rpc_client_close(rpc_client *c) { rpc_link_close(&c->link); c->n = 0; memset(c->fl, 0, sizeof c->fl); }

int rpc_client_submit(rpc_client *c, const qcel_rpc_job *j, const uint8_t *in, const uint8_t *wt, int timeout_ms)
{
    uint8_t meta[QCEL_RPC_JOB_META];
    unsigned i, slot = QCEL_RPC_MAX_INFLIGHT;
    int rc;
    if (!j || j->job_id == 0 || j->job.in_len > QCEL_RPC_MAX_TENSOR || j->job.wt_len > QCEL_RPC_MAX_TENSOR || j->job.out_len > QCEL_RPC_MAX_TENSOR) return -EINVAL;
    for (i = 0; i < QCEL_RPC_MAX_INFLIGHT; i++) {
        if (c->fl[i].used && c->fl[i].job_id == j->job_id) return -EEXIST;
        if (!c->fl[i].used && slot == QCEL_RPC_MAX_INFLIGHT) slot = i;
    }
    if (slot == QCEL_RPC_MAX_INFLIGHT) return -EBUSY;
    if (qcel_rpc_job_pack(j, meta, sizeof meta) != QCEL_RPC_JOB_META) return -EINVAL;
    rc = rpc_link_send3(&c->link, QCEL_RPC_JOB, meta, sizeof meta, in, j->job.in_len, wt, j->job.wt_len, timeout_ms);
    if (rc) return rc;
    c->fl[slot].used = 1; c->fl[slot].job_id = j->job_id; c->fl[slot].out_len = j->job.out_len;
    c->n++;
    return 0;
}

int rpc_client_recv_frame(rpc_client *c, int timeout_ms, const uint8_t **p, uint32_t *n)
{
    int rc = rpc_link_recv(&c->link, QCEL_RPC_RESULT, QCEL_RPC_RES_META + QCEL_RPC_MAX_TENSOR, p, n, timeout_ms);
    return rc == -EBADMSG ? -EPROTO : rc;
}

int rpc_client_match(rpc_client *c, const uint8_t *p, uint32_t n, uint32_t *job_id, uint16_t *status, const uint8_t **data, uint32_t *len)
{
    uint32_t id, ol;
    uint16_t st;
    unsigned i;
    if (qcel_rpc_result_parse(p, n, &id, &st, &ol, data) != 0) return -EPROTO;
    for (i = 0; i < QCEL_RPC_MAX_INFLIGHT; i++)
        if (c->fl[i].used && c->fl[i].job_id == id) break;
    if (i == QCEL_RPC_MAX_INFLIGHT) return -EPROTO;                      /* not in flight: unknown, or answered already */
    if (st == QCEL_RPC_OK && ol != c->fl[i].out_len) return -EPROTO;     /* the amount of data must be what the job asked for */
    c->fl[i].used = 0; c->n--;
    *job_id = id; *status = st; *len = ol;
    return 0;
}

int rpc_client_recv(rpc_client *c, int timeout_ms, uint32_t *job_id, uint16_t *status, const uint8_t **data, uint32_t *len)
{
    const uint8_t *p;
    uint32_t n;
    int rc = rpc_client_recv_frame(c, timeout_ms, &p, &n);
    return rc ? rc : rpc_client_match(c, p, n, job_id, status, data, len);
}
