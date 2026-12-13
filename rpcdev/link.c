#define _POSIX_C_SOURCE 200809L
#include "link.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define RPC_FRAME_MS 10000
#define FRAME_MAX (QCEL_RPC_HDR + QCEL_RPC_MAX_PAYLOAD + QCEL_RPC_TAG)

static void hmac(const uint8_t *key, const uint8_t *a, size_t an, uint8_t out[32])
{
    unsigned n = 32;
    HMAC(EVP_sha256(), key, 32, a, an, out, &n);
}

int rpc_key_load(const char *path, uint8_t key[32])
{
    struct stat st;
    char hex[80];
    ssize_t n;
    int fd = open(path, O_RDONLY | O_NOFOLLOW), i;
    if (fd < 0) return -errno;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077)) { close(fd); return -EACCES; }
    n = read(fd, hex, sizeof hex);
    close(fd);
    if (n == 65 && hex[64] == '\n') n = 64;
    if (n != 64) return -EINVAL;
    for (i = 0; i < 32; i++) {
        int v = 0, k;
        for (k = 0; k < 2; k++) {
            char c = hex[2 * i + k];
            int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (d < 0) return -EINVAL;
            v = v * 16 + d;
        }
        key[i] = (uint8_t)v;
    }
    return 0;
}

void rpc_link_init(rpc_link *l, int fd, const uint8_t key[32])
{
    memset(l, 0, sizeof *l);
    l->fd = fd;
    memcpy(l->key, key, 32);
}

