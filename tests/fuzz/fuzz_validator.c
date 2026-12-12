#include "../../core/validator.h"
#include <string.h>

/* Input layout: ctx, cap, one qcel_subreq, then 16-byte buffer table entries. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    qcel_bufs t;
    qcel_subreq s;
    qcel_cost_params p = { 4, 8, 100, 1000, 2, 0, 0, 0 };
    uint64_t ctx;
    uint64_t est, cap;
    size_t off;
    int rc;

    if (size < 16 + sizeof s) return 0;
    memcpy(&ctx, data, 8);
    memcpy(&cap, data + 8, 8);
    memcpy(&s, data + 16, sizeof s);
    qcel_bufs_init(&t);
    for (off = 16 + sizeof s; off + 16 <= size; off += 16) {
        uint32_t id;
        uint64_t c;
        uint64_t sz;
        memcpy(&id, data + off, 4);
        memcpy(&c, data + off + 4, 4); c &= 0xffffffffu;
        memcpy(&sz, data + off + 8, 8);
        (void)qcel_bufs_add(&t, id, c, sz);
    }
    est = 0;
    rc = qcel_validate_submit(&t, ctx, &s, &p, cap, &est);
    if (rc == QCEL_OK && est > cap) __builtin_trap();
    return 0;
}
