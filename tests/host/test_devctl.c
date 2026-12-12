#include "../../core/qcel_devctl.h"
#include "../../core/validator.h"
#include "../../lib/include/qcel/qcel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0xC0FFEE;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

static const uint32_t known[] = { DCMD_QCEL_VERSION, DCMD_QCEL_CAPS, DCMD_QCEL_IMPORT, DCMD_QCEL_RELEASE, DCMD_QCEL_SUBMIT,
                                  DCMD_QCEL_WAIT, DCMD_QCEL_POLL, DCMD_QCEL_CANCEL, DCMD_QCEL_STATS, DCMD_QCEL_SET_EVENT,
                                  DCMD_QCEL_CONFIG_GET, DCMD_QCEL_CONFIG_SET, DCMD_QCEL_ADMIT, DCMD_QCEL_CONTRACT, DCMD_QCEL_SHED,
                                  DCMD_QCEL_AT_RISK, DCMD_QCEL_SUBSCRIBE, DCMD_QCEL_THERMAL_GET, DCMD_QCEL_PROFILE_SET, DCMD_QCEL_PROFILE_CLEAR };

/* One decode on exactly-sized buffers, so a sanitizer sees any read past what was received. */
static int decode_once(uint32_t dcmd, uint64_t claimed, uint64_t received, uint64_t room, int hooks, struct qcel_devctl_out *o)
{
    struct qcel_devctl_in in;
    uint8_t *buf = NULL;
    int rc;
    size_t n = received > 256 ? 256 : (size_t)received;
    if (n) { buf = malloc(n); CHECK(buf); for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)rnd(); }
    if (n >= 8 && (rnd() & 1)) { /* often a plausible header, so the decode goes deeper */
        qcel_hdr h = { QCEL_ABI_MAJOR, (uint16_t)(rnd() & 3), (uint32_t)(dcmd >> 16 & 0x3fff) };
        if (rnd() & 1) h.size = (uint32_t)rnd();
        memcpy(buf, &h, sizeof h);
    }
    in.dcmd = dcmd; in.claimed = claimed; in.received = n; in.room = room; in.test_hooks = hooks;
    rc = qcel_devctl_decode(&in, buf, o);
    free(buf);
    return rc;
}

int main(void)
{
    struct qcel_devctl_out o;
    unsigned i, n, ok = 0, bad = 0, nosys = 0;

    /* every command at its current size with a full, correct payload is accepted */
    for (i = 0; i < sizeof known / sizeof known[0]; i++) {
        struct qcel_devctl_in in = { known[i], 0, 0, 4000, 0 };
        size_t size = (known[i] & 0x3fffffffu) >> 16;
        uint8_t buf[256] = { 0 };
        qcel_hdr h = { QCEL_ABI_MAJOR, QCEL_ABI_MINOR, (uint32_t)size };
        memcpy(buf, &h, sizeof h);
        in.claimed = in.received = size;
        CHECK(qcel_devctl_decode(&in, buf, &o) == QCEL_OK && o.size == size && o.cmd != QCEL_CMD_NONE);
        in.received = size - 1; /* short send */
        if (o.reads) CHECK(qcel_devctl_decode(&in, buf, &o) == QCEL_E_INVAL);
    }
    /* an unknown command is not an error of the payload */
    {   struct qcel_devctl_in in = { 0x80000000u | (16u << 16) | (0x05u << 8) | 0x77u, 16, 16, 4000, 0 };
        CHECK(qcel_devctl_decode(&in, "0123456789abcdef", &o) == QCEL_E_NOSPC);
        CHECK(qcel_devctl_decode(NULL, NULL, &o) == QCEL_E_INVAL);
    }

    for (n = 0; n < 1000000; n++) {
        uint32_t dcmd = (rnd() & 1) ? (uint32_t)rnd() : (known[rnd() % (sizeof known / sizeof known[0])] & ~0x3fff0000u) | ((uint32_t)(rnd() % 160) << 16);
        uint64_t claimed = rnd() % 300, received = rnd() % 300, room = (rnd() & 7) ? 4000 : rnd() % 200;
        int rc = decode_once(dcmd, claimed, received, room, (int)(rnd() & 1), &o);
        if (rc == QCEL_OK) {
            size_t sz = (dcmd & 0x3fffffffu) >> 16;
            ok++;
            CHECK(o.size == sz && o.size <= room && o.size <= qcel_devctl_max_payload() && claimed >= o.size);
            CHECK(!o.reads || received >= o.size);
            CHECK(o.cmd > QCEL_CMD_NONE && o.cmd <= QCEL_CMD_PROFILE_CLEAR);
        } else if (rc == QCEL_E_NOSPC) nosys++;
        else { CHECK(rc == QCEL_E_INVAL); bad++; }
    }
    CHECK(ok > 1000 && bad > 1000 && nosys > 1000);
    printf("devctl: ok (1000000 random messages: %u accepted, %u refused, %u unknown commands)\n", ok, bad, nosys);
    return 0;
}
