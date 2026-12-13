#include "../../core/rpc_proto.h"
#include <stdlib.h>
#include <string.h>

/* Whatever arrives, the parsers either refuse it or hand back pointers inside it that add up to the whole payload. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    qcel_rpc_job j;
    const uint8_t *in, *wt, *d;
    uint32_t id, ol;
    uint16_t st, t;
    uint32_t len;
    uint64_t seq;
    uint8_t out[QCEL_RPC_HDR], meta[QCEL_RPC_JOB_META];

    if (size >= QCEL_RPC_HDR && qcel_rpc_hdr_parse(data, &t, &len, &seq) == 0) {
        qcel_rpc_hdr_pack(out, t, len, seq);
        if (memcmp(out, data, QCEL_RPC_HDR) != 0 && (data[4] | data[5]) == 0) { /* version bytes were checked, the rest must round-trip */ abort(); }
    }
    if (qcel_rpc_job_parse(data, size, &j, &in, &wt) == 0) {
        if (in != data + QCEL_RPC_JOB_META || wt != in + j.job.in_len || wt + j.job.wt_len != data + size) abort();
        if (qcel_rpc_job_pack(&j, meta, sizeof meta) != QCEL_RPC_JOB_META || memcmp(meta, data, QCEL_RPC_JOB_META) != 0) abort();
    }
    if (qcel_rpc_result_parse(data, size, &id, &st, &ol, &d) == 0) {
        if (d != data + QCEL_RPC_RES_META || d + ol != data + size) abort();
    }
    return 0;
}
