#ifndef QCEL_RPCDEV_LINK_H
#define QCEL_RPCDEV_LINK_H

/* DEV ONLY. The authenticated link of the rpc-accel plug-in, used by both ends: the plug-in inside the server (built
   with -DQCEL_RPC_DEV) and the host process rpcdev/qcel-rpcd. POSIX sockets and OpenSSL's libcrypto, nothing else.

   The peer is treated as hostile, and so is the network between the two:
   - both ends prove they hold a pre-shared 32-byte key (nonces from each side, HMAC-SHA256 proofs bound to both), and every
     frame afterwards carries an HMAC-SHA256 tag under a per-direction session key derived from the key and both nonces;
   - frames carry a sequence number that must be exactly the next one, so a replayed, dropped, reordered or injected frame
     breaks the link;
   - a length is compared with the caller's cap before a single payload byte is read, and nothing is allocated from it.
   The link authenticates but does not encrypt: operands and results cross it in the clear. That is acceptable only because
   it is a development tool on a loopback or user-mode-network path; it is never built into the production server. */

#include <stddef.h>
#include <stdint.h>
#include "../core/rpc_proto.h"

typedef struct {
    int fd;
    uint8_t key[32], tx_key[32], rx_key[32];
    uint64_t tx_seq, rx_seq;
    int secure;                      /* handshake done: frames use the session keys */
    uint8_t *rbuf, *wbuf;            /* one whole frame each, allocated on first use */
} rpc_link;

/* The key file: 64 hex characters and an optional newline, a regular file owned by the caller with no group or world access.
   0 or a negative errno (-EACCES for wrong owner or mode, -EINVAL for contents). */
int rpc_key_load(const char *path, uint8_t key[32]);

void rpc_link_init(rpc_link *l, int fd, const uint8_t key[32]);
void rpc_link_close(rpc_link *l);        /* closes the socket, wipes keys, frees buffers */

/* Handshake. The listening side (host process) calls accept; the connecting side (plug-in) calls connect. 0 or a negative errno:
   -ETIMEDOUT, -ECONNRESET (peer closed), -EPROTO (bad frame, wrong proof, wrong sequence), -EACCES (the peer does not hold the key). */
int rpc_link_accept(rpc_link *l, int timeout_ms);
int rpc_link_connect(rpc_link *l, int timeout_ms);

/* Sends one frame. len at most QCEL_RPC_MAX_PAYLOAD. */
int rpc_link_send(rpc_link *l, uint16_t type, const uint8_t *payload, uint32_t len, int timeout_ms);
/* The same with the payload given in up to three pieces, copied once into the frame. */
int rpc_link_send3(rpc_link *l, uint16_t type, const uint8_t *a, uint32_t an, const uint8_t *b, uint32_t bn, const uint8_t *c, uint32_t cn, int timeout_ms);
/* Receives one frame of the expected type whose payload is at most max_len. *payload points into the link's buffer and stays
   valid until the next receive. Waits at most timeout_ms for a frame to START: -EAGAIN then, with nothing consumed. A frame that has started and stalls is fatal (-ETIMEDOUT). Errors as above, plus -EMSGSIZE for a length over max_len and -EBADMSG for a wrong type. */
int rpc_link_recv(rpc_link *l, uint16_t want_type, uint32_t max_len, const uint8_t **payload, uint32_t *len, int timeout_ms);

/* TCP helpers (IPv4). listen: also reports the port actually bound (for port 0). connect: waits at most timeout_ms. */
int rpc_tcp_listen(const char *ip, unsigned port, unsigned *bound_port);
int rpc_tcp_connect(const char *ip, unsigned port, int timeout_ms);

#endif
