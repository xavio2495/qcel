#include "../../core/qcel_devctl.h"
#include <stdlib.h>
#include <string.h>

/* Input: dcmd(4) claimed(2) room(2) hooks(1), then the payload bytes actually "received". */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct qcel_devctl_in in;
    struct qcel_devctl_out out;
    uint16_t claimed, room;
    uint8_t *copy;
    size_t n;
    int rc;

    if (size < 9) return 0;
    memcpy(&in.dcmd, data, 4); memcpy(&claimed, data + 4, 2); memcpy(&room, data + 6, 2);
    in.claimed = claimed; in.room = room; in.test_hooks = data[8] & 1;
    n = size - 9;
    copy = malloc(n ? n : 1); /* exact size: a read past `received` is a sanitizer hit */
    if (!copy) return 0;
    memcpy(copy, data + 9, n);
    in.received = n;
    rc = qcel_devctl_decode(&in, copy, &out);
    if (rc == 0 && (out.size > in.room || (out.reads && n < out.size))) __builtin_trap();
    free(copy);
    return 0;
}
