/*
 * pci_hw-qcel_ecam: a generic PCIe ECAM hardware module for the QNX PCI server (aarch64), written only against the published
 * pci/hw_lib.h interface and the helper library libpci_hw_common that the SDP ships.
 *
 * It describes what the platform cannot: where the ECAM is (the [ecam] section of the hardware configuration file, or the
 * QCEL_PCI_ECAM variable), and which PCI memory and I/O windows exist (QCEL_PCI_MEM / QCEL_PCI_IO, each "base:size[,base:size]").
 * Nothing is guessed: with no ECAM the module refuses to load. Message based interrupts are not offered, because the platform
 * startup supplies neither an ITS nor MSI vectors; pin based interrupts come from the [interrupts] section of the configuration file.
 *
 * Configuration space is hostile input: every offset and size is bounds-checked, the capability list is the server's to walk
 * and this module only moves bytes, and nothing here follows a pointer found in a device.
 */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <pthread.h>

#include <pci/pci.h>
#include <pci/hw_lib.h>
#include <pci/hw_cfg.h>
#include <pci/hw_seg.h>

#define ECAM_BUS_SPAN  (1u << 20)   /* one bus: 32 devices x 8 functions x 4 KiB */
#define CFG_SIZE       4096u
#define MAX_WINDOWS    8

/* What the server learns at start-up and every client needs to read config space: kept in the module area of the shared page. */
typedef struct {
    uint32_t magic;
    uint32_t nbus;           /* buses covered by the ECAM */
    uint64_t ecam_base;
    uint64_t io_cpu_base;    /* CPU address of PCI I/O address 0 (port I/O is memory mapped here) */
    uint64_t io_size;        /* size of the I/O window; 0 when there is none */
} qcel_shm_t;
#define QCEL_SHM_MAGIC 0x45434d31u   /* "ECM1" */

_Static_assert(sizeof(qcel_shm_t) <= 4096 - offsetof(hw_shm_t, last), "the module area of the shared page is too small");

static qcel_shm_t *shm_area(void)
{
    hw_shm_t *s = get_hw_shm();
    return s ? (qcel_shm_t *)(void *)s->last : NULL;
}

static pthread_mutex_t map_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile uint8_t *bus_map[PCI_MAX_BUSES];

/* ---- parsing of the two window variables: "base:size[,base:size]", every number checked ---- */

static int parse_u64(const char **p, uint64_t *v)
{
    char *end;
    unsigned long long x;
    errno = 0;
    if (**p < '0' || **p > '9') return -1;
    x = strtoull(*p, &end, 0);
    if (errno || end == *p) return -1;
    *v = x; *p = end;
    return 0;
}

typedef struct { uint64_t base, size; } window_t;

static int overlaps(const window_t *a, const window_t *b)
{
    return a->base < b->base + b->size && b->base < a->base + a->size;
}

/* Parses "base:size[,base:size]" into at most MAX_WINDOWS windows. Zero sizes, sums that wrap and a trailing junk are refused. */
static int parse_windows(const char *spec, window_t *w, int *n)
{
    while (spec && *spec) {
        uint64_t base, size;
        if (*n >= MAX_WINDOWS || parse_u64(&spec, &base) || *spec++ != ':' || parse_u64(&spec, &size)) return -1;
        if (!size || base + size < base) return -1;
        w[*n].base = base; w[*n].size = size; (*n)++;
        if (*spec == ',') spec++; else if (*spec) return -1;
    }
    return 0;
}

/* Memory windows are PCI addresses equal to CPU addresses; the I/O window is PCI addresses 0..size-1 at a CPU base. Nothing may
   overlap anything else, nor the ECAM. */
static int add_windows(const window_t *w, int n, pci_asType_e type, uint64_t pci_base)
{
    int i;
    for (i = 0; i < n; i++) {
        _pci_asmap_t m;
        memset(&m, 0, sizeof m);
        m.ba.addr = pci_base + (type == pci_asType_e_IO ? 0 : w[i].base);
        m.ba.size = w[i].size; m.ba.type = type;
        m.ba.attr = (type == pci_asType_e_MEM ? pci_asAttr_e_ALIGN_MEM_MIN : pci_asAttr_e_ALIGN_IO_MIN) |
                    (m.ba.addr + m.ba.size > (1ull << 32) ? pci_asAttr_e_64BIT : pci_asAttr_e_32BIT);
        m.ba.bar_num = -1;
        if (rsrcdb_as_add(&m, 0, rsrcdb_pool_id_DEFAULT) != PCI_ERR_OK) return -1;
    }
    return 0;
}

