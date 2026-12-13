#include "launch.h"
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <secpol/secpol.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/procmgr.h>
#include <sys/wait.h>
#include <unistd.h>
#include <pci/pci.h>
#include <pci/cap_msi.h>
#include <sys/mman.h>
#include <sys/syspage.h>
#include "../mcfg.h"

extern char **environ;

static void say(const char *what, int err)
{
    fprintf(stderr, "qcel-confine: %s: %s\n", what, err ? strerror(err) : "failed");
}

/* "vvvv:dddd" or "0000:bb:dd.f", already shape-checked by the manifest parser; checked again here. */
static int hexn(const char *s, unsigned n, unsigned *v)
{
    unsigned i, r = 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        unsigned d;
        if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
        else return -1;
        r = r << 4 | d;
    }
    *v = r;
    return 0;
}

static pci_bdf_t find_device(const char *spec)
{
    size_t n = strlen(spec);
    unsigned vid, did, dom, bus, dev, fn;

    if (n == 9 && spec[4] == ':' && !hexn(spec, 4, &vid) && !hexn(spec + 5, 4, &did))
        return pci_device_find(0, (pci_vid_t)vid, (pci_did_t)did, PCI_CCODE_ANY);
    if (n == 12 && spec[4] == ':' && spec[7] == ':' && spec[10] == '.' && !hexn(spec, 4, &dom) && dom == 0 &&
        !hexn(spec + 5, 2, &bus) && !hexn(spec + 8, 2, &dev) && dev < 32 && !hexn(spec + 11, 1, &fn) && fn < 8) {
        uint16_t id = 0;
        pci_bdf_t bdf = PCI_BDF(bus, dev, fn);
        if (pci_device_cfg_rd16(bdf, 0, &id) != PCI_ERR_OK || id == 0xffff) return PCI_BDF_NONE;
        return bdf;
    }
    return PCI_BDF_NONE;
}

/* Copies len bytes of physical memory at pa into dst (read-only mapping, page-aligned underneath). */
static int phys_copy(uint64_t pa, void *dst, size_t len)
{
    uint64_t page = pa & ~(uint64_t)4095;
    size_t off = (size_t)(pa - page), maplen = off + len;
    void *m;
    if (len == 0 || len > 65536) return EINVAL;
    m = mmap_device_memory(NULL, maplen, PROT_READ | PROT_NOCACHE, 0, page);
    if (m == MAP_FAILED) return errno ? errno : EIO;
    memcpy(dst, (const char *)m + off, len);
    munmap(m, maplen);
    return 0;
}

static int table_at(uint64_t pa, uint8_t **out, size_t *outlen)
{
    uint8_t hdr[36], *t;
    uint32_t len;
    int rc = phys_copy(pa, hdr, sizeof hdr);
    if (rc) return rc;
    len = hdr[4] | (uint32_t)hdr[5] << 8 | (uint32_t)hdr[6] << 16 | (uint32_t)hdr[7] << 24;
    if (len < sizeof hdr || len > 65536) return EBADMSG;
    if (!(t = malloc(len))) return ENOMEM;
    if ((rc = phys_copy(pa, t, len)) != 0) { free(t); return rc; }
    *out = t;
    *outlen = len;
    return 0;
}

/* The PCI server does not export its ECAM base, so read it where the server does: the ACPI MCFG
   table, reached through the syspage's "acpi_rsdp" address range. Returns 0 or an errno value. */
