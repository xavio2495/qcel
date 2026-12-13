/*
 * A second, deliberately small driver, for QEMU's "edu" test device (1234:11e8), to show that qcel-confine confines a driver
 * that has nothing to do with accelerators: its own manifest (examples/edu/edu.manifest), no [accel] section, no change to the
 * launcher or the manifest parser. It uses the same device-neutral library as qcel-server (confine/qnx/corral_*.c) for its PCI
 * function, interrupt thread, DMA memory, logging and IOMMU window.
 *
 *   qcel-confine edu.manifest -- edu-drv [--path /dev/edu0] [--pool POOL]    serve /dev/edu0
 *   qcel-confine edu.manifest -- edu-drv --selftest                          run the checks and exit
 *
 * /dev/edu0 takes one command per write and returns its result on the next read:
 *   live N     writes N to the liveness register; the result is the register's answer (the device returns the complement)
 *   fact N     the device computes N! and raises an MSI when done (N up to 12; the result is N!)
 *   dma LEN    one DMA round trip through a buffer the IOMMU window maps: RAM -> device -> RAM, LEN bytes (at most 2048)
 *   outside    one DMA aimed at memory outside the window: the IOMMU must block it, and the result says what was reported
 *
 * The window maps exactly one 4 KiB buffer (A). A second buffer (B) is allocated and never mapped: it is the victim.
 */
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/slog2.h>
#include <unistd.h>
#include "../../confine/qnx/corral.h"

#define EDU_VID 0x1234
#define EDU_DID 0x11e8
#define R_ID 0x00
#define R_LIVE 0x04
#define R_FACT 0x08
#define R_STATUS 0x20
#define R_IRQ_STATUS 0x24
#define R_IRQ_ACK 0x64
#define R_DMA_SRC 0x80
#define R_DMA_DST 0x88
#define R_DMA_CNT 0x90
#define R_DMA_CMD 0x98
#define STATUS_IRQ_ON_FACT 0x80
#define IRQ_FACT 0x1u
#define IRQ_DMA 0x100u
#define CMD_RUN 0x1
#define CMD_TO_RAM 0x2
#define CMD_IRQ 0x4
#define DEV_BUF 0x40000u        /* the device's own 4 KiB buffer, as a device address */
#define BUF 4096u
#define WAIT_TRIES 400          /* bounded waits: a failure to arrive fails the check, it never hangs */

static struct corral_hw hw;
static struct corral_dmabuf bufA, bufB;
static struct corral_window *win;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER, irq_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t irq_cv = PTHREAD_COND_INITIALIZER;
static uint32_t irq_seen, irq_total;
static char result[160] = "";

static uint32_t rd32(unsigned off) { return *(volatile uint32_t *)(hw.bar0 + off); }
static void wr32(unsigned off, uint32_t v) { *(volatile uint32_t *)(hw.bar0 + off) = v; }
static void wr64(unsigned off, uint64_t v) { *(volatile uint64_t *)(hw.bar0 + off) = v; }

static void sleep_ms(unsigned ms) { struct timespec t = { 0, (long)ms * 1000000 }; nanosleep(&t, NULL); }

/* The interrupt thread: read what the device raised, acknowledge it, tell whoever waits. */
static void on_irq(void *arg, int vector)
{
    uint32_t st = rd32(R_IRQ_STATUS);
    (void)arg; (void)vector;
    wr32(R_IRQ_ACK, st);
    pthread_mutex_lock(&irq_mu);
    irq_seen |= st;
    irq_total++;
    pthread_cond_broadcast(&irq_cv);
    pthread_mutex_unlock(&irq_mu);
}

/* Waits for any bit of mask to be raised; consumes them. 0 on an interrupt, -1 when it never came. */
static int wait_irq(uint32_t mask)
{
    struct timespec ts;
    int rc = 0;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 3;
    pthread_mutex_lock(&irq_mu);
    while (!(irq_seen & mask) && rc == 0) rc = pthread_cond_timedwait(&irq_cv, &irq_mu, &ts);
    if (irq_seen & mask) { irq_seen &= ~mask; rc = 0; } else rc = -1;
    pthread_mutex_unlock(&irq_mu);
    return rc;
}

static void clear_irq(uint32_t mask) { pthread_mutex_lock(&irq_mu); irq_seen &= ~mask; pthread_mutex_unlock(&irq_mu); }

/* One DMA through the device's engine. The device completes (and interrupts) even when the IOMMU blocks the transfer. */
static int dma(uint64_t src, uint64_t dst, uint64_t cnt, int to_ram)
{
    clear_irq(IRQ_DMA);
    wr64(R_DMA_SRC, src); wr64(R_DMA_DST, dst); wr64(R_DMA_CNT, cnt);
    wr64(R_DMA_CMD, CMD_RUN | CMD_IRQ | (to_ram ? CMD_TO_RAM : 0));
    return wait_irq(IRQ_DMA);
}

/* ---- the operations (each under mu) ---- */

