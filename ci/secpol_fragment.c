/*
 * Host helper for ci/target-secure.sh: renders the qcel_drv_t policy fragment with the confinement
 * planner from device facts observed on the target. Superseded by `qcel-confine --secpol` once that exists.
 *   secpol_fragment BAR0 BAR0_LEN IRQ0 IRQ1 IRQ2 ECAM_BASE BUS DEV IST_PRIORITY
 */
#include "../confine/plan.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int num(const char *s, uint64_t max, uint64_t *v)
{
    char *end;
    errno = 0;
    *v = strtoull(s, &end, 0);
    return errno == 0 && end != s && *end == 0 && *v <= max;
}

int main(int argc, char **argv)
{
    static const char *mf =
        "[device]\npci = \"1234:11f0\"\nbars = [0]\nirq = \"msi:0-2\"\npath = \"/dev/qcel/0\"\n"
        "[dma]\npool = \"/memory/below4G\"\nwindow = \"64M\"\nconfine = \"open-contexts\"\n"
        "[accel]\nmax_job_cycles = 2000000\nqueue_depth = 4\nist_priority = 200\n"
        "[security]\nsecpol_type = \"qcel_drv_t\"\n";
    uint64_t v[9];
    qcel_manifest m;
    qcel_pci_facts f;
    qcel_plan p;
    char out[4096];
    unsigned line = 0;
    static const uint64_t max[9] = { UINT64_MAX, UINT64_MAX, 0x7fffffff, 0x7fffffff, 0x7fffffff, UINT64_MAX, 255, 31, 255 };

    if (argc != 10) { fprintf(stderr, "usage: secpol_fragment BAR0 LEN IRQ0 IRQ1 IRQ2 ECAM BUS DEV IST\n"); return 2; }
    for (int i = 0; i < 9; i++)
        if (!num(argv[i + 1], max[i], &v[i])) { fprintf(stderr, "bad argument %d: %s\n", i + 1, argv[i + 1]); return 2; }
    if (qcel_manifest_parse(mf, strlen(mf), &m, &line)) { fprintf(stderr, "manifest\n"); return 1; }
    m.ist_priority = (uint32_t)v[8];
    memset(&f, 0, sizeof f);
    f.bar[0].base = v[0]; f.bar[0].size = v[1];
    f.irq[0] = (int32_t)v[2]; f.irq[1] = (int32_t)v[3]; f.irq[2] = (int32_t)v[4]; f.n_irq = 3;
    f.ecam_base = v[5]; f.bus = (uint8_t)v[6]; f.dev = (uint8_t)v[7];
    if (qcel_confine_plan(&m, &f, &p)) { fprintf(stderr, "plan refused these facts\n"); return 1; }
    if (qcel_secpol_render(&m, &p, out, sizeof out) < 0) return 1;
    fputs(out, stdout);
    return 0;
}
