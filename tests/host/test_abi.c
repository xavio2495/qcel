#include "../../lib/include/qcel/qcel.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

int main(void)
{
    const uint32_t cmds[] = { DCMD_QCEL_VERSION, DCMD_QCEL_CAPS, DCMD_QCEL_IMPORT, DCMD_QCEL_RELEASE,
                              DCMD_QCEL_SUBMIT, DCMD_QCEL_WAIT, DCMD_QCEL_POLL, DCMD_QCEL_CANCEL, DCMD_QCEL_STATS };
    unsigned i, j, n = sizeof cmds / sizeof cmds[0];
    for (i = 0; i < n; i++) for (j = i + 1; j < n; j++) CHECK(cmds[i] != cmds[j]);
    CHECK(QCEL_E_OK == 0 && QCEL_E_RESET != QCEL_E_BADDESC);
    printf("abi: ok (%u devctl numbers distinct, struct sizes asserted at compile time)\n", n);
    return 0;
}
