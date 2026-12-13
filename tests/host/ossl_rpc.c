/* The rpc-accel link treated as hostile, from both sides. Needs libcrypto (the Makefile skips this test without it) and the
   built host process: ossl_rpc PATH_TO_qcel-rpcd. Throwaway key made at run time, nothing stored. Loopback only.
   Part 1: a real qcel-rpcd attacked by a hostile client (wrong key, replay, skipped sequence, bad tag, oversize length,
           malformed job); it must drop the connection every time and keep serving the next honest client.
   Part 2: the plug-in's client logic attacked by a scripted hostile host that holds the right key and lies in its results. */
#define _POSIX_C_SOURCE 200809L
#include "../../core/refops.h"
#include "../../lib/include/qcel/qcel.h"
#include "../../rpcdev/client.h"
#include <errno.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static void usleep_(unsigned us) { struct timespec t = { us / 1000000, (long)(us % 1000000) * 1000 }; nanosleep(&t, NULL); }
#define usleep usleep_

static uint8_t key[32], wrong[32];
static char keyfile[64];

/* ---- sealing arbitrary frames, to lie in ways the honest code never does ---- */
static void raw_frame(rpc_link *l, uint8_t *out, size_t *n, uint16_t type, const uint8_t *p, uint32_t len, uint64_t seq, const uint8_t *k, int corrupt_tag)
{
    unsigned tl = 32;
    qcel_rpc_hdr_pack(out, type, len, seq);
    if (len) memcpy(out + QCEL_RPC_HDR, p, len);
    HMAC(EVP_sha256(), k, 32, out, QCEL_RPC_HDR + len, out + QCEL_RPC_HDR + len, &tl);
    if (corrupt_tag) out[QCEL_RPC_HDR + len + 5] ^= 1;
    *n = QCEL_RPC_HDR + len + QCEL_RPC_TAG;
    (void)l;
}
static void raw_send(rpc_link *l, const uint8_t *f, size_t n) { CHECK(send(l->fd, f, n, MSG_NOSIGNAL) == (ssize_t)n); }

/* has the other end dropped us? (it must within a moment of a violation) */
static int dropped(rpc_link *l)
{
    const uint8_t *p;
    uint32_t n;
    int rc, tries;
    for (tries = 0; tries < 5; tries++) {
        rc = rpc_link_recv(l, QCEL_RPC_RESULT, 1u << 24, &p, &n, 500);
        if (getenv("RPCT_DEBUG")) fprintf(stderr, "dropped? rc=%d\n", rc);
        if (rc == -ECONNRESET || rc == -EPROTO || rc == -EBADMSG) return 1;
        if (rc == 0) continue;                    /* an answer to an earlier honest job: keep reading */
    }
    return 0;
}

static qcel_job gemm_job(void)
{
    qcel_job j;
    memset(&j, 0, sizeof j);
    j.op = QCEL_OP_GEMM; j.d[0] = 3; j.d[1] = 2; j.d[2] = 4; j.in_len = 12; j.wt_len = 8; j.out_len = 6;
    return j;
}

