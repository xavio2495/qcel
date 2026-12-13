#define _POSIX_C_SOURCE 200809L
/* DEV ONLY. The host side of the rpc-accel plug-in: a small Linux process that does the accelerator's INT8 operations on the
   CPU for jobs the plug-in sends over an authenticated link.
     qcel-rpcd --listen 127.0.0.1:PORT --key FILE [--once]
   Listens on loopback only (the QEMU user-mode network reaches the host's loopback at 10.0.2.2). One connection at a time.
   Everything that arrives is hostile: a frame that fails authentication or is out of sequence ends the connection, a job that
   is malformed ends it, and a job that is well formed but not a valid descriptor gets a BADDESC result.
   Results are labelled non-deterministic in time: nothing here models cycles. */
#include "link.h"
#include "../core/refops.h"
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define IO_MS 10000
static volatile sig_atomic_t stop;
static void on_term(int s) { (void)s; stop = 1; }

/* the same limits the plug-in publishes as its device limits: they bound this process's CPU per job */
static qcel_cost_params limits(void)
{
    qcel_cost_params p;
    memset(&p, 0, sizeof p);
    p.max_tensor_bytes = QCEL_RPC_DEV_MAX_TENSOR; p.max_dim = QCEL_RPC_DEV_MAX_DIM; p.max_macs = QCEL_RPC_DEV_MAX_MACS;
    return p;
}

static int serve(rpc_link *l)
{
    static uint8_t out[QCEL_RPC_RES_META + QCEL_RPC_MAX_TENSOR];
    qcel_cost_params lim = limits();
    unsigned jobs = 0;
    while (!stop) {
        const uint8_t *p, *in, *wt;
        uint32_t n;
        qcel_rpc_job j;
        int rc = rpc_link_recv(l, QCEL_RPC_JOB, QCEL_RPC_MAX_PAYLOAD, &p, &n, 1000);
        uint32_t olen = 0;
        uint16_t st = QCEL_RPC_OK;
        if (rc == -EAGAIN) continue;
        if (rc != 0) { fprintf(stderr, "qcel-rpcd: link ended after %u job(s): %s\n", jobs, rc == -ECONNRESET ? "peer closed" : strerror(-rc)); return rc; }
        if (qcel_rpc_job_parse(p, n, &j, &in, &wt) != 0) { fprintf(stderr, "qcel-rpcd: malformed job: closing\n"); return -EPROTO; }
        if (qcel_ref_check(&j.job, &lim) != 0) st = 1;
        else {
            if (qcel_ref_run(&j.job, (const int8_t *)in, (const int8_t *)wt, (int8_t *)(out + QCEL_RPC_RES_META)) != 0) st = 1;
            else olen = j.job.out_len;
        }
        qcel_rpc_result_pack(j.job_id, st, olen, out, sizeof out);
        rc = rpc_link_send(l, QCEL_RPC_RESULT, out, QCEL_RPC_RES_META + olen, IO_MS);
        if (rc != 0) { fprintf(stderr, "qcel-rpcd: send failed: %s\n", strerror(-rc)); return rc; }
        jobs++;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *listen_arg = NULL, *keyfile = NULL;
    char ip[64];
    unsigned port = 0, bound = 0;
    uint8_t key[32];
    int i, lfd, once = 0, rc;
    struct sigaction sa;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--listen") && i + 1 < argc) listen_arg = argv[++i];
        else if (!strcmp(argv[i], "--key") && i + 1 < argc) keyfile = argv[++i];
        else if (!strcmp(argv[i], "--once")) once = 1;
        else listen_arg = NULL, keyfile = NULL, i = argc;
    }
    if (!listen_arg || !keyfile || sscanf(listen_arg, "%63[0-9.]:%u", ip, &port) != 2) {
        fprintf(stderr, "usage: qcel-rpcd --listen 127.0.0.1:PORT --key FILE [--once]\n");
        return 2;
    }
    if ((rc = rpc_key_load(keyfile, key)) != 0) { fprintf(stderr, "qcel-rpcd: key file %s: %s\n", keyfile, strerror(-rc)); return 2; }
    lfd = rpc_tcp_listen(ip, port, &bound);
    if (lfd < 0) { fprintf(stderr, "qcel-rpcd: cannot listen on %s:%u: %s\n", ip, port, strerror(-lfd)); return 2; }
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL);
    printf("listening on %s:%u\n", ip, bound);
    fflush(stdout);
    while (!stop) {
        rpc_link l;
        int fd;
        fd = accept(lfd, NULL, NULL);
        if (fd < 0) { if (errno == EINTR) continue; break; }
        rpc_link_init(&l, fd, key);
        rc = rpc_link_accept(&l, 5000);
        if (rc != 0) fprintf(stderr, "qcel-rpcd: handshake refused: %s\n", rc == -EACCES ? "peer does not hold the key" : strerror(-rc));
        else { fprintf(stderr, "qcel-rpcd: peer authenticated\n"); (void)serve(&l); }
        rpc_link_close(&l);
        if (once) break;
    }
    close(lfd);
    memset(key, 0, sizeof key);
    return 0;
}
