#ifndef QCEL_RPCDEV_CLIENT_H
#define QCEL_RPCDEV_CLIENT_H

/* DEV ONLY. The plug-in's side of the rpc link, free of QNX and of the server so a host test can drive it against a hostile
   host process. It keeps its own table of jobs in flight and validates every result against it, the way the server validates a
   device completion: a result that names a job that is not in flight, repeats one, carries a different amount of data than the
   job's output length, or carries a status the host process may not claim, is a protocol violation and the link must be dropped. */

#include "link.h"

#define QCEL_RPC_MAX_INFLIGHT 64

typedef struct {
    rpc_link link;
    struct { uint32_t job_id, out_len; uint8_t used; } fl[QCEL_RPC_MAX_INFLIGHT];
    unsigned n;
} rpc_client;

/* Connects, authenticates. 0 or a negative errno (see rpc_link_connect). */
int rpc_client_open(rpc_client *c, const char *ip, unsigned port, const uint8_t key[32], int timeout_ms);
void rpc_client_close(rpc_client *c);

/* Sends a job (the caller's in and wt bytes are copied into the frame) and records it in flight. -EBUSY when the table is full,
   -EEXIST for a job id already in flight, -EINVAL for a job the codec cannot express. */
int rpc_client_submit(rpc_client *c, const qcel_rpc_job *j, const uint8_t *in, const uint8_t *wt, int timeout_ms);

/* Waits up to timeout_ms for one result. 0: *job_id, *status (0 OK, 1 BADDESC), and for OK the data (out_len bytes, valid until
   the next call). -EAGAIN: nothing arrived. -EPROTO or another negative errno: the link is no longer to be trusted. */
int rpc_client_recv(rpc_client *c, int timeout_ms, uint32_t *job_id, uint16_t *status, const uint8_t **data, uint32_t *len);

/* The two halves of rpc_client_recv, for a caller that receives on one thread and keeps the in-flight table under its own lock:
   recv_frame touches only the link's receive side; match (and submit) touch the table, so the caller serialises those two. */
int rpc_client_recv_frame(rpc_client *c, int timeout_ms, const uint8_t **p, uint32_t *n);
int rpc_client_match(rpc_client *c, const uint8_t *p, uint32_t n, uint32_t *job_id, uint16_t *status, const uint8_t **data, uint32_t *len);

#endif
