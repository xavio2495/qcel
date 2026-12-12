#include "../../modes/serial.h"
#include <stdlib.h>
#include <string.h>

/* Any bytes, fed in two pieces at a position taken from the first byte, give the same events as one piece. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    qcel_ser a, b;
    qcel_ser_event ea[QCEL_SER_BURST], eb[QCEL_SER_BURST];
    unsigned na, nb, i;
    size_t cut;

    if (size < 1) return 0;
    cut = data[0] % (size);
    qcel_ser_init(&a); qcel_ser_init(&b);
    na = qcel_ser_feed(&a, data + 1, size - 1, ea, QCEL_SER_BURST);
    nb = qcel_ser_feed(&b, data + 1, cut < size - 1 ? cut : size - 1, eb, QCEL_SER_BURST);
    nb += qcel_ser_feed(&b, data + 1 + (cut < size - 1 ? cut : size - 1), size - 1 - (cut < size - 1 ? cut : size - 1), eb + nb, QCEL_SER_BURST - nb);
    if (na != nb || a.n_bad != b.n_bad || a.len >= QCEL_SER_LINE) abort();
    for (i = 0; i < na; i++) if (ea[i].kind != eb[i].kind || strcmp(ea[i].arg, eb[i].arg)) abort();
    return 0;
}
