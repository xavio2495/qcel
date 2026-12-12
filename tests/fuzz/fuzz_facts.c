#include "../../confine/facts.h"

/* Whatever the bytes, an accepted facts file stays within the declared limits. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    qcel_pci_facts f;
    unsigned line;
    if (qcel_facts_parse((const char *)data, size, &f, &line) == QCEL_FACTS_OK) {
        if (f.n_irq > QCEL_PLAN_MAX_IRQ) __builtin_trap();
        for (unsigned i = 0; i < QCEL_MF_MAX_BARS; i++)
            if ((f.bar[i].base == 0) != (f.bar[i].size == 0)) __builtin_trap();
        for (unsigned i = 0; i < QCEL_PLAN_MAX_IRQ; i++)
            if (f.irq[i] < -1) __builtin_trap();
    }
    return 0;
}
