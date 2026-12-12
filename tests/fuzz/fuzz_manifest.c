#include "../../confine/manifest.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    qcel_manifest m;
    unsigned line = 0;
    int rc = qcel_manifest_parse((const char *)data, size, &m, &line);
    if (rc == QCEL_MF_OK && (m.n_bars == 0 || m.irq_count == 0 || m.dma_window == 0)) __builtin_trap();
    return 0;
}
