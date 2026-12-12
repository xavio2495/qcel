#include "../../core/validator.h"
#include <string.h>

/* Input layout: ctx, cap, one qcel_submit, then 16-byte buffer table entries. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    qcel_bufs t;
    qcel_submit s;
    qcel_cost_params p = { 4, 8, 100, 1000, 2, 0, 0, 0 };
    uint32_t ctx;
    uint64_t est, cap;
    size_t off;
    int rc;

    if (size < 12 + sizeof s) return 0;
    memcpy(&ctx, data, 4);
    memcpy(&cap, data + 4, 8);
    memcpy(&s, data + 12, sizeof s);
    qcel_bufs_init(&t);
    for (off = 12 + sizeof s; off + 16 <= size; off += 16) {
        uint32_t id, c;
        uint64_t sz;
        memcpy(&id, data + off, 4);
        memcpy(&c, data + off + 4, 4);
        memcpy(&sz, data + off + 8, 8);
        (void)qcel_bufs_add(&t, id, c, sz);
    }
    est = 0;
    rc = qcel_validate_submit(&t, ctx, &s, &p, cap, &est);
    if (rc == QCEL_OK && est > cap) __builtin_trap();
    return 0;
}