/* ---- configuration space access ---- */

static volatile uint8_t *bus_base(uint32_t bus, bool_t may_map)
{
    qcel_shm_t *q = shm_area();
    volatile uint8_t *p;
    if (!q || q->magic != QCEL_SHM_MAGIC || bus >= q->nbus || bus >= PCI_MAX_BUSES) return NULL;
    p = bus_map[bus];
    if (p || !may_map) return p;
    pthread_mutex_lock(&map_lock);
    if (!bus_map[bus]) {
        void *m = mmap_device_memory(NULL, ECAM_BUS_SPAN, PROT_READ | PROT_WRITE | PROT_NOCACHE, 0, q->ecam_base + (uint64_t)bus * ECAM_BUS_SPAN);
        if (m != MAP_FAILED) bus_map[bus] = m;
    }
    p = bus_map[bus];
    pthread_mutex_unlock(&map_lock);
    return p;
}

static pci_err_t cfg_access(const pci_bdf_t bdf, const uint32_t offset, const uint32_t size, uint8_t *buf, const _pci_accessAttr_e attr, int write)
{
    volatile uint8_t *b;
    uint32_t dev, fn, at, done = 0;

    if (!buf || size == 0 || offset >= CFG_SIZE || size > CFG_SIZE - offset) return PCI_ERR_EINVAL;
    if (bdf == PCI_BDF_NONE) return PCI_ERR_ENODEV;
    if (attr & _pci_accessAttr_e_CHECK) return PCI_ERR_OK;
    dev = PCI_DEV(bdf); fn = PCI_FUNC(bdf);
    b = bus_base(PCI_BUS(bdf), !(attr & _pci_accessAttr_e_ISR));   /* an ISR never maps */
    if (!b) return PCI_ERR_ENODEV;
    at = (dev << 15) | (fn << 12);   /* an ARI function (dev is 0, fn 8 bits) lands on the same layout */
    if (at >= ECAM_BUS_SPAN) return PCI_ERR_ENODEV;
    while (done < size) {
        uint32_t o = offset + done, left = size - done;
        volatile uint8_t *r = b + at + o;
        if ((o & 3) == 0 && left >= 4) {
            if (write) { uint32_t v; memcpy(&v, buf + done, 4); *(volatile uint32_t *)r = v; }
            else { uint32_t v = *(volatile uint32_t *)r; memcpy(buf + done, &v, 4); }
            done += 4;
        } else if ((o & 1) == 0 && left >= 2) {
            if (write) { uint16_t v; memcpy(&v, buf + done, 2); *(volatile uint16_t *)r = v; }
            else { uint16_t v = *(volatile uint16_t *)r; memcpy(buf + done, &v, 2); }
            done += 2;
        } else {
            if (write) *r = buf[done]; else buf[done] = *r;
            done += 1;
        }
    }
    return PCI_ERR_OK;
}

pci_err_t hw_rd(const pci_bdf_t bdf, const uint32_t offset, const uint32_t size, uint8_t * const buf, const _pci_accessAttr_e accessAttr)
{
    return cfg_access(bdf, offset, size, buf, accessAttr, 0);
}

pci_err_t hw_wr(const pci_bdf_t bdf, const uint32_t offset, const uint32_t size, uint8_t * const buf, const _pci_accessAttr_e accessAttr)
{
    return cfg_access(bdf, offset, size, buf, accessAttr, 1);
}

/* ---- interrupts: pin based only, from the [interrupts] section; no message based vectors exist on this platform ---- */

pci_err_t hw_alloc_irq(const pci_bdf_t bdf, const _pci_irqType_e irq_type, const _pci_irqAttr_e irq_attr, uint32_t * const nirq, _pci_irqmap_t * const irq_map)
{
    (void)irq_attr;
    if (!nirq || !irq_map || *nirq == 0) return PCI_ERR_EINVAL;
    if (irq_type != _pci_irqType_e_PIN) return PCI_ERR_IRQ_NOT_AVAIL;
    {
        pci_irq_t irq = extcfg_intpin_to_irq(bdf, '-');
        if (irq < 0) return PCI_ERR_IRQ_NOT_AVAIL;
        irq_map[0].irq = irq;
        irq_map[0].vector.pin.val = 0;
        *nirq = 1;
    }
    return PCI_ERR_OK;
}

