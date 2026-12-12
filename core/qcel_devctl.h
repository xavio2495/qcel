#ifndef QCEL_DEVCTL_H
#define QCEL_DEVCTL_H

#include <stddef.h>
#include <stdint.h>

/* Commands the server knows. */
enum {
    QCEL_CMD_NONE = 0, QCEL_CMD_VERSION, QCEL_CMD_CAPS, QCEL_CMD_IMPORT, QCEL_CMD_RELEASE, QCEL_CMD_SUBMIT,
    QCEL_CMD_WAIT, QCEL_CMD_POLL, QCEL_CMD_CANCEL, QCEL_CMD_STATS, QCEL_CMD_SET_EVENT, QCEL_CMD_TEST,
    QCEL_CMD_CONFIG_GET, QCEL_CMD_CONFIG_SET, QCEL_CMD_ADMIT, QCEL_CMD_CONTRACT, QCEL_CMD_SHED, QCEL_CMD_AT_RISK,
    QCEL_CMD_SUBSCRIBE, QCEL_CMD_THERMAL_GET, QCEL_CMD_PROFILE_SET, QCEL_CMD_PROFILE_CLEAR
};

/* What the transport tells us about one devctl message. All of it comes from the client. */
struct qcel_devctl_in {
    uint32_t dcmd;           /* the command word, direction and size included */
    uint64_t claimed;        /* the byte count the client says it sent */
    uint64_t received;       /* bytes actually present after the message header */
    uint64_t room;           /* bytes the receive buffer can hold after the header */
    int test_hooks;          /* the server was built with test hooks */
};

struct qcel_devctl_out {
    int cmd;                 /* QCEL_CMD_* */
    size_t size;             /* declared payload size, already checked */
    int reads;               /* the server parses the payload (as opposed to only replying with it) */
};

/* Decides whether a devctl may be acted on. payload points at `received` readable bytes (or is NULL).
   Returns QCEL_OK; QCEL_E_INVAL for a known command with a bad size, short send or bad header; or
   QCEL_E_NOSPC for a command that does not exist (the caller maps it to ENOSYS). Never reads beyond
   `received` bytes of payload. A command is matched without its size bits, so a client built against an
   older minor of the ABI (shorter structs) is accepted; the size must lie between the 1.0 size and the
   current one. */
int qcel_devctl_decode(const struct qcel_devctl_in *in, const void *payload, struct qcel_devctl_out *out);

/* Largest payload of any command, for the caller's local copy. */
size_t qcel_devctl_max_payload(void);

#endif