static int ecam_for_bus(uint8_t bus, uint64_t *base)
{
    const struct asinfo_entry *as = SYSPAGE_ENTRY(asinfo);
    const char *strings = SYSPAGE_ENTRY(strings)->data;
    unsigned n = SYSPAGE_ENTRY_SIZE(asinfo) / SYSPAGE_ELEMENT_SIZE(asinfo), i;
    uint64_t rsdp_pa = 0;
    uint8_t rsdp[36], *root = NULL, *mcfg = NULL;
    size_t rootlen = 0, mlen = 0, esz, k;
    int rc;

    for (i = 0; i < n; i++)
        if (strcmp(strings + as[i].name, "acpi_rsdp") == 0) { rsdp_pa = as[i].start; break; }
    if (!rsdp_pa) return ENOENT;
    if ((rc = phys_copy(rsdp_pa, rsdp, sizeof rsdp)) != 0) return rc;
    if (memcmp(rsdp, "RSD PTR ", 8) != 0) return EBADMSG;
    {
        uint64_t x = 0;
        uint32_t r = rsdp[16] | (uint32_t)rsdp[17] << 8 | (uint32_t)rsdp[18] << 16 | (uint32_t)rsdp[19] << 24;
        for (k = 0; k < 8; k++) x |= (uint64_t)rsdp[24 + k] << (8 * k);
        esz = rsdp[15] >= 2 && x ? 8 : 4;
        if ((rc = table_at(esz == 8 ? x : r, &root, &rootlen)) != 0) return rc;
    }
    if (memcmp(root, esz == 8 ? "XSDT" : "RSDT", 4) != 0) { free(root); return EBADMSG; }
    for (k = 36; k + esz <= rootlen && !mcfg; k += esz) {
        uint64_t pa = 0;
        uint8_t sig[4];
        size_t b;
        for (b = 0; b < esz; b++) pa |= (uint64_t)root[k + b] << (8 * b);
        if (phys_copy(pa, sig, 4) == 0 && memcmp(sig, "MCFG", 4) == 0 && table_at(pa, &mcfg, &mlen) != 0) mcfg = NULL;
    }
    free(root);
    if (!mcfg) return ENOENT;
    rc = qcel_mcfg_ecam(mcfg, mlen, bus, base);
    free(mcfg);
    return rc == QCEL_MCFG_OK ? 0 : (rc == QCEL_MCFG_E_NONE ? ENOENT : EBADMSG);
}

int qcel_resolve_facts(const qcel_manifest *m, qcel_pci_facts *f)
{
    pci_bdf_t bdf = find_device(m->pci);
    pci_devhdl_t h;
    pci_err_t e;
    pci_ba_t ba[6];
    pci_irq_t irq[QCEL_PLAN_MAX_IRQ];
    int nba = 6, nirq, need, i, rc;

    memset(f, 0, sizeof *f);
    for (i = 0; i < QCEL_PLAN_MAX_IRQ; i++) f->irq[i] = -1;
    if (bdf == PCI_BDF_NONE) { say("device not found", ENODEV); return ENODEV; }
    f->bus = (uint8_t)PCI_BUS(bdf);
    f->dev = (uint8_t)PCI_DEV(bdf);
    f->func = (uint8_t)PCI_FUNC(bdf);
    if ((rc = ecam_for_bus(f->bus, &f->ecam_base)) != 0) { say("ECAM base from ACPI MCFG", rc); return rc; }

    h = pci_device_attach(bdf, pci_attachFlags_EXCLUSIVE_OWNER, &e);
    if (!h) { say("pci_device_attach", (int)e); return e ? (int)e : EIO; }
    if (pci_device_read_ba(h, &nba, ba, pci_reqType_e_UNSPECIFIED) != PCI_ERR_OK) {
        say("pci_device_read_ba", EIO);
        pci_device_detach(h);
        return EIO;
    }
    for (i = 0; i < nba; i++)
        if (ba[i].type == pci_asType_e_MEM && ba[i].bar_num >= 0 && ba[i].bar_num < QCEL_MF_MAX_BARS) {
            f->bar[ba[i].bar_num].base = ba[i].addr;
            f->bar[ba[i].bar_num].size = ba[i].size;
        }

    /* The vectors the driver will get when it enables the same number of MSIs after this detach. */
    need = m->irq_count ? (int)m->irq_first + m->irq_count : 0;
    /* MSI counts are powers of two; the driver must ask for the same count to get the same vectors. */
    while (need & (need - 1)) need += need & -need;
    if (need) {
        pci_cap_t cap = NULL;
        int idx = pci_device_find_capid(bdf, CAPID_MSI);
        if (need > QCEL_PLAN_MAX_IRQ || idx < 0 || pci_device_read_cap(bdf, &cap, (uint_t)idx) != PCI_ERR_OK ||
            cap_msi_set_nirq(h, cap, (uint_t)need) != PCI_ERR_OK ||
            pci_device_cfg_cap_enable(h, pci_reqType_e_MANDATORY, cap) != PCI_ERR_OK) {
            say("enabling MSI", EIO);
            pci_device_detach(h);
            return EIO;
        }
        nirq = need;
        if (pci_device_read_irq(h, &nirq, irq) != PCI_ERR_OK || nirq < need) {
            say("pci_device_read_irq", EIO);
            pci_device_detach(h);
            return EIO;
        }
        for (i = 0; i < nirq && i < QCEL_PLAN_MAX_IRQ; i++) f->irq[i] = (int32_t)irq[i];
        f->n_irq = (uint8_t)(nirq < QCEL_PLAN_MAX_IRQ ? nirq : QCEL_PLAN_MAX_IRQ);
    }
    pci_device_detach(h);
    return 0;
}