pci_err_t hw_free_irq(const pci_bdf_t bdf, const _pci_irqType_e irq_type, const uint32_t nirq, _pci_irqmap_t * const irq_map)
{
    (void)bdf; (void)irq_type; (void)nirq; (void)irq_map;
    return PCI_ERR_OK;
}

/* ---- address space: windows live in the default pool ---- */

pci_err_t hw_alloc_as(const pci_bdf_t bdf, const pci_asType_e as_type, const pci_asAttr_e as_attr, const uint64_t as_size, _pci_asmap_t * const as_map)
{
    (void)bdf;
    if (!as_map || as_size == 0 || (as_type != pci_asType_e_MEM && as_type != pci_asType_e_IO)) return PCI_ERR_EINVAL;
    memset(&as_map->ba, 0, sizeof as_map->ba);
    as_map->ba.size = as_size; as_map->ba.type = as_type; as_map->ba.attr = as_attr; as_map->ba.bar_num = -1;
    return rsrcdb_as_resv(as_map, 0, rsrcdb_pool_id_DEFAULT);
}

pci_err_t hw_resv_as(const pci_bdf_t bdf, _pci_asmap_t * const as_map)
{
    (void)bdf;
    if (!as_map) return PCI_ERR_EINVAL;
    return rsrcdb_as_resv(as_map, 0, rsrcdb_pool_id_DEFAULT);
}

pci_err_t hw_free_as(const pci_bdf_t bdf, _pci_asmap_t * const as_map)
{
    (void)bdf;
    if (!as_map) return PCI_ERR_EINVAL;
    return rsrcdb_as_free(as_map, rsrcdb_pool_id_DEFAULT);
}

/* Memory: the CPU and PCI views are the same. I/O: PCI port addresses sit at a CPU base. */
pci_err_t hw_map_as(const pci_bdf_t bdf, const pci_ba_t * const as, pci_ba_t * const as_xlate)
{
    const qcel_shm_t *q = shm_area();
    (void)bdf;
    if (!as || !as_xlate || !q || q->magic != QCEL_SHM_MAGIC) return PCI_ERR_EINVAL;
    *as_xlate = *as;
    if (as->type == pci_asType_e_IO) {
        if (!q->io_size || as->addr >= q->io_size || as->size > q->io_size - as->addr) return PCI_ERR_ADDRESS_TRANSLATION;
        as_xlate->addr = q->io_cpu_base + as->addr;
    }
    return PCI_ERR_OK;
}

/* ---- module identity ---- */

bool_t mod_compat(version_typecheck_e check_type, pci_version_t version)
{
    (void)check_type;
    return version.major == PCI_MAJOR_VERSION;
}

const char *hw_get_mod_version(void)
{
    return "qcel_ecam 1.0 (generic PCIe ECAM, aarch64)";
}

const hwmod_api_t hwmod_access = {
    .struct_size = sizeof(hwmod_api_t),
    .mod_version = hw_mod_version,
    .mod_compat = mod_compat,
    .server_register = hw_server_register,
    .server_info_get = hw_server_info_get,
    .server_id_get = hw_server_id_get,
    .cfg_rd = hw_rd,
    .cfg_wr = hw_wr,
    .alloc_irq = hw_alloc_irq,
    .free_irq = hw_free_irq,
    .alloc_as = hw_alloc_as,
    .resv_as = hw_resv_as,
    .free_as = hw_free_as,
    .map_as = hw_map_as,
    .add_device_hold_off = hw_add_device_hold_off,
    .remove_device_hold_off = hw_remove_device_hold_off,
    .initiate_hold_off = hw_initiate_hold_off,
    .release_hold_off = hw_release_hold_off,
    .find_csd_assignment = extcfg_find_csd_assignment,
    .check_rbar_override = extcfg_check_rbar_override,
    .set_link_state = hw_set_link_state,
    .get_link_state = hw_get_link_state,
    .alloc_err_record_id = hw_alloc_err_record_id,
};

