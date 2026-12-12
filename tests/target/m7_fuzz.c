/*
 * H6 on target: 100000 random devctls (random commands, sizes, directions, truncated sends, random and
 * half-valid fields) against the production server build. Afterwards the server must still answer, must
 * have counted no device fault, and the process must not have died. Counts only; nothing here is timed.
 * m7_fuzz [iterations] [seed] [controller]   (run as a non-controller uid, and as the controller)
 */
#include "qtest.h"
#include <sys/uio.h>

static uint64_t rs;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

int main(int argc, char **argv)
{
    unsigned n = 100000, i, accepted = 0, refused = 0, timeouts = 0;
    int as_controller = 0;
    qcel_config_t cfg0, cfg1;
    qcel_caps_t caps;
    int fds[2], k;
    struct qbuf bufs[2][3];
    qcel_stats_t before, after;
    qcel_version_t v0, v1;
    static const uint32_t cmds[] = { 0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCF,
                                     0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xD0, 0xD1, 0xD2, 0xD3, 0xD4 };
#define NCMD (sizeof cmds / sizeof cmds[0])
    uint8_t payload[512];

    {
        unsigned long long v = 0, seed = 0;
        if (argc > 4 || (argc > 3 && strcmp(argv[3], "controller")) || (argc > 1 && qnum(argv[1], 1, 100000000ull, &v)) || (argc > 2 && qnum(argv[2], 0, ~0ull, &seed))) {
            fprintf(stderr, "usage: m7_fuzz [iterations >=1] [seed]\n");
            return 2;
        }
        as_controller = argc > 3;
        if (argc > 1) n = (unsigned)v;
        rs = argc > 2 ? (seed | 1) : 0x9E3779B97F4A7C15ull;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (k = 0; k < 2; k++) {
        if (qcel_open("/dev/qcel/0", &fds[k])) { printf("FUZZ setup: FAIL open\n"); return 2; }
        for (i = 0; i < 3; i++) if (qbuf_new(fds[k], &bufs[k][i], 4096)) { printf("FUZZ setup: FAIL import\n"); return 2; }
    }
    if (qcel_version(fds[0], &v0) || qcel_stats(fds[0], &before) || qcel_config_get(fds[0], &cfg0) || qcel_caps(fds[0], &caps)) return 2;

    for (i = 0; i < n; i++) {
        int fd = fds[rnd() & 1], rc;
        uint32_t dcmd, declared;
        size_t send, recv, j;
        iov_t siov[1], riov[1];
        uint8_t rbuf[512];
        uint64_t ns = 5000000000ull; /* only to notice a hung call */

        for (j = 0; j < sizeof payload; j++) payload[j] = (uint8_t)rnd();
        declared = (uint32_t)(rnd() % 160);
        switch (rnd() % 4) {
        case 0: dcmd = (uint32_t)rnd(); break;                                              /* anything at all */
        case 1: dcmd = ((uint32_t)(rnd() & 3) << 30) | (declared << 16) | (0x05u << 8) | cmds[rnd() % NCMD]; break; /* a real command, any size */
        default: dcmd = ((uint32_t)(rnd() & 3) << 30) | (declared << 16) | (0x05u << 8) | cmds[rnd() % NCMD]; break;
        }
        send = rnd() % 4 == 0 ? rnd() % 300 : declared;   /* often exactly the declared size, sometimes not */
        if (send > sizeof payload) send = sizeof payload;
        if (rnd() & 1 && send >= 8) {                       /* a believable header, then random fields */
            qcel_hdr h = { QCEL_ABI_MAJOR, (uint16_t)(rnd() & 1), declared };
            memcpy(payload, &h, sizeof h);
            if (send >= 16 && (rnd() & 1)) {                 /* name real buffers, so deeper paths are reached */
                uint32_t id = bufs[rnd() & 1][rnd() % 3].id;
                memcpy(payload + 8, &id, 4);
            }
        }
        if ((dcmd & 0xff) == 0xCB && send >= 32 && (rnd() & 1)) { /* often a plausible configuration, so the apply path is reached */
            uint32_t clk = 1 + (uint32_t)(rnd() % 9), depth = 1 + (uint32_t)(rnd() % 6);
            uint64_t mj = (rnd() & 1) ? 1 + rnd() % 3000000 : 1000, bw = (rnd() & 1) ? 0 : rnd() % 2000000;
            memcpy(payload + 8, &clk, 4); memcpy(payload + 12, &depth, 4); memcpy(payload + 16, &mj, 8); memcpy(payload + 24, &bw, 8);
        }
        recv = rnd() % 3 == 0 ? rnd() % 300 : declared;
        if (recv > sizeof rbuf) recv = sizeof rbuf;
        SETIOV(&siov[0], payload, send);
        SETIOV(&riov[0], rbuf, recv);
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_REPLY, NULL, &ns, NULL);
        rc = devctlv(fd, dcmd, send ? 1 : 0, recv ? 1 : 0, siov, riov, NULL);
        if (rc == ETIMEDOUT) timeouts++;
        else if (rc == 0) accepted++;
        else refused++;
    }

    k = qcel_version(fds[0], &v1) == 0 && v1.server_pid == v0.server_pid;
    printf("FUZZ server-still-answers-and-did-not-restart: %s\n", k ? "PASS" : "FAIL");
    {   int ok = qcel_stats(fds[1], &after) == 0 && after.faults == before.faults;
        printf("FUZZ no-device-faults: %s\n", ok ? "PASS" : "FAIL");
        k &= ok;
    }
    {   /* fresh buffers: the random messages may legitimately have released the old ones */
        struct qbuf fi, fo;
        int good, st = (qbuf_new(fds[1], &fi, 4096) || qbuf_new(fds[1], &fo, 4096)) ? -1 : run_relu(fds[1], &fi, &fo, &good);
        printf("FUZZ real-job-still-correct: %s\n", st == QCEL_E_OK && good ? "PASS" : "FAIL");
        k &= st == QCEL_E_OK && good;
    }
    {   /* the configuration in force stays inside the manifest ceilings; a non-controller changes nothing at all */
        int ok = qcel_config_get(fds[1], &cfg1) == 0 && cfg1.cfg.clk_div >= 1 && cfg1.cfg.clk_div <= 8 && cfg1.cfg.queue_depth >= 1 &&
                 cfg1.cfg.queue_depth <= caps.queue_depth && cfg1.cfg.max_job_cycles >= 1 && cfg1.cfg.max_job_cycles <= caps.max_job_cycles && !cfg1.pending;
        printf("FUZZ configuration-within-ceilings: %s (clk_div %u depth %u max job %llu, generation %u)\n", ok ? "PASS" : "FAIL",
               cfg1.cfg.clk_div, cfg1.cfg.queue_depth, (unsigned long long)cfg1.cfg.max_job_cycles, cfg1.generation);
        k &= ok;
        if (!as_controller) {
            ok = cfg1.generation == cfg0.generation && !memcmp(&cfg1.cfg, &cfg0.cfg, sizeof cfg0.cfg);
            printf("FUZZ non-controller-changed-nothing: %s\n", ok ? "PASS" : "FAIL");
            k &= ok;
        }
    }
    printf("FUZZ no-hung-calls: %s\n", timeouts == 0 ? "PASS" : "FAIL");
    printf("FUZZ info: %u messages, %u accepted, %u refused, %u hung\n", n, accepted, refused, timeouts);
    return !(k && timeouts == 0);
}
