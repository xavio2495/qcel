#include "../../confine/plan.h"
#include <string.h>

/* Input: device facts (BARs and vectors, as a hostile device could report them) followed by the
   manifest's BAR list and MSI range. An accepted plan must never grant memory outside a listed BAR
   or an interrupt outside the listed vectors, and its secpol text must render into a bounded buffer. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    qcel_manifest m;
    qcel_pci_facts f;
    qcel_plan p;
    char out[2048];

    if (size < sizeof f + 9) return 0;
    memset(&m, 0, sizeof m);
    memcpy(&f, data, sizeof f);
    data += sizeof f;
    m.n_bars = (uint8_t)(data[0] % (QCEL_MF_MAX_BARS + 1));
    for (unsigned i = 0; i < QCEL_MF_MAX_BARS; i++) m.bars[i] = data[1 + i];
    m.irq_first = data[7] % 32;
    m.irq_count = data[8] % 33;
    strcpy(m.secpol_type, "qcel_drv_t");
    strcpy(m.path, "/dev/qcel/0");

    if (qcel_confine_plan(&m, &f, &p) != QCEL_PLAN_OK) return 0;
    for (unsigned i = 0; i < p.n; i++) {
        const qcel_ability_op *o = &p.op[i];
        if (o->kind == QCEL_AB_MEM_PHYS) {
            int found = 0;
            for (unsigned k = 0; k < m.n_bars; k++) {
                unsigned b = m.bars[k];
                if (b < QCEL_MF_MAX_BARS && o->start == f.bar[b].base && o->end - o->start == f.bar[b].size - 1) found = 1;
            }
            if (o->start == f.ecam_base + (((uint64_t)f.bus << 20) | ((uint64_t)f.dev << 15)) && o->end - o->start == 8 * 4096 - 1)
                found = 1;
            if (!found || o->end < o->start) __builtin_trap();
        } else if (o->kind == QCEL_AB_INTERRUPT) {
            int found_s = 0, found_e = 0;
            for (unsigned k = m.irq_first; k < (unsigned)m.irq_first + m.irq_count && k < QCEL_PLAN_MAX_IRQ; k++) {
                if (f.irq[k] >= 0 && (uint64_t)f.irq[k] == o->start) found_s = 1;
                if (f.irq[k] >= 0 && (uint64_t)f.irq[k] == o->end) found_e = 1;
            }
            if (!found_s || !found_e || o->end < o->start || o->end - o->start >= m.irq_count) __builtin_trap();
        }
    }
    if (qcel_secpol_render(&m, &p, out, sizeof out) < 0) __builtin_trap();
    return 0;
}
