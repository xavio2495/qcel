#include "../../core/signed_profiles.h"
#include <stdlib.h>
#include <string.h>

/* Anything accepted must round-trip: formatting its parts gives back exactly the bytes that were parsed. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *body;
    size_t bl, n;
    uint64_t v;
    uint8_t sig[QCEL_SP_SIG_LEN];
    static char out[QCEL_SP_MAX_FILE + 64];

    if (qcel_sp_parse((const char *)data, size, &body, &bl, &v, sig) != QCEL_SP_OK) return 0;
    n = qcel_sp_format(body, bl, v, sig, out, sizeof out);
    if (n != size || memcmp(out, data, size) != 0) abort();
    return 0;
}
