#include "../../confine/stamp.h"
#include <stdlib.h>
#include <string.h>

/* Whatever bytes come in as a stored stamp: the checker never crashes, and accepts only a stamp byte-identical to the live one. */
static char live[QCEL_STAMP_MAX + 1];
static int ready;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    int rc;

    if (!ready) {
        qcel_manifest m;
        qcel_plan p;
        qcel_pci_facts f;
        static const char mf[] = "[device]\npci = \"1234:11e8\"\nbars = [0]\nirq = \"msi:0-0\"\npath = \"/dev/edu0\"\n[dma]\npool = \"/memory/below4G\"\n"
                                 "window = \"4K\"\nconfine = \"open-contexts\"\n[security]\nsecpol_type = \"edu_drv_t\"\n";
        unsigned line;

        if (qcel_manifest_parse(mf, sizeof mf - 1, &m, &line)) abort();
        memset(&f, 0, sizeof f);
        f.bar[0].base = 0xfea00000u; f.bar[0].size = 0x100000; f.irq[0] = 258; f.n_irq = 1; f.ecam_base = 0xb0000000u; f.dev = 3;
        if (qcel_confine_plan(&m, &f, &p) || qcel_stamp_render(&m, &p, live, sizeof live) < 0) abort();
        ready = 1;
    }
    rc = qcel_stamp_check((const char *)data, size, live);
    if (rc == QCEL_STAMP_OK && (size != strlen(live) || memcmp(data, live, size) != 0)) abort();
    return 0;
}