#define MAX_RANGES 8   /* ranges per ability in one call; more is refused */

/* Several ranges of one ability must be granted in a single call: a second call for the same
   ability returns EOK but does not extend the first. The list ends at EOL, so unused slots are
   never read. */
static int grant_ranges(pid_t pid, unsigned aid, const uint64_t r[][2], unsigned n)
{
    const unsigned flags = PROCMGR_ADN_ROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_LOCK | aid;
#define S(i) ((i) < n ? flags : PROCMGR_AID_EOL), (uint64_t)((i) < n ? r[i][0] : 0), (uint64_t)((i) < n ? r[i][1] : 0)
    return procmgr_ability(pid, S(0), S(1), S(2), S(3), S(4), S(5), S(6), S(7), PROCMGR_AID_EOL);
#undef S
}

/* Abilities a driver never needs. Any of them not granted by the plan is denied and locked. */
static const unsigned denied[] = {
    PROCMGR_AID_IO, PROCMGR_AID_SPAWN_SETUID, PROCMGR_AID_SPAWN_SETGID, PROCMGR_AID_SETUID, PROCMGR_AID_SETGID,
    PROCMGR_AID_MEM_ADD, PROCMGR_AID_MEM_SPECIAL, PROCMGR_AID_MEM_PEER, PROCMGR_AID_REBOOT, PROCMGR_AID_CLOCKSET,
    PROCMGR_AID_CHROOT, PROCMGR_AID_MOUNTIFS, PROCMGR_AID_XPROCESS_DEBUG, PROCMGR_AID_XPROCESS_MEM_READ,
    PROCMGR_AID_PRIVREG, PROCMGR_AID_MAC_POLICY, PROCMGR_AID_SETTYPEID, PROCMGR_AID_CPUMODE, PROCMGR_AID_RUNSTATE,
    PROCMGR_AID_CONFSET, PROCMGR_AID_POWER, PROCMGR_AID_HYP, PROCMGR_AID_SWAP
};

static int named_id(const char *n)
{
    if (!strcmp(n, "pathspace")) return PROCMGR_AID_PATHSPACE;
    if (!strcmp(n, "rsrcdbmgr")) return PROCMGR_AID_RSRCDBMGR;
    if (!strcmp(n, "map_fixed")) return PROCMGR_AID_MAP_FIXED;
    if (!strcmp(n, "prot_exec")) return PROCMGR_AID_PROT_EXEC;
    if (!strcmp(n, "public_channel")) return PROCMGR_AID_PUBLIC_CHANNEL;
    if (!strcmp(n, "mem_lock")) return PROCMGR_AID_MEM_LOCK;
    /* abilities a service registers (smmu/attach) have no fixed number: ask the process manager */
    if (strchr(n, '/')) return procmgr_ability_lookup(n);
    return -1;
}

static int apply(pid_t pid, const qcel_plan *p)
{
    uint64_t mem[MAX_RANGES][2], irq[MAX_RANGES][2], prio[MAX_RANGES][2];
    unsigned nmem = 0, nirq = 0, nprio = 0, i, k;
    unsigned granted[QCEL_PLAN_MAX_OPS], ng = 0;
    int rc;

    for (i = 0; i < p->n; i++) {
        const qcel_ability_op *o = &p->op[i];
        if (o->kind == QCEL_AB_MEM_PHYS) {
            if (nmem == MAX_RANGES) return E2BIG;
            mem[nmem][0] = o->start; mem[nmem++][1] = o->end;
        } else if (o->kind == QCEL_AB_INTERRUPT) {
            if (nirq == MAX_RANGES) return E2BIG;
            irq[nirq][0] = o->start; irq[nirq++][1] = o->end;
        } else if (o->kind == QCEL_AB_PRIORITY) {
            if (nprio == MAX_RANGES) return E2BIG;
            prio[nprio][0] = o->start; prio[nprio++][1] = o->end;
        } else {
            int id = named_id(o->name);
            if (id < 0) return EINVAL;
            granted[ng++] = (unsigned)id;
            rc = procmgr_ability(pid, PROCMGR_ADN_ROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK | (unsigned)id, PROCMGR_AID_EOL);
            if (rc != EOK) { say(o->name, rc); return rc; }
        }
    }
    /* No range means no access at all: deny and lock rather than leaving the inherited grant. */
    if (nmem) rc = grant_ranges(pid, PROCMGR_AID_MEM_PHYS, mem, nmem);
    else rc = procmgr_ability(pid, PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_MEM_PHYS, PROCMGR_AID_EOL);
    if (rc != EOK) { say("mem_phys", rc); return rc; }
    if (nirq) rc = grant_ranges(pid, PROCMGR_AID_INTERRUPT, irq, nirq);
    else rc = procmgr_ability(pid, PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_INTERRUPT, PROCMGR_AID_EOL);
    if (rc != EOK) { say("interrupt", rc); return rc; }

    /* Without a priority grant the inherited one stays: a driver always needs to place its threads. */
    if (nprio) {
        rc = grant_ranges(pid, PROCMGR_AID_PRIORITY, prio, nprio);
        if (rc != EOK) { say("priority", rc); return rc; }
    }

    for (i = 0; i < sizeof denied / sizeof denied[0]; i++) {
        for (k = 0; k < ng && granted[k] != denied[i]; k++) { }
        if (k < ng) continue;
        rc = procmgr_ability(pid, PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | denied[i], PROCMGR_AID_EOL);
        if (rc != EOK) { say("deny", rc); return rc; }
    }
    return 0;
}

