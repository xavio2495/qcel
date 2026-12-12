/*
 * H6 on target: 100000 random devctls (random commands, sizes, directions, truncated sends, random and
 * half-valid fields) against the production server build. Afterwards the server must still answer, must
 * have counted no device fault, and the process must not have died. Counts only; nothing here is timed.
 * m7_fuzz [iterations] [seed]
 */
#include "qtest.h"
#include <sys/uio.h>

static uint64_t rs;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

int main(int argc, char **argv)
{
    unsigned n = 100000, i, accepted = 0, refused = 0, timeouts = 0;
    int fds[2], k;
    struct qbuf bufs[2][3];
    qcel_stats_t before, after;
    qcel_version_t v0, v1;
    static const uint32_t cmds[] = { 0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCF };
    uint8_t payload[512];

    {
        unsigned long long v = 0, seed = 0;
        if (argc > 3 || (argc > 1 && qnum(argv[1], 1, 100000000ull, &v)) || (argc > 2 && qnum(argv[2], 0, ~0ull, &seed))) {
            fprintf(stderr, "usage: m7_fuzz [iterations >=1] [seed]\n");
            return 2;
        }
        if (argc > 1) n = (unsigned)v;
        rs = argc > 2 ? (seed | 1) : 0x9E3779B97F4A7C15ull;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (k = 0; k < 2; k++) {
        if (qcel_open("/dev/qcel/0", &fds[k])) { printf("FUZZ setup: FAIL open\n"); return 2; }
        for (i = 0; i < 3; i++) if (qbuf_new(fds[k], &bufs[k][i], 4096)) { printf("FUZZ setup: FAIL import\n"); return 2; }
    }
    if (qcel_version(fds[0], &v0) || qcel_stats(fds[0], &before)) return 2;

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
        case 1: dcmd = ((uint32_t)(rnd() & 3) << 30) | (declared << 16) | (0x05u << 8) | cmds[rnd() % 11]; break; /* a real command, any size */
        default: dcmd = ((uint32_t)(rnd() & 3) << 30) | (declared << 16) | (0x05u << 8) | cmds[rnd() % 11]; break;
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
    {   int good, st = run_relu(fds[1], &bufs[1][0], &bufs[1][1], &good);
        printf("FUZZ real-job-still-correct: %s\n", st == QCEL_E_OK && good ? "PASS" : "FAIL");
        k &= st == QCEL_E_OK && good;
    }
    printf("FUZZ no-hung-calls: %s\n", timeouts == 0 ? "PASS" : "FAIL");
    printf("FUZZ info: %u messages, %u accepted, %u refused, %u hung\n", n, accepted, refused, timeouts);
    return !(k && timeouts == 0);
}