/* ---- part 1 ---- */
static pid_t start_rpcd(const char *path, unsigned *port)
{
    int pfd[2];
    pid_t pid;
    char line[128];
    size_t n = 0;
    CHECK(pipe(pfd) == 0);
    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        dup2(pfd[1], 1); close(pfd[0]); close(pfd[1]);
        { int nul = open("/dev/null", O_WRONLY); if (nul >= 0) { dup2(nul, 2); close(nul); } }
        execl(path, path, "--listen", "127.0.0.1:0", "--key", keyfile, (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    while (n < sizeof line - 1 && read(pfd[0], line + n, 1) == 1 && line[n] != '\n') n++;
    line[n] = '\0';
    close(pfd[0]);
    CHECK(sscanf(line, "listening on 127.0.0.1:%u", port) == 1);
    return pid;
}

static int open_to(unsigned port, rpc_link *l, const uint8_t *k)
{
    int fd = rpc_tcp_connect("127.0.0.1", port, 2000);
    CHECK(fd >= 0);
    rpc_link_init(l, fd, k);
    return rpc_link_connect(l, 3000);
}

static void honest_job(unsigned port, uint32_t id, int expect_bad)
{
    rpc_client c;
    qcel_rpc_job j;
    uint8_t in[12], wt[8], want[6];
    uint32_t rid, len;
    uint16_t st;
    const uint8_t *d;
    unsigned i;
    CHECK(rpc_client_open(&c, "127.0.0.1", port, key, 3000) == 0);
    memset(&j, 0, sizeof j);
    j.job_id = id; j.job = gemm_job();
    for (i = 0; i < 12; i++) in[i] = (uint8_t)(i * 37 + 11);
    for (i = 0; i < 8; i++) wt[i] = (uint8_t)(i * 53 + 5);
    if (expect_bad) j.job.wt_len = 8, j.job.out_len = 7;                                   /* the host must say BADDESC */
    CHECK(rpc_client_submit(&c, &j, in, wt, 3000) == 0);
    CHECK(rpc_client_recv(&c, 5000, &rid, &st, &d, &len) == 0 && rid == id);
    if (expect_bad) CHECK(st == 1 && len == 0);
    else {
        CHECK(st == 0 && len == 6 && qcel_ref_run(&j.job, (int8_t *)in, (int8_t *)wt, (int8_t *)want) == 0 && memcmp(want, d, 6) == 0);
    }
    rpc_client_close(&c);
}

static void part1(const char *rpcd)
{
    unsigned port;
    pid_t pid = start_rpcd(rpcd, &port);
    rpc_link l;
    uint8_t f[QCEL_RPC_HDR + QCEL_RPC_JOB_META + 20 + QCEL_RPC_TAG], meta[QCEL_RPC_JOB_META + 20];
    size_t fn;
    qcel_rpc_job j;
    unsigned i;

    honest_job(port, 1, 0);
    honest_job(port, 2, 1);                                                                    /* a bad descriptor is answered, not fatal */

    /* wrong key: refused, and the host stays up */
    CHECK(open_to(port, &l, wrong) != 0);
    rpc_link_close(&l);
    honest_job(port, 3, 0);

    /* garbage instead of a handshake */
    {   uint8_t g[200]; int fd = rpc_tcp_connect("127.0.0.1", port, 2000); CHECK(fd >= 0);
        RAND_bytes(g, sizeof g); (void)!send(fd, g, sizeof g, MSG_NOSIGNAL); usleep(300000);
        rpc_link_init(&l, fd, key); CHECK(dropped(&l)); rpc_link_close(&l); }
    honest_job(port, 4, 0);

    memset(&j, 0, sizeof j); j.job_id = 9; j.job = gemm_job();
    CHECK(qcel_rpc_job_pack(&j, meta, sizeof meta) == QCEL_RPC_JOB_META);
    for (i = 0; i < 20; i++) meta[QCEL_RPC_JOB_META + i] = (uint8_t)i;

    /* replay: the very frame that was answered, sent again */
    CHECK(open_to(port, &l, key) == 0);
    raw_frame(&l, f, &fn, QCEL_RPC_JOB, meta, sizeof meta, l.tx_seq, l.tx_key, 0);
    raw_send(&l, f, fn); l.tx_seq++;
    { const uint8_t *p; uint32_t n; CHECK(rpc_link_recv(&l, QCEL_RPC_RESULT, 1u << 20, &p, &n, 3000) == 0); }
    raw_send(&l, f, fn);
    CHECK(dropped(&l)); rpc_link_close(&l);
    honest_job(port, 5, 0);

    /* a skipped sequence number */
    CHECK(open_to(port, &l, key) == 0);
    raw_frame(&l, f, &fn, QCEL_RPC_JOB, meta, sizeof meta, l.tx_seq + 1, l.tx_key, 0);
    raw_send(&l, f, fn);
    CHECK(dropped(&l)); rpc_link_close(&l);
    honest_job(port, 6, 0);

    /* one wrong bit in the tag */
    CHECK(open_to(port, &l, key) == 0);
    raw_frame(&l, f, &fn, QCEL_RPC_JOB, meta, sizeof meta, l.tx_seq, l.tx_key, 1);
    raw_send(&l, f, fn);
    CHECK(dropped(&l)); rpc_link_close(&l);

    /* sealed with the other direction's key: a reflected frame is not accepted */
    CHECK(open_to(port, &l, key) == 0);
    raw_frame(&l, f, &fn, QCEL_RPC_JOB, meta, sizeof meta, l.tx_seq, l.rx_key, 0);
    raw_send(&l, f, fn);
    CHECK(dropped(&l)); rpc_link_close(&l);

    /* sealed with the pre-shared key itself instead of the session key */
    CHECK(open_to(port, &l, key) == 0);
    raw_frame(&l, f, &fn, QCEL_RPC_JOB, meta, sizeof meta, l.tx_seq, key, 0);
    raw_send(&l, f, fn);
    CHECK(dropped(&l)); rpc_link_close(&l);

    /* a header that claims more than the cap: dropped before any payload is read (none is ever sent) */
    CHECK(open_to(port, &l, key) == 0);
    { uint8_t h[QCEL_RPC_HDR]; qcel_rpc_hdr_pack(h, QCEL_RPC_JOB, QCEL_RPC_MAX_PAYLOAD, l.tx_seq); h[11] = 0x7f;   /* len ~ 2 GiB */
      raw_send(&l, h, sizeof h); }
    CHECK(dropped(&l)); rpc_link_close(&l);

    /* an authentic but malformed job: job id 0, and a payload shorter than its own meta */
    CHECK(open_to(port, &l, key) == 0);
    memset(&j, 0, sizeof j); j.job_id = 5; j.job = gemm_job();
    CHECK(qcel_rpc_job_pack(&j, meta, sizeof meta) == QCEL_RPC_JOB_META);
    memset(meta, 0, 4);
    raw_frame(&l, f, &fn, QCEL_RPC_JOB, meta, QCEL_RPC_JOB_META + 20, l.tx_seq, l.tx_key, 0);
    raw_send(&l, f, fn);
    CHECK(dropped(&l)); rpc_link_close(&l);
    CHECK(open_to(port, &l, key) == 0);
    raw_frame(&l, f, &fn, QCEL_RPC_JOB, meta, 10, l.tx_seq, l.tx_key, 0);
    raw_send(&l, f, fn);
    CHECK(dropped(&l)); rpc_link_close(&l);

    /* a frame type the host never accepts from a client */
    CHECK(open_to(port, &l, key) == 0);
    raw_frame(&l, f, &fn, QCEL_RPC_RESULT, meta, QCEL_RPC_RES_META, l.tx_seq, l.tx_key, 0);
    raw_send(&l, f, fn);
    CHECK(dropped(&l)); rpc_link_close(&l);

    honest_job(port, 7, 0);                         /* after all of that, the host still serves an honest client */
    kill(pid, SIGTERM); waitpid(pid, NULL, 0);
}

/* ---- part 2: a hostile host holding the right key ---- */
enum { H_GOOD, H_UNKNOWN_ID, H_DUPLICATE, H_SHORT, H_LONG, H_DMA_STATUS, H_BAD_TAG, H_REPLAY, H_SKIP_SEQ, H_HUGE_LEN, H_RESERVED, H_DATA_ON_FAIL, H_WRONG_KEY, H_OK_FAIL_ZERO };

static void fake_host(int lfd, int scenario)
{
    rpc_link l;
    const uint8_t *p, *in, *wt;
    uint32_t n;
    qcel_rpc_job j;
    uint8_t body[QCEL_RPC_RES_META + 64], f[QCEL_RPC_HDR + QCEL_RPC_RES_META + 64 + QCEL_RPC_TAG];
    size_t fn, bl;
    int fd = accept(lfd, NULL, NULL);
    rpc_link_init(&l, fd, scenario == H_WRONG_KEY ? wrong : key);
    if (rpc_link_accept(&l, 3000) != 0) _exit(0);
    if (rpc_link_recv(&l, QCEL_RPC_JOB, QCEL_RPC_MAX_PAYLOAD, &p, &n, 3000) != 0 || qcel_rpc_job_parse(p, n, &j, &in, &wt) != 0) _exit(0);
    memset(body, 0xAB, sizeof body);
    bl = qcel_rpc_result_pack(j.job_id, 0, 6, body, sizeof body) + 6;
    switch (scenario) {
    case H_GOOD: rpc_link_send(&l, QCEL_RPC_RESULT, body, (uint32_t)bl, 3000); break;
    case H_UNKNOWN_ID: qcel_rpc_result_pack(j.job_id + 1, 0, 6, body, sizeof body); rpc_link_send(&l, QCEL_RPC_RESULT, body, (uint32_t)bl, 3000); break;
    case H_DUPLICATE: rpc_link_send(&l, QCEL_RPC_RESULT, body, (uint32_t)bl, 3000); rpc_link_send(&l, QCEL_RPC_RESULT, body, (uint32_t)bl, 3000); break;
    case H_SHORT: bl = qcel_rpc_result_pack(j.job_id, 0, 5, body, sizeof body) + 5; rpc_link_send(&l, QCEL_RPC_RESULT, body, (uint32_t)bl, 3000); break;
    case H_LONG: bl = qcel_rpc_result_pack(j.job_id, 0, 7, body, sizeof body) + 7; rpc_link_send(&l, QCEL_RPC_RESULT, body, (uint32_t)bl, 3000); break;
    case H_DMA_STATUS: qcel_rpc_result_pack(j.job_id, QCEL_E_DMA, 0, body, sizeof body); rpc_link_send(&l, QCEL_RPC_RESULT, body, QCEL_RPC_RES_META, 3000); break;
    case H_RESERVED: body[6] = 1; rpc_link_send(&l, QCEL_RPC_RESULT, body, (uint32_t)bl, 3000); break;
    case H_DATA_ON_FAIL: body[4] = 1; rpc_link_send(&l, QCEL_RPC_RESULT, body, (uint32_t)bl, 3000); break;
    case H_OK_FAIL_ZERO: qcel_rpc_result_pack(j.job_id, 1, 0, body, sizeof body); rpc_link_send(&l, QCEL_RPC_RESULT, body, QCEL_RPC_RES_META, 3000); break;
    case H_BAD_TAG: raw_frame(&l, f, &fn, QCEL_RPC_RESULT, body, (uint32_t)bl, l.tx_seq, l.tx_key, 1); raw_send(&l, f, fn); break;
    case H_REPLAY: rpc_link_send(&l, QCEL_RPC_RESULT, body, (uint32_t)bl, 3000);
                   raw_frame(&l, f, &fn, QCEL_RPC_RESULT, body, (uint32_t)bl, l.tx_seq - 1, l.tx_key, 0); raw_send(&l, f, fn); break;
    case H_SKIP_SEQ: raw_frame(&l, f, &fn, QCEL_RPC_RESULT, body, (uint32_t)bl, l.tx_seq + 1, l.tx_key, 0); raw_send(&l, f, fn); break;
    case H_HUGE_LEN: { uint8_t h[QCEL_RPC_HDR]; qcel_rpc_hdr_pack(h, QCEL_RPC_RESULT, QCEL_RPC_MAX_PAYLOAD, l.tx_seq); raw_send(&l, h, sizeof h); } break;
    default: break;
    }
    usleep(500000);
    _exit(0);
}

static int hostile_host(int scenario, int second_recv, int *first_rc)
{
    unsigned port;
    int lfd = rpc_tcp_listen("127.0.0.1", 0, &port), rc;
    pid_t pid;
    rpc_client c;
    qcel_rpc_job j;
    uint8_t in[12] = { 0 }, wt[8] = { 0 };
    uint32_t id, len;
    uint16_t st;
    const uint8_t *d;
    CHECK(lfd >= 0);
    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) fake_host(lfd, scenario);
    close(lfd);
    rc = rpc_client_open(&c, "127.0.0.1", port, key, 3000);
    if (rc != 0) { waitpid(pid, NULL, 0); *first_rc = rc; return rc; }
    memset(&j, 0, sizeof j); j.job_id = 41; j.job = gemm_job();
    CHECK(rpc_client_submit(&c, &j, in, wt, 3000) == 0);
    *first_rc = rpc_client_recv(&c, 3000, &id, &st, &d, &len);
    if (*first_rc == 0 && scenario == H_GOOD) CHECK(id == 41 && st == 0 && len == 6 && d[0] == 0xAB);
    rc = *first_rc;
    if (second_recv) rc = rpc_client_recv(&c, 1500, &id, &st, &d, &len);
    rpc_client_close(&c);
    waitpid(pid, NULL, 0);
    return rc;
}

static void part2(void)
{
    int first;
    CHECK(hostile_host(H_GOOD, 0, &first) == 0);
    CHECK(hostile_host(H_UNKNOWN_ID, 0, &first) == -EPROTO);
    CHECK(hostile_host(H_DUPLICATE, 1, &first) == -EPROTO && first == 0);        /* the first answer was fine; the repeat is not */
    CHECK(hostile_host(H_SHORT, 0, &first) == -EPROTO);
    CHECK(hostile_host(H_LONG, 0, &first) == -EPROTO);
    CHECK(hostile_host(H_DMA_STATUS, 0, &first) == -EPROTO);                     /* the host cannot claim a device status */
    CHECK(hostile_host(H_RESERVED, 0, &first) == -EPROTO);
    CHECK(hostile_host(H_DATA_ON_FAIL, 0, &first) == -EPROTO);
    CHECK(hostile_host(H_BAD_TAG, 0, &first) == -EPROTO);
    CHECK(hostile_host(H_REPLAY, 1, &first) == -EPROTO && first == 0);
    CHECK(hostile_host(H_SKIP_SEQ, 0, &first) == -EPROTO);
    CHECK(hostile_host(H_HUGE_LEN, 0, &first) == -EMSGSIZE || first == -EPROTO);
    CHECK(hostile_host(H_WRONG_KEY, 0, &first) != 0);                            /* a host without the key is not talked to */
    {   int rc = hostile_host(H_OK_FAIL_ZERO, 0, &first); CHECK(rc == 0 && first == 0); }   /* a clean BADDESC is accepted */
}

int main(int argc, char **argv)
{
    FILE *f;
    unsigned i;
    CHECK(argc == 2);
    signal(SIGPIPE, SIG_IGN);
    RAND_bytes(key, 32); RAND_bytes(wrong, 32);
    snprintf(keyfile, sizeof keyfile, "/tmp/qcel-rpc-key-%d", (int)getpid());
    f = fopen(keyfile, "w");
    CHECK(f != NULL);
    for (i = 0; i < 32; i++) fprintf(f, "%02x", key[i]);
    fprintf(f, "\n");
    fclose(f);
    chmod(keyfile, 0600);
    {   uint8_t k2[32]; CHECK(rpc_key_load(keyfile, k2) == 0 && memcmp(k2, key, 32) == 0);
        chmod(keyfile, 0640); CHECK(rpc_key_load(keyfile, k2) == -EACCES);                 /* a key others can read is refused */
        chmod(keyfile, 0600); }
    part1(argv[1]);
    part2();
    unlink(keyfile);
    printf("rpc link: ok (hostile client: wrong key, garbage, replay, skipped sequence, bad tag, reflected and pre-shared-key frames, oversize length, malformed jobs; hostile host: unknown, duplicate, short, long, device statuses, bad tag, replay, skipped sequence)\n");
    return 0;
}
