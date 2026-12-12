#ifndef QCEL_HW_H
#define QCEL_HW_H

#include <stddef.h>
#include <stdint.h>
#include <pci/pci.h>

#define QCEL_MAX_VECTORS 8

/* What the PCI layer hands to the rest of the server. */
struct qcel_hw {
    pci_bdf_t bdf;
    pci_devhdl_t hdl;
    volatile uint8_t *bar0;
    uint32_t bar0_len;
    uint64_t bar0_phys;
    int nvec;
    int irq[QCEL_MAX_VECTORS];
};

/* Logging: slog2 plus stderr. One line per fact; no timing figures. */
void qcel_log_init(void);
void qcel_log(int severity, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* pci.c */
/* bdf: a fixed device, or PCI_BDF_NONE to take instance idx of vid:did. */
int qcel_pci_open(struct qcel_hw *hw, pci_bdf_t bdf, uint16_t vid, uint16_t did, unsigned idx, unsigned want_vectors);
void qcel_pci_close(struct qcel_hw *hw);

/* irq.c: one interrupt-service thread per vector */
typedef void (*qcel_irq_fn)(void *arg, int vector_index);
int qcel_irq_start(int irq, int vector_index, int priority, qcel_irq_fn fn, void *arg);

/* dma.c: physically contiguous, uncached memory for rings and tables */
struct qcel_dmabuf { void *va; uint64_t bus; size_t len; };
/* mask_bits: address bits the device can drive; memory above that is refused. */
int qcel_dma_alloc(const char *pool, size_t len, unsigned mask_bits, struct qcel_dmabuf *out);

#endif