static volatile pid_t child;
static volatile sig_atomic_t pending;

/* A signal that arrives before the child's pid is known is remembered and forwarded afterwards. */
static void forward(int sig)
{
    pid_t c = child;
    if (c > 0) kill(c, sig); else pending = sig;
}

static void flush_pending(pid_t pid)
{
    int sig = pending;
    if (sig) { pending = 0; kill(pid, sig); }
}

/* Sets the type the child will have, and checks that it took. Under a policy the call can answer 0 for a name that is not a type while
   leaving the attribute without one, and the child would then keep the launcher's own type: so the attribute is read back, and a launch
   without a real type in it is refused. With no policy in force (the launcher itself has no type) the call is documented to do nothing. */
static int set_driver_type(posix_spawnattr_t *at, const char *type)
{
    uint32_t mine = secpol_type_id(), got = SECPOL_INVALID_TYPE;
    int set = secpol_posix_spawnattr_settypeid(NULL, at, type, SECPOL_TYPE_NAME);
    int have = posix_spawnattr_gettypeid(at, &got) == 0;
    int enforcing = mine != 0 && mine != SECPOL_INVALID_TYPE;
    fprintf(stderr, "qcel-confine: driver type %s: set %d, read back %s id %u; launcher type id %u%s\n", type, set, have ? "yes" : "no", (unsigned)got,
            (unsigned)mine, enforcing ? "" : " (no policy in force)");
    if (set != 0) return -1;
    if (!enforcing) return 0;
    return have && got != SECPOL_INVALID_TYPE ? 0 : -1;
}

/* The driver is started as the type its manifest names, not as whatever type the launcher itself holds (a child keeps its parent's type
   unless it is told otherwise, and the launcher's is wider). With no policy in force the call is a no-op and the child is unconfined by
   type anyway; with one, a type that cannot be set stops the launch. */
int qcel_launch(const qcel_plan *p, const char *secpol_type, char *const argv[])
{
    posix_spawnattr_t at;
    struct sigaction sa;
    pid_t pid;
    int rc, st;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = forward;
    sigemptyset(&sa.sa_mask);
    /* The mask is not blocked: a held child would inherit a blocked mask and never see SIGTERM. */
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    if (posix_spawnattr_init(&at) || (rc = posix_spawnattr_setxflags(&at, POSIX_SPAWN_HOLD)) != 0) {
        say("spawn attributes", errno);
        return QCEL_LAUNCH_FAILED;
    }
    if (secpol_type && secpol_type[0] && set_driver_type(&at, secpol_type) != 0) {
        fprintf(stderr, "qcel-confine: cannot start the driver as security type %s: refusing\n", secpol_type);
        return QCEL_LAUNCH_FAILED;
    }
    if ((rc = posix_spawn(&pid, argv[0], NULL, &at, argv, environ)) != 0) {
        say(argv[0], rc);
        return QCEL_LAUNCH_FAILED;
    }
    child = pid;
    if ((rc = apply(pid, p)) != 0) {
        kill(pid, SIGKILL);
        waitpid(pid, &st, 0);
        return QCEL_LAUNCH_FAILED;
    }
    if (kill(pid, SIGCONT) == -1) {
        say("resume", errno);
        kill(pid, SIGKILL);
        waitpid(pid, &st, 0);
        return QCEL_LAUNCH_FAILED;
    }
    flush_pending(pid);
    while (waitpid(pid, &st, 0) != pid) {
        if (errno != EINTR) { say("waitpid", errno); return QCEL_LAUNCH_FAILED; }
    }
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    return WIFSIGNALED(st) ? 128 + WTERMSIG(st) : QCEL_LAUNCH_FAILED;
}
