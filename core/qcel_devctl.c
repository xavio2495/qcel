#include "qcel_devctl.h"
#include "validator.h"
#include "../lib/include/qcel/qcel.h"
#include <string.h>

#define MSG_MAX 4096u

/* Command word without the size bits: direction, class and command. */
#define DCMD_ID(d) ((uint32_t)(d) & 0xC000FFFFu)
#define DCMD_SIZE(d) (((uint32_t)(d) & 0x3FFFFFFFu) >> 16)

static const struct { uint32_t id; int cmd; size_t min, cur; int reads, hdr; } table[] = {
    { DCMD_ID(DCMD_QCEL_VERSION), QCEL_CMD_VERSION, sizeof(qcel_version_t), sizeof(qcel_version_t), 0, 0 },
    { DCMD_ID(DCMD_QCEL_CAPS), QCEL_CMD_CAPS, 64, sizeof(qcel_caps_t), 0, 0 },
    { DCMD_ID(DCMD_QCEL_IMPORT), QCEL_CMD_IMPORT, sizeof(qcel_import_t), sizeof(qcel_import_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_RELEASE), QCEL_CMD_RELEASE, sizeof(qcel_release_t), sizeof(qcel_release_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_SUBMIT), QCEL_CMD_SUBMIT, sizeof(qcel_submit_t), sizeof(qcel_submit_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_WAIT), QCEL_CMD_WAIT, 48, sizeof(qcel_wait_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_POLL), QCEL_CMD_POLL, sizeof(qcel_poll_t), sizeof(qcel_poll_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_CANCEL), QCEL_CMD_CANCEL, sizeof(qcel_cancel_t), sizeof(qcel_cancel_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_STATS), QCEL_CMD_STATS, sizeof(qcel_stats_t), sizeof(qcel_stats_t), 0, 0 },
    { DCMD_ID(DCMD_QCEL_SET_EVENT), QCEL_CMD_SET_EVENT, sizeof(QCEL_EVENT_T), sizeof(QCEL_EVENT_T), 1, 0 },
    { DCMD_ID(DCMD_QCEL_CONFIG_GET), QCEL_CMD_CONFIG_GET, sizeof(qcel_config_t), sizeof(qcel_config_t), 0, 0 },
    { DCMD_ID(DCMD_QCEL_CONFIG_SET), QCEL_CMD_CONFIG_SET, sizeof(qcel_config_t), sizeof(qcel_config_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_ADMIT), QCEL_CMD_ADMIT, sizeof(qcel_admit_t), sizeof(qcel_admit_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_CONTRACT), QCEL_CMD_CONTRACT, sizeof(qcel_contract_t), sizeof(qcel_contract_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_SHED), QCEL_CMD_SHED, sizeof(qcel_shed_t), sizeof(qcel_shed_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_AT_RISK), QCEL_CMD_AT_RISK, sizeof(qcel_atrisk_t), sizeof(qcel_atrisk_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_SUBSCRIBE), QCEL_CMD_SUBSCRIBE, sizeof(qcel_subscribe_t), sizeof(qcel_subscribe_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_THERMAL_GET), QCEL_CMD_THERMAL_GET, sizeof(qcel_thermal_t), sizeof(qcel_thermal_t), 0, 0 },
    { DCMD_ID(DCMD_QCEL_PROFILE_SET), QCEL_CMD_PROFILE_SET, sizeof(qcel_profile_t), sizeof(qcel_profile_t), 1, 1 },
    { DCMD_ID(DCMD_QCEL_PROFILE_CLEAR), QCEL_CMD_PROFILE_CLEAR, sizeof(qcel_hdr), sizeof(qcel_hdr), 1, 1 },
};

#define QCEL_TEST_ID (0x80000000u | (0x05u << 8) | 0xCFu)
#define QCEL_TEST_SIZE 24u /* sizeof(qcel_test_t): header, kind, reserved, arg */

size_t qcel_devctl_max_payload(void)
{
    size_t m = 0, i;
    for (i = 0; i < sizeof table / sizeof table[0]; i++) if (table[i].cur > m) m = table[i].cur;
    return m > QCEL_TEST_SIZE ? m : QCEL_TEST_SIZE;
}

int qcel_devctl_decode(const struct qcel_devctl_in *in, const void *payload, struct qcel_devctl_out *out)
{
    size_t size, i, min = 0, cur = 0;
    int cmd = QCEL_CMD_NONE, reads = 0, hdr = 0;

    if (!in || !out) return QCEL_E_INVAL;
    memset(out, 0, sizeof *out);
    size = DCMD_SIZE(in->dcmd);
    for (i = 0; i < sizeof table / sizeof table[0]; i++) {
        if (table[i].id != DCMD_ID(in->dcmd)) continue;
        cmd = table[i].cmd; min = table[i].min; cur = table[i].cur; reads = table[i].reads; hdr = table[i].hdr;
        break;
    }
    if (cmd == QCEL_CMD_NONE && in->test_hooks && DCMD_ID(in->dcmd) == QCEL_TEST_ID) {
        cmd = QCEL_CMD_TEST; min = cur = QCEL_TEST_SIZE; reads = 1; hdr = 1;
    }
    if (cmd == QCEL_CMD_NONE) return QCEL_E_NOSPC;

    if (size < min || size > cur) return QCEL_E_INVAL;
    if (size > in->room || size > MSG_MAX) return QCEL_E_INVAL;
    if (in->claimed < size) return QCEL_E_INVAL;
    if (reads && in->received < size) return QCEL_E_INVAL;
    if (hdr) {
        qcel_hdr h;
        if (!payload || in->received < sizeof h) return QCEL_E_INVAL;
        memcpy(&h, payload, sizeof h);
        if (h.size != size || h.abi_major != QCEL_ABI_MAJOR) return QCEL_E_INVAL;
    }
    out->cmd = cmd; out->size = size; out->reads = reads;
    return QCEL_OK;
}