void rpc_link_close(rpc_link *l)
{
    if (l->fd >= 0) close(l->fd);
    OPENSSL_cleanse(l->key, sizeof l->key); OPENSSL_cleanse(l->tx_key, sizeof l->tx_key); OPENSSL_cleanse(l->rx_key, sizeof l->rx_key);
    free(l->rbuf); free(l->wbuf);
    memset(l, 0, sizeof *l);
    l->fd = -1;
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Reads or writes exactly n bytes before the deadline. */
static int io_all(int fd, uint8_t *p, size_t n, int64_t deadline, int writing)
{
    while (n) {
        struct pollfd pf = { fd, writing ? POLLOUT : POLLIN, 0 };
        int64_t left = deadline - now_ms();
        ssize_t r;
        if (left <= 0) return -ETIMEDOUT;
        r = poll(&pf, 1, left > 1000000 ? 1000000 : (int)left);
        if (r < 0) { if (errno == EINTR) continue; return -errno; }
        if (r == 0) continue;
        r = writing ? send(fd, p, n, MSG_NOSIGNAL) : recv(fd, p, n, 0);
        if (r < 0) { if (errno == EINTR || errno == EAGAIN) continue; return errno == EPIPE ? -ECONNRESET : -errno; }
        if (r == 0) return -ECONNRESET;
        p += r; n -= (size_t)r;
    }
    return 0;
}

static int bufs(rpc_link *l)
{
    if (!l->rbuf) l->rbuf = malloc(FRAME_MAX);
    if (!l->wbuf) l->wbuf = malloc(FRAME_MAX);
    return l->rbuf && l->wbuf ? 0 : -ENOMEM;
}

int rpc_link_send3(rpc_link *l, uint16_t type, const uint8_t *a, uint32_t an, const uint8_t *b, uint32_t bn, const uint8_t *c, uint32_t cn, int timeout_ms)
{
    int rc;
    uint64_t total = (uint64_t)an + bn + cn;
    uint32_t len;
    if (total > QCEL_RPC_MAX_PAYLOAD || (an && !a) || (bn && !b) || (cn && !c)) return -EMSGSIZE;
    len = (uint32_t)total;
    if ((rc = bufs(l)) != 0) return rc;
    qcel_rpc_hdr_pack(l->wbuf, type, len, l->tx_seq);
    if (an) memcpy(l->wbuf + QCEL_RPC_HDR, a, an);
    if (bn) memcpy(l->wbuf + QCEL_RPC_HDR + an, b, bn);
    if (cn) memcpy(l->wbuf + QCEL_RPC_HDR + an + bn, c, cn);
    hmac(l->secure ? l->tx_key : l->key, l->wbuf, QCEL_RPC_HDR + len, l->wbuf + QCEL_RPC_HDR + len);
    rc = io_all(l->fd, l->wbuf, QCEL_RPC_HDR + len + QCEL_RPC_TAG, now_ms() + timeout_ms, 1);
    if (rc == 0) l->tx_seq++;
    return rc;
}

int rpc_link_recv(rpc_link *l, uint16_t want_type, uint32_t max_len, const uint8_t **payload, uint32_t *len, int timeout_ms)
{
    int64_t deadline;
    uint8_t tag[32];
    uint16_t type;
    uint32_t n;
    uint64_t seq;
    int rc;
    if ((rc = bufs(l)) != 0) return rc;
    {   /* idle: nothing has arrived yet, so nothing is consumed and the caller may simply ask again */
        struct pollfd pf = { l->fd, POLLIN, 0 };
        int r;
        do r = poll(&pf, 1, timeout_ms); while (r < 0 && errno == EINTR);
        if (r < 0) return -errno;
        if (r == 0) return -EAGAIN;
    }
    deadline = now_ms() + RPC_FRAME_MS;            /* once a frame has begun, it must finish: a stall is fatal */
    if ((rc = io_all(l->fd, l->rbuf, QCEL_RPC_HDR, deadline, 0)) != 0) return rc;
    if (qcel_rpc_hdr_parse(l->rbuf, &type, &n, &seq) != 0) return -EPROTO;
    if (n > max_len) return -EMSGSIZE;                                  /* before any payload is read */
    if ((rc = io_all(l->fd, l->rbuf + QCEL_RPC_HDR, (size_t)n + QCEL_RPC_TAG, deadline, 0)) != 0) return rc;
    hmac(l->secure ? l->rx_key : l->key, l->rbuf, QCEL_RPC_HDR + n, tag);
    if (CRYPTO_memcmp(tag, l->rbuf + QCEL_RPC_HDR + n, 32) != 0) return -EPROTO;     /* constant time */
    if (seq != l->rx_seq) return -EPROTO;
    l->rx_seq++;
    if (type != want_type) return -EBADMSG;
    *payload = l->rbuf + QCEL_RPC_HDR; *len = n;
    return 0;
}

static void proof(const uint8_t *key, const char *label, const uint8_t *a, const uint8_t *b, uint8_t out[32])
{
    uint8_t m[64];
    size_t ll = strlen(label);
    memcpy(m, label, ll); memcpy(m + ll, a, QCEL_RPC_NONCE); memcpy(m + ll + QCEL_RPC_NONCE, b, QCEL_RPC_NONCE);
    hmac(key, m, ll + 2 * QCEL_RPC_NONCE, out);
}

static void session(rpc_link *l, const uint8_t *nr, const uint8_t *np, int host)
{
    uint8_t p2h[32], h2p[32];
    proof(l->key, "qcel-rpc-v1 p2h", nr, np, p2h);
    proof(l->key, "qcel-rpc-v1 h2p", nr, np, h2p);
    memcpy(l->tx_key, host ? h2p : p2h, 32); memcpy(l->rx_key, host ? p2h : h2p, 32);
    l->secure = 1;
}

int rpc_link_send(rpc_link *l, uint16_t type, const uint8_t *payload, uint32_t len, int timeout_ms)
{
    return rpc_link_send3(l, type, payload, len, NULL, 0, NULL, 0, timeout_ms);
}

int rpc_link_accept(rpc_link *l, int timeout_ms)
{
    uint8_t nr[QCEL_RPC_NONCE], want[32], hostproof[32];
    const uint8_t *p;
    uint32_t n;
    int rc;
    if (RAND_bytes(nr, sizeof nr) != 1) return -EIO;
    if ((rc = rpc_link_send(l, QCEL_RPC_HELLO, nr, sizeof nr, timeout_ms)) != 0) return rc;
    if ((rc = rpc_link_recv(l, QCEL_RPC_AUTH, QCEL_RPC_NONCE + 32, &p, &n, timeout_ms)) != 0) return rc == -EBADMSG ? -EPROTO : rc == -EAGAIN ? -ETIMEDOUT : rc;
    if (n != QCEL_RPC_NONCE + 32) return -EPROTO;
    proof(l->key, "qcel-rpc-v1 plugin", nr, p, want);
    if (CRYPTO_memcmp(want, p + QCEL_RPC_NONCE, 32) != 0) return -EACCES;
    proof(l->key, "qcel-rpc-v1 host", p, nr, hostproof);
    if ((rc = rpc_link_send(l, QCEL_RPC_READY, hostproof, 32, timeout_ms)) != 0) return rc;   /* still under the long-term key */
    session(l, nr, p, 1);
    return 0;
}

int rpc_link_connect(rpc_link *l, int timeout_ms)
{
    uint8_t np[QCEL_RPC_NONCE], auth[QCEL_RPC_NONCE + 32], want[32];
    uint8_t nr[QCEL_RPC_NONCE];
    const uint8_t *p;
    uint32_t n;
    int rc;
    if (RAND_bytes(np, sizeof np) != 1) return -EIO;
    if ((rc = rpc_link_recv(l, QCEL_RPC_HELLO, QCEL_RPC_NONCE, &p, &n, timeout_ms)) != 0) return rc == -EBADMSG ? -EPROTO : rc == -EAGAIN ? -ETIMEDOUT : rc;
    if (n != QCEL_RPC_NONCE) return -EPROTO;
    memcpy(nr, p, sizeof nr);
    memcpy(auth, np, sizeof np);
    proof(l->key, "qcel-rpc-v1 plugin", nr, np, auth + QCEL_RPC_NONCE);
    if ((rc = rpc_link_send(l, QCEL_RPC_AUTH, auth, sizeof auth, timeout_ms)) != 0) return rc;
    if ((rc = rpc_link_recv(l, QCEL_RPC_READY, 32, &p, &n, timeout_ms)) != 0) return rc == -EBADMSG ? -EPROTO : rc == -EAGAIN ? -ETIMEDOUT : rc;
    proof(l->key, "qcel-rpc-v1 host", np, nr, want);
    if (n != 32 || CRYPTO_memcmp(want, p, 32) != 0) return -EACCES;
    session(l, nr, np, 0);
    return 0;
}

int rpc_tcp_listen(const char *ip, unsigned port, unsigned *bound_port)
{
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    int fd, one = 1;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
    if (port > 65535 || inet_pton(AF_INET, ip, &a.sin_addr) != 1) return -EINVAL;
    if ((ntohl(a.sin_addr.s_addr) >> 24) != 127) return -EACCES;           /* loopback only: nothing else may reach a dev server */
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -errno;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || listen(fd, 1) != 0 || getsockname(fd, (struct sockaddr *)&a, &al) != 0) { int e = errno; close(fd); return -e; }
    if (bound_port) *bound_port = ntohs(a.sin_port);
    return fd;
}

int rpc_tcp_connect(const char *ip, unsigned port, int timeout_ms)
{
    struct sockaddr_in a;
    struct pollfd pf;
    int fd, fl, err = 0, one = 1;
    socklen_t el = sizeof err;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
    if (port == 0 || port > 65535 || inet_pton(AF_INET, ip, &a.sin_addr) != 1) return -EINVAL;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -errno;
    fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0 && errno != EINPROGRESS) { int e = errno; close(fd); return -e; }
    pf.fd = fd; pf.events = POLLOUT; pf.revents = 0;
    if (poll(&pf, 1, timeout_ms) != 1) { close(fd); return -ETIMEDOUT; }
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0 || err) { close(fd); return -(err ? err : EIO); }
    fcntl(fd, F_SETFL, fl);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return fd;
}
