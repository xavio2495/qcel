#ifndef QCEL_CORE_RPC_PROTO_H
#define QCEL_CORE_RPC_PROTO_H

#include <stddef.h>
#include <stdint.h>
#include "cost.h"

/* Frames of the dev-only rpc-accel link between the server's plug-in and the host process. The link is treated as hostile:
   every field is range-checked before it is used, and nothing here trusts a length it has not compared with a fixed cap.
   This file is the wire format only (no crypto, no I/O); authentication is in rpcdev/link.c.

   Frame:  header 20 bytes | payload (header.len bytes) | tag 32 bytes (HMAC-SHA256 over header and payload, direction keyed)
   Header (little-endian): magic u32 "QRPC", version u16, type u16, len u32, seq u64 (counts frames per direction from 0).
   Types:  HELLO 1 (host process: 16-byte nonce), AUTH 2 (plug-in: 16-byte nonce, 32-byte proof), READY 3 (host: 32-byte proof),
           JOB 0x10 (plug-in), RESULT 0x11 (host).
   JOB payload:    job_id u32 (never 0), op u16, flags u16 (0), d[6] u32, in_len u32, wt_len u32, out_len u32, then in, wt bytes.
   RESULT payload: job_id u32, status u16 (0 OK or 1 BADDESC), reserved u16 (0), out_len u32, then out bytes. */

#define QCEL_RPC_MAGIC 0x43505251u
#define QCEL_RPC_VERSION 1u
#define QCEL_RPC_HDR 20u
#define QCEL_RPC_TAG 32u
#define QCEL_RPC_NONCE 16u
#define QCEL_RPC_JOB_META 44u
#define QCEL_RPC_RES_META 12u
#define QCEL_RPC_MAX_TENSOR (4u << 20)                                   /* the server's buffer cap */
#define QCEL_RPC_MAX_PAYLOAD (QCEL_RPC_JOB_META + 2u * QCEL_RPC_MAX_TENSOR)

/* The device limits the plug-in publishes and the host process enforces, the same as simnpu's: they bound the CPU a job can take. */
#define QCEL_RPC_DEV_MAX_TENSOR (1u << 20)
#define QCEL_RPC_DEV_MAX_DIM 4096u
#define QCEL_RPC_DEV_MAX_MACS (1ull << 25)

enum { QCEL_RPC_HELLO = 1, QCEL_RPC_AUTH = 2, QCEL_RPC_READY = 3, QCEL_RPC_JOB = 0x10, QCEL_RPC_RESULT = 0x11 };

enum { QCEL_RPC_OK = 0, QCEL_RPC_E_FRAME = -1, QCEL_RPC_E_SHAPE = -2, QCEL_RPC_E_RANGE = -3 };

void qcel_rpc_hdr_pack(uint8_t out[QCEL_RPC_HDR], uint16_t type, uint32_t len, uint64_t seq);
/* 0, or QCEL_RPC_E_FRAME for a wrong magic or version, an unknown type, or a length over QCEL_RPC_MAX_PAYLOAD. */
int qcel_rpc_hdr_parse(const uint8_t in[QCEL_RPC_HDR], uint16_t *type, uint32_t *len, uint64_t *seq);

typedef struct { uint32_t job_id; qcel_job job; } qcel_rpc_job;

/* Writes the 44-byte JOB meta; 0 if cap is too small or the job id is 0. */
size_t qcel_rpc_job_pack(const qcel_rpc_job *j, uint8_t *out, size_t cap);
/* Parses and checks a whole JOB payload (meta, then in and wt bytes): job id non-zero, flags zero, known op, each length at
   most QCEL_RPC_MAX_TENSOR, payload length exactly meta + in_len + wt_len. *in and *wt point into p. QCEL_RPC_E_SHAPE otherwise. */
int qcel_rpc_job_parse(const uint8_t *p, size_t n, qcel_rpc_job *out, const uint8_t **in, const uint8_t **wt);

size_t qcel_rpc_result_pack(uint32_t job_id, uint16_t status, uint32_t out_len, uint8_t *out, size_t cap);
/* Parses and checks a whole RESULT payload: reserved zero, status 0 or 1, a failure carries no data, payload length exactly
   meta + out_len, out_len at most QCEL_RPC_MAX_TENSOR. *data points into p. The caller still compares job id and out_len with
   the job it has in flight. */
int qcel_rpc_result_parse(const uint8_t *p, size_t n, uint32_t *job_id, uint16_t *status, uint32_t *out_len, const uint8_t **data);

#endif
