#ifndef CORRAL_H
#define CORRAL_H

/*
 * Corral: what a confined PCI driver needs from the system, with no knowledge of any one device or any one project. A driver
 * started by qcel-confine (confine/qnx/main.c) holds only the abilities its manifest derives: its device's registers, its
 * interrupt vectors, its path. This library is the code every such driver runs after it starts:
 *   - finds its PCI function, takes it exclusively, maps BAR0, enables bus mastering and MSI;
 *   - serves an interrupt vector from its own thread;
 *   - allocates physically contiguous, uncached memory for the device to DMA to and from;
 *   - logs to slog2 and stderr;
 *   - (window) puts the device behind an IOMMU window that maps only what the driver names, and reports every DMA the IOMMU blocks.
 * Interfaces are plain C with no policy in them. Every register read from the device, and everything that comes back from the
 * system, is treated as untrusted by the caller.
 */

#include <stddef.h>
#include <stdint.h>
#include <pci/pci.h>

#define CORRAL_MAX_VECTORS 8

/* What the PCI layer hands to the driver. */
struct corral_hw {
    pci_bdf_t bdf;
    pci_devhdl_t hdl;
    volatile uint8_t *bar0;
    uint32_t bar0_len;
    uint64_t bar0_phys;
    int nvec;
    int irq[CORRAL_MAX_VECTORS];
};

/* Logging: slog2 plus stderr, one line per fact. set and buffer name the slog2 buffer; prefix starts every stderr line. */
void corral_log_init(const char *set, const char *buffer, const char *prefix);
void corral_log(int severity, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void corral_vlog(int severity, const char *fmt, __builtin_va_list ap);

/* corral_pci.c. bdf: a fixed device, or PCI_BDF_NONE to take instance idx of vid:did. The device found must be vid:did.
   BAR0 must be memory-mapped and between 4 KiB and 16 MiB. want_vectors MSI vectors are enabled (the device must offer them). */
int corral_pci_open(struct corral_hw *hw, pci_bdf_t bdf, uint16_t vid, uint16_t did, unsigned idx, unsigned want_vectors);
void corral_pci_close(struct corral_hw *hw);

/* corral_irq.c: one interrupt-service thread per vector, at the given priority */
typedef void (*corral_irq_fn)(void *arg, int vector_index);
int corral_irq_start(int irq, int vector_index, int priority, corral_irq_fn fn, void *arg);

/* corral_dma.c: physically contiguous, uncached memory. pool names a typed-memory pool (NULL or unavailable: anonymous
   contiguous memory). mask_bits: address bits the device can drive; memory above that is refused. */
struct corral_dmabuf { void *va; uint64_t bus; size_t len; };
int corral_dma_alloc(const char *pool, size_t len, unsigned mask_bits, struct corral_dmabuf *out);

/* corral_window.c: an IOMMU window for one PCI function, through smmuman. Mappings go in BEFORE the device is attached (the IOMMU
   builds the device's context from the mappings it has: with none it would leave the device unrestricted while reporting
   success). Every DMA the IOMMU blocks is counted and logged; the report channel re-arms itself. */
#define CORRAL_DMA_R 1u
#define CORRAL_DMA_W 2u
struct corral_window;
/* Creates the window and starts the fault watcher. 0 or a negative errno. */
int corral_window_open(struct corral_window **w);
/* Maps [phys, phys+len) for the device with CORRAL_DMA_R and/or CORRAL_DMA_W at the same bus address (identity). Before attach. */
int corral_window_map(struct corral_window *w, uint64_t phys, uint64_t len, unsigned dir);
/* Puts the PCI function behind the window: from now on it can reach what was mapped and nothing else. */
int corral_window_attach(struct corral_window *w, pci_bdf_t bdf);
/* Blocked DMAs reported so far, and the bus address of the last one. */
uint64_t corral_window_faults(struct corral_window *w, uint64_t *last_addr);
void corral_window_close(struct corral_window *w);

#endif
