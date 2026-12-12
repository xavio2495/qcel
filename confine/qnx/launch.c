#include "launch.h"
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/procmgr.h>
#include <sys/wait.h>
#include <unistd.h>
#include <pci/pci.h>
#include <pci/cap_msi.h>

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

int qcel_resolve_facts(const qcel_manifest *m, qcel_pci_facts *f, pci_devhdl_t *keep)
{
    pci_cmd_t cmd;
    pci_bdf_t bdf = find_device(m->pci);
    pci_devhdl_t h;
    pci_err_t e;
    pci_ba_t ba[6];
    pci_irq_t irq[QCEL_PLAN_MAX_IRQ];
    int nba = 6, nirq, need, i;

    memset(f, 0, sizeof *f);
    *keep = NULL;
    for (i = 0; i < QCEL_PLAN_MAX_IRQ; i++) f->irq[i] = -1;
    if (bdf == PCI_BDF_NONE) { say("device not found", ENODEV); return ENODEV; }
    h = pci_device_attach(bdf, pci_attachFlags_MULTI_OWNER, &e);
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

    need = m->irq_count ? (int)m->irq_first + m->irq_count : 0;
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
    if (pci_device_read_cmd(bdf, &cmd) != PCI_ERR_OK ||
        pci_device_write_cmd(h, cmd | 0x2 | 0x4 | (need ? 0x400 : 0), &cmd) != PCI_ERR_OK) {
        say("enabling memory space and bus mastering", EIO);
        pci_device_detach(h);
        return EIO;
    }
    *keep = h;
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
    if (!strcmp(n, "priority")) return PROCMGR_AID_PRIORITY;
    if (!strcmp(n, "rsrcdbmgr")) return PROCMGR_AID_RSRCDBMGR;
    if (!strcmp(n, "map_fixed")) return PROCMGR_AID_MAP_FIXED;
    return -1;
}

static int apply(pid_t pid, const qcel_plan *p)
{
    uint64_t mem[MAX_RANGES][2], irq[MAX_RANGES][2];
    unsigned nmem = 0, nirq = 0, i, k;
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

    for (i = 0; i < sizeof denied / sizeof denied[0]; i++) {
        for (k = 0; k < ng && granted[k] != denied[i]; k++) { }
        if (k < ng) continue;
        rc = procmgr_ability(pid, PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | denied[i], PROCMGR_AID_EOL);
        if (rc != EOK) { say("deny", rc); return rc; }
    }
    return 0;
}

/* A confined driver cannot call pci_device_read_ba (it crashes once mem_phys is limited to the BARs),
   so the launcher hands it what it resolved: QCEL_MEM<k>="<base> <size>" for the k-th granted memory
   range and QCEL_IRQ<j>="<n>" for the j-th granted interrupt, in manifest order. */
static int export_facts(const qcel_plan *p)
{
    unsigned i, nmem = 0, nirq = 0;
    char name[24], val[48];

    for (i = 0; i < p->n; i++) {
        const qcel_ability_op *o = &p->op[i];
        if (o->kind == QCEL_AB_MEM_PHYS) {
            snprintf(name, sizeof name, "QCEL_MEM%u", nmem++);
            snprintf(val, sizeof val, "%#" PRIx64 " %#" PRIx64, o->start, o->end - o->start + 1);
            if (setenv(name, val, 1)) return errno;
        } else if (o->kind == QCEL_AB_INTERRUPT) {
            uint64_t v;
            for (v = o->start; v <= o->end; v++) {
                snprintf(name, sizeof name, "QCEL_IRQ%u", nirq++);
                snprintf(val, sizeof val, "%" PRIu64, v);
                if (setenv(name, val, 1)) return errno;
            }
        }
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

int qcel_launch(const qcel_plan *p, char *const argv[])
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
    if ((rc = export_facts(p)) != 0) {
        say("exporting facts", rc);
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