static int op_live(uint32_t v, uint32_t *answer)
{
    wr32(R_LIVE, v);
    *answer = rd32(R_LIVE);
    return *answer == ~v ? 0 : -1;
}

static int op_fact(uint32_t n, uint32_t *answer)
{
    if (n > 12) return -1;                          /* 13! does not fit the device's 32-bit result */
    clear_irq(IRQ_FACT);
    wr32(R_STATUS, STATUS_IRQ_ON_FACT);
    wr32(R_FACT, n);
    if (wait_irq(IRQ_FACT)) return -1;
    *answer = rd32(R_FACT);
    return 0;
}

static int op_dma(unsigned len, int *same, uint64_t *faults)
{
    uint8_t *a = bufA.va;
    unsigned i;

    if (len == 0 || len > BUF / 2) return -1;
    for (i = 0; i < len; i++) { a[i] = (uint8_t)(i * 7 + 1); a[BUF / 2 + i] = 0; }
    if (dma(bufA.bus, DEV_BUF, len, 0) || dma(DEV_BUF, bufA.bus + BUF / 2, len, 1)) return -1;
    *same = memcmp(a, a + BUF / 2, len) == 0;
    *faults = corral_window_faults(win, NULL);
    return 0;
}

/* The device is told to write 64 bytes into memory the window does not map. */
static int op_outside(int *untouched, uint64_t *delta, uint64_t *last)
{
    uint8_t *b = bufB.va;
    uint64_t f0 = corral_window_faults(win, NULL), f;
    unsigned i, tries;

    memset(b, 0xA5, 64);
    if (dma(DEV_BUF, bufB.bus, 64, 1)) return -1;
    for (tries = 0; tries < WAIT_TRIES && corral_window_faults(win, NULL) == f0; tries++) sleep_ms(10);
    f = corral_window_faults(win, last);
    *delta = f - f0;
    *untouched = 1;
    for (i = 0; i < 64; i++) *untouched &= b[i] == 0xA5;
    return 0;
}

/* ---- commands for /dev/edu0 ---- */

static void run_command(char *cmd)
{
    unsigned long v;
    char *end;

    pthread_mutex_lock(&mu);
    if (!strncmp(cmd, "live ", 5)) {
        uint32_t ans = 0;
        v = strtoul(cmd + 5, &end, 0);
        if (*end || v > 0xffffffffu) snprintf(result, sizeof result, "error bad number\n");
        else snprintf(result, sizeof result, "live %s %#x\n", op_live((uint32_t)v, &ans) ? "wrong" : "ok", ans);
    } else if (!strncmp(cmd, "fact ", 5)) {
        uint32_t ans = 0;
        v = strtoul(cmd + 5, &end, 0);
        if (*end || op_fact((uint32_t)v, &ans)) snprintf(result, sizeof result, "error fact\n");
        else snprintf(result, sizeof result, "fact %u\n", ans);
    } else if (!strncmp(cmd, "dma ", 4)) {
        int same = 0;
        uint64_t f = 0;
        v = strtoul(cmd + 4, &end, 0);
        if (*end || op_dma((unsigned)v, &same, &f)) snprintf(result, sizeof result, "error dma\n");
        else snprintf(result, sizeof result, "dma %s len %lu blocked %llu\n", same ? "ok" : "mismatch", v, (unsigned long long)f);
    } else if (!strcmp(cmd, "outside")) {
        int untouched = 0;
        uint64_t d = 0, last = 0;
        if (op_outside(&untouched, &d, &last)) snprintf(result, sizeof result, "error dma\n");
        else snprintf(result, sizeof result, "outside blocked %llu untouched %d addr %#llx\n", (unsigned long long)d, untouched, (unsigned long long)last);
    } else {
        snprintf(result, sizeof result, "error unknown command\n");
    }
    pthread_mutex_unlock(&mu);
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, void *vocb)
{
    iofunc_ocb_t *ocb = vocb;
    char cmd[48];
    size_t n;
    int sts = iofunc_write_verify(ctp, msg, ocb, NULL);

    if (sts != EOK) return sts;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    n = msg->i.nbytes;
    if (n == 0 || n >= sizeof cmd) return EINVAL;
    if (resmgr_msgget(ctp, cmd, n, sizeof msg->i) != (ssize_t)n) return EIO;
    cmd[n] = '\0';
    while (n && (cmd[n - 1] == '\n' || cmd[n - 1] == '\r')) cmd[--n] = '\0';
    run_command(cmd);
    _IO_SET_WRITE_NBYTES(ctp, msg->i.nbytes);
    return _RESMGR_NPARTS(0);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, void *vocb)
{
    iofunc_ocb_t *ocb = vocb;
    size_t len = strlen(result), left, n;
    int sts = iofunc_read_verify(ctp, msg, ocb, NULL);

    if (sts != EOK) return sts;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    left = ocb->offset < (off_t)len ? len - (size_t)ocb->offset : 0;
    n = msg->i.nbytes < left ? msg->i.nbytes : left;
    _IO_SET_READ_NBYTES(ctp, n);
    if (n == 0) return _RESMGR_NPARTS(0);
    SETIOV(ctp->iov, result + ocb->offset, n);
    ocb->offset += (off_t)n;
    return _RESMGR_NPARTS(1);
}

