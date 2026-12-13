/*
 * The device's THERMAL interrupt reaches the controller as one pulse per hot/cool edge. Needs the device's
 * thermal model (thermal=on) and the controller role. Heats the device with large jobs, then lets it cool.
 * The checks do not depend on which queued pulse arrives first: the device's generation counter says how many edges there
 * were, and every pulse must correspond to one of them.
 * Waits are bounded only to detect a hang, and the bound is far above any legitimate wait; no check depends on how long
 * a wait takes. The device's model runs on QEMU's clock, so a slow host stretches real time, not model time.
 */
#include "qtest.h"

static int failures;

/* a hang detector, not an expectation: the cool edge arrives within a fraction of a second of model time */
#define THERMAL_WAIT_NS 120000000000ull

static void report(const char *name, int ok, const char *detail)
{
    printf("THERMAL %s: %s%s%s\n", name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

static int wait_pulse(int chid, uint64_t ns)
{
    struct _pulse p;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &ns, NULL);
    return MsgReceivePulse(chid, &p, sizeof p, NULL) == 0;
}

static unsigned drain(int chid)
{
    unsigned n = 0;
    while (wait_pulse(chid, 1)) n++;
    return n;
}

int main(void)
{
    int fd, chid, coid;
    struct sigevent ev;
    qcel_thermal_t t0, t;
    struct qbuf gi, gw, go;
    qcel_submit_t r[8];
    uint64_t ids[8];
    unsigned sent = 0, pulses = 0, k, gen0, gen_hot, edges;
    int cool = 0;
    char msg[160];

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (qcel_open("/dev/qcel/0", &fd) || qbuf_new(fd, &gi, 65536) || qbuf_new(fd, &gw, 65536) || qbuf_new(fd, &go, 65536)) { printf("THERMAL setup: FAIL\n"); return 2; }
    if (qcel_thermal_get(fd, &t0) || !t0.available) { printf("THERMAL setup: FAIL no thermal model (start the device with thermal=on)\n"); return 2; }
    chid = ChannelCreate(_NTO_CHF_PRIVATE);
    coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, _PULSE_CODE_MINAVAIL + 6, 0);
    if (MsgRegisterEvent(&ev, fd) == -1 || qcel_subscribe(fd, QCEL_SUB_THERMAL, &ev)) { printf("THERMAL setup: FAIL subscribe\n"); return 2; }

    /* let an earlier test's heat go first, if any, whatever pulses that takes; then start counting from a clean queue */
    while (t0.hot) {
        if (!wait_pulse(chid, THERMAL_WAIT_NS)) break;
        qcel_thermal_get(fd, &t0);
    }
    (void)drain(chid);
    qcel_thermal_get(fd, &t0);
    report("starts-cool", !t0.hot, "");
    gen0 = t0.generation;

    /* heat: large jobs back to back until the device reports hot (the device is read, not a pulse waited for) */
    while (sent < 20000) {
        k = sent % 8;
        if (sent >= 8) { qcel_wait_t w; if (wait_bounded(fd, ids[k], &w)) break; }
        memset(&r[k], 0, sizeof r[k]);
        r[k].op = QCEL_OP_GEMM_INT8;
        r[k].in.buf_id = gi.id; r[k].in.len = 65536; r[k].wt.buf_id = gw.id; r[k].wt.len = 65536; r[k].out.buf_id = go.id; r[k].out.len = 65536;
        r[k].dims[0] = r[k].dims[1] = r[k].dims[2] = 256;
        if (qcel_submit(fd, &r[k])) break;
        ids[k] = r[k].job_id;
        sent++;
        if ((sent & 15) == 0 && qcel_thermal_get(fd, &t) == 0 && t.hot) break;
    }
    for (k = 0; k < 8 && k < sent; k++) { qcel_wait_t w; (void)wait_bounded(fd, ids[(sent - 1 - k) % 8], &w); }
    qcel_thermal_get(fd, &t);
    gen_hot = t.generation;
    snprintf(msg, sizeof msg, "after %u large jobs: temperature %u milli-degrees, generation %u", sent, t.temp_mc, t.generation);
    report("hot-edge-seen", t.hot && gen_hot > gen0, msg);

    /* every edge so far is exactly one pulse: take the queued ones, then wait for any still in flight */
    pulses += drain(chid);
    while (pulses < gen_hot - gen0) {
        if (!wait_pulse(chid, THERMAL_WAIT_NS)) break;
        pulses++;
    }
    snprintf(msg, sizeof msg, "%u pulses for %u edges", pulses, gen_hot - gen0);
    report("hot-edge-pulse", pulses == gen_hot - gen0, msg);

    /* idle: wait for pulses, and read the device only after one arrives; done when the device reads cool */
    while (!cool) {
        if (!wait_pulse(chid, THERMAL_WAIT_NS)) break;
        pulses++;
        qcel_thermal_get(fd, &t);
        cool = !t.hot;
    }
    report("cool-edge-pulse", cool, "");
    if (!cool) { /* what a failure looks like from here: does a read of the device wake the edge up? */
        qcel_thermal_t d1, d2;
        memset(&d1, 0, sizeof d1); memset(&d2, 0, sizeof d2);
        (void)qcel_thermal_get(fd, &d1);
        const int after = wait_pulse(chid, 2000000000ull);
        (void)qcel_thermal_get(fd, &d2);
        if (after) pulses++;
        printf("THERMAL diag: no cool edge in the bound; first read hot %u temp %u gen %u; pulse within 2 s after that read %d; next read hot %u temp %u gen %u\n",
               d1.hot, d1.temp_mc, d1.generation, after, d2.hot, d2.temp_mc, d2.generation);
        t = d2;
    }
    snprintf(msg, sizeof msg, "temperature %u milli-degrees", t.temp_mc);
    report("cooled-below-exit-threshold", !t.hot && t.temp_mc <= 50000, msg);

    /* accounting: no pulse without an edge, none lost, and the device ended where it started (an even number of edges) */
    qcel_thermal_get(fd, &t);
    edges = t.generation - gen0;
    pulses += drain(chid);
    while (pulses < edges) {
        if (!wait_pulse(chid, THERMAL_WAIT_NS)) break;
        pulses++;
    }
    snprintf(msg, sizeof msg, "%u pulses, %u edges (%u extra hot/cool cycles)", pulses, edges, edges >= 2 ? (edges - 2) / 2 : 0);
    report("one-pulse-per-edge", pulses == edges, msg);
    report("edges-pair-up", edges % 2 == 0, "");
    report("no-extra-pulse-after-cooling", !wait_pulse(chid, 300000000ull), "");
    printf("THERMAL trace: gen0 %u gen_hot %u edges %u pulses %u final hot %u temp %u\n", gen0, gen_hot, edges, pulses, t.hot, t.temp_mc);
    printf("THERMAL result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