pci_err_t hwmod_init(volatile const hwmod_api_t **hw_p)
{
    qcel_shm_t *q;
    pci_err_t e;
    const bool_t server = (get_pci_runtime_flags() & pci_runtime_flags_e_SERVER) != 0;

    if (!hw_p) return PCI_ERR_EINVAL;
    if ((e = init_hw_shm()) != PCI_ERR_OK) return e;
    q = shm_area();
    if (!q) return PCI_ERR_ENOMEM;

    if (server) {
        const ecam_info_t *ei;
        const char *spec;
        uint64_t base = 0, size = 0;
        uint32_t nbus, i;
        struct seg_ctrl_info_s seg;

        force_load_hwcfg_file();
        ei = extcfg_get_ecam_info();
        if (ei && ei->base && ei->size) { base = ei->base; size = ei->size; }
        else if ((spec = pci_hw_getenv("QCEL_PCI_ECAM")) != NULL) {
            if (parse_u64(&spec, &base) || *spec++ != ':' || parse_u64(&spec, &size) || *spec) return PCI_ERR_EINVAL;
        }
        if (!base || !size || (base & (ECAM_BUS_SPAN - 1)) || (size & (ECAM_BUS_SPAN - 1)) || size > 256ull * ECAM_BUS_SPAN || base + size < base) {
            slog_error(0, "qcel_ecam: no valid ECAM ([ecam] section or QCEL_PCI_ECAM=base:size)");
            return PCI_ERR_EINVAL;
        }
        nbus = (uint32_t)(size / ECAM_BUS_SPAN);
        /* The windows come only from the platform description given to this module. The syspage's own regions are not used: they
           would offer everything that is not RAM (the interrupt controller, the UART, the ECAM) as space for BARs. */
        {
            window_t mem[MAX_WINDOWS], io[MAX_WINDOWS], ecam = { base, size };
            int nmem = 0, nio = 0, a, b;
            if ((spec = pci_hw_getenv("QCEL_PCI_MEM")) != NULL && parse_windows(spec, mem, &nmem)) { slog_error(0, "qcel_ecam: bad QCEL_PCI_MEM"); return PCI_ERR_EINVAL; }
            if ((spec = pci_hw_getenv("QCEL_PCI_IO")) != NULL && (parse_windows(spec, io, &nio) || nio > 1)) { slog_error(0, "qcel_ecam: bad QCEL_PCI_IO (one base:size)"); return PCI_ERR_EINVAL; }
            for (a = 0; a < nmem; a++) {
                if (overlaps(&mem[a], &ecam) || (nio && overlaps(&mem[a], &io[0]))) { slog_error(0, "qcel_ecam: a window overlaps the ECAM or the I/O window"); return PCI_ERR_EINVAL; }
                for (b = a + 1; b < nmem; b++)
                    if (overlaps(&mem[a], &mem[b])) { slog_error(0, "qcel_ecam: memory windows overlap"); return PCI_ERR_EINVAL; }
            }
            if (nio && (overlaps(&io[0], &ecam) || io[0].size > 0x10000)) { slog_error(0, "qcel_ecam: the I/O window overlaps the ECAM or exceeds 64 KiB"); return PCI_ERR_EINVAL; }
            if (add_windows(mem, nmem, pci_asType_e_MEM, 0) || add_windows(io, nio, pci_asType_e_IO, 0)) { slog_error(0, "qcel_ecam: a window could not be added"); return PCI_ERR_EINVAL; }
            q->io_cpu_base = nio ? io[0].base : 0; q->io_size = nio ? io[0].size : 0;
        }
        q->ecam_base = base; q->nbus = nbus;
        __sync_synchronize();
        q->magic = QCEL_SHM_MAGIC;
        init_link_states();
        for (i = 0; i < nbus; i++) (void)set_link_state(i, _pci_link_state_UP);
        memset(&seg, 0, sizeof seg);
        seg.server_id = get_my_server_id();
        seg.bus.first = 0; seg.bus.last = (uint8_t)(nbus - 1);
        if (hw_seg_supported()) (void)hw_seg_map_add(0, &seg);
    } else if (q->magic != QCEL_SHM_MAGIC) {
        return PCI_ERR_ENODEV;   /* no server has described the ECAM yet */
    }
    *hw_p = &hwmod_access;
    return PCI_ERR_OK;
}
