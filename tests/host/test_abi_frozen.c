/* ABI 1.1 freeze: every size, field offset and command number is spelled out as a literal. */
#include "../../lib/include/qcel/qcel.h"
#include <stdio.h>

#define SZ(t, n) QCEL_STATIC_ASSERT(sz_##t, sizeof(t) == (n))
#define OFF(t, f, n) QCEL_STATIC_ASSERT(off_##t##_##f, offsetof(t, f) == (n))

SZ(qcel_hdr, 8);
SZ(qcel_version_t, 16);   OFF(qcel_version_t, driver_major, 8); OFF(qcel_version_t, driver_minor, 10); OFF(qcel_version_t, server_pid, 12);
SZ(qcel_caps_t, 72);
OFF(qcel_caps_t, ops, 8); OFF(qcel_caps_t, queue_depth, 12); OFF(qcel_caps_t, max_job_cycles, 16); OFF(qcel_caps_t, blocking_cycles, 24);
OFF(qcel_caps_t, blocking_model_ns, 32); OFF(qcel_caps_t, macs_per_cycle, 40); OFF(qcel_caps_t, dma_bytes_per_cycle, 44);
OFF(qcel_caps_t, job_overhead, 48); OFF(qcel_caps_t, sram_bytes, 52); OFF(qcel_caps_t, refetch_factor, 56);
OFF(qcel_caps_t, confine_mode, 60); OFF(qcel_caps_t, abi_features, 64);
SZ(qcel_import_t, 32);    OFF(qcel_import_t, shm_handle, 8); OFF(qcel_import_t, size, 16); OFF(qcel_import_t, flags, 24); OFF(qcel_import_t, buf_id, 28);
SZ(qcel_release_t, 16);   OFF(qcel_release_t, buf_id, 8);
SZ(qcel_wire_ref, 16);    OFF(qcel_wire_ref, buf_id, 0); OFF(qcel_wire_ref, len, 4); OFF(qcel_wire_ref, off, 8);
SZ(qcel_submit_t, 104);
OFF(qcel_submit_t, op, 8); OFF(qcel_submit_t, flags, 10); OFF(qcel_submit_t, reserved0, 12); OFF(qcel_submit_t, in, 16);
OFF(qcel_submit_t, wt, 32); OFF(qcel_submit_t, out, 48); OFF(qcel_submit_t, dims, 64); OFF(qcel_submit_t, job_id, 88); OFF(qcel_submit_t, est_cycles, 96);
SZ(qcel_wait_t, 64);
OFF(qcel_wait_t, job_id, 8); OFF(qcel_wait_t, timeout_ns, 16); OFF(qcel_wait_t, status, 24); OFF(qcel_wait_t, cycles, 32);
OFF(qcel_wait_t, wait_cycles, 40); OFF(qcel_wait_t, done_seq, 48); OFF(qcel_wait_t, queue_jumps, 56);
SZ(qcel_poll_t, 24);      OFF(qcel_poll_t, job_id, 8); OFF(qcel_poll_t, state, 16);
SZ(qcel_cancel_t, 16);    OFF(qcel_cancel_t, job_id, 8);
SZ(qcel_stats_t, 136);
OFF(qcel_stats_t, contexts, 8); OFF(qcel_stats_t, buffers, 12); OFF(qcel_stats_t, queued, 16); OFF(qcel_stats_t, running, 20);
OFF(qcel_stats_t, jobs_done, 24); OFF(qcel_stats_t, jobs_failed, 32); OFF(qcel_stats_t, faults, 40); OFF(qcel_stats_t, resets, 48);
OFF(qcel_stats_t, kills, 56); OFF(qcel_stats_t, n_prio, 64); OFF(qcel_stats_t, irqs_spurious, 68); OFF(qcel_stats_t, queued_by_prio, 72);

/* Completion statuses and ops */
QCEL_STATIC_ASSERT(st_ok, QCEL_E_OK == 0 && QCEL_E_BADDESC == 1 && QCEL_E_DMA == 2 && QCEL_E_BUDGET == 3 && QCEL_E_RESET == 4 && QCEL_E_CTX_KILLED == 5);
QCEL_STATIC_ASSERT(ops, QCEL_OP_GEMM_INT8 == 1 && QCEL_OP_CONV_INT8 == 2 && QCEL_OP_RELU_INT8 == 3);
QCEL_STATIC_ASSERT(abi, QCEL_ABI_MAJOR == 1 && QCEL_ABI_MINOR == 2);

/* Command numbers as the host shim encodes them: direction bits | size << 16 | class 0x05 << 8 | command */
QCEL_STATIC_ASSERT(c_version, DCMD_QCEL_VERSION == 0x401005C0u);
QCEL_STATIC_ASSERT(c_caps, DCMD_QCEL_CAPS == 0x404805C1u);
QCEL_STATIC_ASSERT(c_import, DCMD_QCEL_IMPORT == 0xC02005C2u);
QCEL_STATIC_ASSERT(c_release, DCMD_QCEL_RELEASE == 0x801005C3u);
QCEL_STATIC_ASSERT(c_submit, DCMD_QCEL_SUBMIT == 0xC06805C4u);
QCEL_STATIC_ASSERT(c_wait, DCMD_QCEL_WAIT == 0xC04005C5u);
QCEL_STATIC_ASSERT(c_poll, DCMD_QCEL_POLL == 0xC01805C6u);
QCEL_STATIC_ASSERT(c_cancel, DCMD_QCEL_CANCEL == 0x801005C7u);
QCEL_STATIC_ASSERT(c_stats, DCMD_QCEL_STATS == 0x408805C9u);
QCEL_STATIC_ASSERT(c_event, DCMD_QCEL_SET_EVENT == 0x804005C8u);

int main(void)
{
    printf("abi-frozen: ok (ABI 1.1 sizes, offsets and command numbers match their literals)\n");
    return 0;
}