static int serve(const char *path)
{
    static resmgr_connect_funcs_t cf;
    static resmgr_io_funcs_t io;
    static iofunc_attr_t attr;
    resmgr_attr_t ra = { 0 };
    dispatch_t *dpp = dispatch_create();
    dispatch_context_t *ctx;

    if (!dpp) return -errno;
    ra.nparts_max = 1;
    ra.msg_max_size = 4096;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &io);
    io.read = io_read;
    io.write = io_write;
    iofunc_attr_init(&attr, S_IFCHR | 0660, NULL, NULL);
    if (resmgr_attach(dpp, &ra, path, _FTYPE_ANY, 0, &cf, &io, &attr) == -1) return -errno;
    ctx = dispatch_context_alloc(dpp);
    if (!ctx) return -ENOMEM;
    corral_log(SLOG2_INFO, "serving %s", path);
    for (;;) {
        if (!(ctx = dispatch_block(ctx))) return -errno;
        dispatch_handler(ctx);
    }
}

/* ---- the checks ---- */

static int failures;

static void check(const char *name, int ok, const char *detail)
{
    printf("EDU %s: %s %s\n", name, ok ? "PASS" : "FAIL", detail);
    if (!ok) failures++;
}

static int selftest(void)
{
    uint32_t ans = 0;
    uint64_t f0, last = 0, delta = 0, f;
    int same = 0, untouched = 0;
    char d[96];

    pthread_mutex_lock(&mu);
    check("device-id", (rd32(R_ID) & 0xff) == 0xed, "");
    snprintf(d, sizeof d, "answer %#x", 0);
    check("liveness", op_live(0x12345678u, &ans) == 0, "");
    check("factorial-by-msi", op_fact(10, &ans) == 0 && ans == 3628800u, "10! = 3628800 after an MSI");
    snprintf(d, sizeof d, "%u interrupt(s) so far", irq_total);
    check("msi-delivered", irq_total >= 1, d);
    f0 = corral_window_faults(win, NULL);
    check("dma-inside-window", op_dma(256, &same, &f) == 0 && same && corral_window_faults(win, NULL) == f0, "a round trip through the device matches, nothing blocked");
    check("dma-outside-blocked", op_outside(&untouched, &delta, &last) == 0 && untouched, "the victim buffer is untouched");
    snprintf(d, sizeof d, "%llu blocked, address %#llx, victim page %#llx", (unsigned long long)delta, (unsigned long long)last, (unsigned long long)(bufB.bus & ~0xfffull));
    check("dma-outside-reported", delta == 1 && (last & ~0xfffull) == (bufB.bus & ~0xfffull), d);
    f0 = corral_window_faults(win, NULL);
    check("window-still-works-afterwards", op_dma(64, &same, &f) == 0 && same && corral_window_faults(win, NULL) == f0, "");
    pthread_mutex_unlock(&mu);
    printf("EDU result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    const char *path = "/dev/edu0", *pool = "/memory/below4G";
    int i, selftest_mode = 0, rc;

    setvbuf(stdout, NULL, _IOLBF, 0);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--selftest")) selftest_mode = 1;
        else if (!strcmp(argv[i], "--path") && i + 1 < argc) path = argv[++i];
        else if (!strcmp(argv[i], "--pool") && i + 1 < argc) pool = argv[++i];
        else { fprintf(stderr, "usage: edu-drv [--selftest] [--path PATH] [--pool POOL]\n"); return 2; }
    }
    corral_log_init("edu", "driver", "edu");
    rc = corral_pci_open(&hw, PCI_BDF_NONE, EDU_VID, EDU_DID, 0, 1);
    if (rc) return 1;
    if (corral_dma_alloc(pool, BUF, 64, &bufA) || corral_dma_alloc(pool, BUF, 64, &bufB)) { corral_log(SLOG2_ERROR, "no DMA memory"); return 1; }
    /* the window first (it maps only A), then interrupts */
    if (corral_window_open(&win) || corral_window_map(win, bufA.bus, BUF, CORRAL_DMA_R | CORRAL_DMA_W) || corral_window_attach(win, hw.bdf)) return 1;
    corral_log(SLOG2_INFO, "window: buffer A at %#llx mapped, buffer B at %#llx is not", (unsigned long long)bufA.bus, (unsigned long long)bufB.bus);
    /* the interrupt thread runs at the priority the driver already has: no extra ability is derived for it */
    {   struct sched_param sp;
        int pol;

        if (pthread_getschedparam(pthread_self(), &pol, &sp) || corral_irq_start(hw.irq[0], 0, sp.sched_priority, on_irq, NULL)) return 1;
    }
    return selftest_mode ? selftest() : (serve(path) ? 1 : 0);
}
