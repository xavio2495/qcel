<p align="center">
  <img src="media/qcel-banner.svg" alt="qcel: an open-source accelerator driver for QNX 8" width="720">
</p>

<div align="center">

# qcel

### **An open-source accelerator driver for QNX 8 that keeps the accelerator inside its own memory and serves programs in real-time priority order, tested on a simulated accelerator so anyone can build it without hardware.**

qcel confines the device's DMA with smmuman, orders jobs by the priority each client's message carries, and checks every change of operating mode against the deadlines programs declare.

[![License: Apache-2.0](https://img.shields.io/badge/License-Apache--2.0-3fcfaa?style=flat-square)](./LICENSE)
[![QNX SDP 8.0](https://img.shields.io/badge/QNX_SDP-8.0-222222?style=flat-square)](#try-it)
[![Docs: qcel.xavio.dev](https://img.shields.io/badge/Docs-qcel.xavio.dev-222222?style=flat-square)](https://qcel.xavio.dev)

**[Why](#why-it-matters)** · **[Try it](#try-it)** · **[How it works](#how-it-works)** · **[Feature → code → test](#feature--code--test)** · **[What is verified](#what-is-verified)** · **[Repository layout](#repository-layout)** · **[Development](#development)** · **[Contributing](#contributing)**

</div>

| | |
|---|---|
| **Docs** | https://qcel.xavio.dev |
| **Licence** | Apache-2.0 |
| **Platform** | QNX 8.0 on QEMU x86_64 (`q35` with `intel-iommu`); Arm on QEMU `virt` |
| **Test device** | simnpu, a QEMU PCIe NPU in a separate repository, GPL-2.0 |

> ### ⚠️ In development · tested on a simulated accelerator
> qcel is under active development and has been run on a simulated accelerator only.

**qcel** (read: *Q-cell*) is a PCIe accelerator driver for QNX 8, written as a resource manager with the Driver Development Kit. Programs reach it through one stable ABI, `libqcel` and `/dev/qcel/N`: open the device, import a buffer, submit a job, wait for it.

- **The device stays inside its window.** smmuman maps only the driver's rings and the buffers of open contexts. A DMA outside the window is blocked by the IOMMU and reported, and only the context that caused it is killed.
- **Jobs run in priority order.** A client's priority flows through `MsgSend` into the driver. The queue follows it, every job is capped, and the driver publishes the longest wait a lower-priority job can cause.
- **The driver holds only what it needs.** `qcel-confine` starts it from a manifest, under its own security type, with only its BARs, its interrupt vectors and its path.
- **Modes never break a declared deadline.** `qcel-modes` gives named operating modes and per-application profiles, and refuses any switch that would make a declared contract miss.

## Why it matters

- **An accelerator that can write anywhere is a hole in a safety system.** A PCIe NPU is a bus master running closed firmware. Without an IOMMU window, one corrupt descriptor can overwrite any page of RAM, including the kernel's.
- **A late answer is a wrong answer, so a wait needs a bound.** Real-time systems are analysed by worst case. qcel publishes the blocking term the analysis needs, and its tests assert that no observed wait exceeds it.
- **Least privilege has to survive a reshuffled boot.** A security policy generated from a live system names interrupt vectors by number, and the numbers move between boots. The launcher checks a stamp of the device facts, and refuses to start a driver whose policy is stale.
- **Anyone can test a driver on a device they can break on purpose.** simnpu is open and DMA-capable, and it can hang, corrupt a completion or write outside its window on request. A QNX driver author needs no accelerator hardware to try the same cases.
- **One ABI serves every runtime.** A TFLite delegate, an ONNX Runtime provider, a ggml backend and an Asio adapter offload their matrix work through `libqcel`, so a runtime author writes no vendor driver code.

## Why QNX

qcel is built on what QNX already provides. Message passing with priority inheritance carries the client's priority into the driver, so the queue can order work by it. The DDK's PCI server API (`pci_device_attach`, `pci_device_read_ba`) and `InterruptAttachThread` give a driver its device and its interrupts without I/O privilege. Typed memory (`posix_typed_mem_open`) supplies the rings, and `shm_create_handle` with `mmap_handle_pid` lets a client grant a buffer to the driver that no other client can import. smmuman builds the IOMMU window and reports a transgression, and secpol, with `procmgr_ability` ranges that can be locked, confines the driver process itself. The System Launch and Monitor (SLM) restarts the driver if it dies.

## The problem

Accelerators are arriving on the machines QNX runs, and the driver layer they need is missing.

- **QNX has no accelerator framework.** Linux has had `drivers/accel` since 6.2. On QNX each vendor writes its own driver.
- **The existing driver leaves the IOMMU unused.** QNX's experimental Hailo-8 PCIe driver links the SMMU library and includes `<smmu.h>`, but makes no `smmu_*` call and sets its SMMU object to `NULL`.
- **Priority inheritance stops at the device.** Once a job is on the accelerator, a high-priority client can wait behind any amount of low-priority work.
- **Confinement is per device.** One PCI function is one requester ID and one smmuman object, so the IOMMU cannot separate clients that share the device. Separating them is a software check, and it has to be tested as one.
- **There is nothing open to test against.** Without a device that can misbehave on request, a driver's confinement and recovery paths go untested.

## How qcel solves it

qcel puts the policy in the driver and tests it against a device that can break it.

1. **The device gets a window.** smmuman maps the rings, the scatter-gather tables and the buffers of open contexts. A stray write is blocked, reported, and charged to the context that caused it.
2. **The queue follows priority.** The server reads the client's priority from the message, keeps one FIFO per priority level, and takes the highest non-empty queue.
3. **Every wait has a bound.** Each job is capped, a job on the device cannot be cancelled, and the driver publishes the resulting blocking term.
4. **Clients are checked in software.** The validator refuses a job that names another client's buffer, overflows its own, or exceeds the cap.
5. **The driver runs with the least it needs.** The launcher grants ranged, locked abilities, sets the driver's security type, and refuses to start on stale device facts.
6. **A test device exists.** simnpu is a separate QEMU PCIe NPU whose every DMA crosses QEMU's IOMMU, so confinement is tested for real.

Around this, qcel adds:

- **Operating modes.** `quiet`, `balanced`, `deadline-first` and `max-throughput`, plus modes a mode file defines. A switch is admitted only if every declared contract still meets its deadline, and a refusal names the contract.
- **Signed profiles.** Per-application profiles are keyed by the client's security type, and are loaded only from a set signed with the integrator's Ed25519 key.
- **Runtime adapters.** TFLite, ONNX Runtime, ggml and Asio offload to `/dev/qcel/0` through `libqcel`.
- **Launcher stamps.** A stamp of the device facts is written once and checked at every launch.
- **Recovery.** A watchdog resets a hung device and fails the in-flight jobs with a typed error, and a supervisor restarts a killed driver while clients call `qcel_reopen()`.

## Try it

### Quick check (no SDP)

The portable core, the file parsers and the planners are plain C99 with no QNX headers, so their tests run on any Linux host with `gcc`, `clang`, `make` and OpenSSL headers (`QCEL_SKIP_OPENSSL=1` skips the signed-profile tests).

```sh
make test          # unit and property tests of the portable core
make sanitize      # the same tests under AddressSanitizer and UBSan
make fuzz-smoke    # the libFuzzer targets with a fixed run count and seed (needs clang)
ci/check.sh        # everything the public CI runs; the pinned runtime adapters need the network once
```

### On QNX (needs the SDP)

You need Ubuntu (tested under WSL2) with `gcc`, `clang`, `cppcheck`, `make`, `python3`, `curl`, `git` and `gpg`, and QNX SDP 8.0 with SMMUMAN, installed through QNX Software Center under your own QNX licence. The scripts look for it at `~/qnx800` unless `QNX_SDP` says otherwise or `qnxsdp-env.sh` is already sourced. Clone `qcel` and `simnpu` side by side. Building simnpu needs the network: it fetches the pinned QEMU 10.2.1 tarball and checks its checksum.

```sh
. ~/qnx800/qnxsdp-env.sh
(cd simnpu && ./build.sh)                                   # QEMU 10.2.1 with the simnpu device
export QEMU_SIMNPU=$PWD/simnpu/build/qemu-system-x86_64
cd qcel
ci/target.sh           # guest: every on-target check in one boot (q35 + intel-iommu + simnpu,fault-inject=on)
ci/target-secure.sh    # guest: the driver under an enforced, generated security policy
ci/all.sh              # the whole gate: host, target, secure, serial and rpc suites in order
```

Guest images and work directories go to `build/vm/` (override with `QCEL_VM_ROOT`). The gate prints one `GATE <suite>: PASS` line per suite and a final `GATE result` line, and a suite that exits non-zero or prints no result line fails the run.

### By hand in the guest

`image/m0/build.sh` builds the guest image; `image/m0/run.sh` boots it with an interactive console and `image/m0/session.sh` boots it headless and runs commands. The image carries both server builds: `qcel-server`, with test hooks for the fault demos, and `qcel-server-prod`.

```sh
image/m0/build.sh
QEMU_BIN=$QEMU_SIMNPU image/m0/run.sh -device simnpu,fault-inject=on,thermal=on
# in the guest:
/proc/boot/qcel-server &
prio-client 10 3000 & prio-client 40 3000   # priority shows as overtakes; every wait stays within the published bound B
rogue-client refusals                       # foreign buffer -> EPERM, oversized -> E2BIG, truncated -> EINVAL
rogue-client escape 20                      # 20 DMA escapes: each blocked by the IOMMU, the rogue context killed
qcel-ctl stats
# under the launcher: it refuses a manifest that names a policy type but no stamp, so write the stamp first
slay -f qcel-server
ksh /proc/boot/mkstamps.sh /tmp/x2stamps x2_simnpu
qcel-confine /tmp/x2stamps/x2_simnpu.manifest -- /proc/boot/qcel-server --manifest /proc/boot/x2_simnpu.manifest &
# operating modes need the manifest that names a controller
slay -f qcel-server
/proc/boot/qcel-server --manifest /proc/boot/m8_modes.manifest &
qcel-modes --modes /proc/boot/g_real.toml --server /dev/qcel/0 &
cat /dev/qcel/mode
```

With `confine = "open-contexts"`, the default, `rogue-client dma` shows the documented per-device limit: the device can reach another open context's buffer. Start the server with `--manifest /proc/boot/m4_strict.manifest` to see `strict` mode contain it.

To watch a restart, run `slm -b 1 /proc/boot/qcel.slm.xml`, then `slay -f qcel-server`; clients call `qcel_reopen()` and carry on.

## How it works

`qcel-server` is a QNX resource manager. Clients open `/dev/qcel/N` through `libqcel`, and each request is a `devctl` message that carries the client's priority.

```text
client A (prio 40)  client B (prio 10)  rogue-client  qcel-ctl
      \  libqcel: MsgSend devctl (priority inherited)  /
                         v
                   /dev/qcel/0
        qcel-server  (own secpol type, started by qcel-confine)
        resmgr threads | validator + priority queue | watchdog
        interrupt thread | smmu fault-pulse handler
             |                 |                  |
        PCI server API     typed memory       smmuman (VT-d)
                                                  |
        simnpu (QEMU device): registers, ring walker, cost model,
        MSI; every DMA crosses QEMU's intel-iommu
```

The validator, the priority queue, the cost-model mirror and the admission check are plain C99 in `core/`, so they build and run on Linux. Everything else needs the SDP.

### Three confinement layers

| Layer | Mechanism | It stops | It does not stop |
|---|---|---|---|
| **L1 process** | A secpol type for the driver, with abilities set by `qcel-confine`: `mem_phys` ranged to the device's BARs, `interrupt` ranged to its vectors, `io` dropped, then locked | A compromised driver process mapping other devices' registers, attaching foreign interrupts, or claiming other paths | Device DMA |
| **L2 device** | smmuman: one SMMU object for the PCI function, mapping the rings, the tables and the buffers of open contexts | The device writing anywhere else in RAM | The device reaching another open context's mapped buffer: one requester ID, no PASID |
| **L3 client** | The validator in `core/validator.c` | A client naming another client's buffer, overflowing its own, or submitting an oversized job | A device that ignores its descriptors |

This is **per-device confinement**. L3, a software check, is the only separation between clients. `confine = "strict"` maps a job's buffers only while it runs, which narrows the exposure in time and is still not PASID isolation.

When the device writes outside its window, the IOMMU blocks the write and smmuman reports it through `smmu_xfer_notify`, which is one-shot, so the server arms it again after each fault. The server pairs the fault with the failed job's completion, kills only that job's context, and keeps serving the others. A fault with no matching failed job kills nobody.

### The queue and the blocking term

On submit, the server reads the client's priority from the message info, so a client cannot claim more than it runs at. The queue has 256 priority levels, one FIFO each. A job's estimated cost must not exceed `max_job_cycles`, and a larger job is refused with `E2BIG`. A job already on the device cannot be cancelled, so with one job in flight the longest wait behind lower-priority work is the blocking term $B$: `max_job_cycles` plus ring overhead, or queue depth times `max_job_cycles` when the device holds several jobs. The server publishes $B$ in the caps call and logs it at start.

For a periodic client $i$ with job cost $C_i$, and higher-priority clients $j$ with periods $T_j$, the non-preemptive fixed-priority response time is the fixed point of

$$R_i = C_i + B + \sum_{j \in hp(i)} \left\lceil \frac{R_i}{T_j} \right\rceil C_j$$

The admission check of `qcel-modes` applies the same analysis to a requested mode, and applies the change step by step, each step at a job boundary.

## Feature → code → test

Test names under `ci/target.sh` and `ci/target-secure.sh` are the names those scripts print; host tests are the files named. `make test` runs the host tests, and `ci/all.sh` runs every on-target check.

| Feature | Code | Test |
|---|---|---|
| Device confinement with smmuman, and blame by pairing a fault with a failed job | [server/src/smmu.c](server/src/smmu.c), [core/pairing.c](core/pairing.c) | [test_pairing.c](tests/host/test_pairing.c); on target `k0-smmu-confinement`, `h3-dma-escape-20-open-contexts`, `h3-honest-client-unharmed-by-concurrent-escape`, `x4-startup-selftest-blocks-stray-write`, `x5-iommu-fault-without-dma-error-kills-nobody` |
| `strict` confinement, and the documented limit of `open-contexts` | [server/src/smmu.c](server/src/smmu.c), [confine/manifest.c](confine/manifest.c) | `m6-rogue-dma-contained-strict`, `h3-dma-escape-20-strict`, `h3-stress-3x50-no-honest-kill-strict`, `x8-strict-selftest-10000`; `x8-open-contexts-device-reaches-victim` |
| Client validator | [core/validator.c](core/validator.c) | [test_validator.c](tests/host/test_validator.c), [fuzz_validator.c](tests/fuzz/fuzz_validator.c); `m6-rogue-software-refusals` |
| Priority queue, job cap and the blocking term | [core/queue.c](core/queue.c), [core/sched.c](core/sched.c), [core/cost.c](core/cost.c) | [test_queue.c](tests/host/test_queue.c), [test_sched.c](tests/host/test_sched.c), [test_cost.c](tests/host/test_cost.c); `m5-priority-10-vs-40-bound`, `m6-prio-client-counts` |
| Completion delivery: no lost interrupt, a pulse exactly once | [server/src/jobs.c](server/src/jobs.c), [server/src/devcore.c](server/src/devcore.c) | [test_devcore.c](tests/host/test_devcore.c); `d2-no-lost-interrupt-10000-single`, `d5-pulse-exactly-once-10000`, `m3-two-clients-10000-each` |
| Watchdog reset and bad-completion handling | [server/src/jobs.c](server/src/jobs.c) | `h1-h2-watchdog-reset-and-bad-completion` |
| Restart under a supervisor, clients reopen | [lib/libqcel.c](lib/libqcel.c), [image/m0/qcel.slm.xml](image/m0/qcel.slm.xml) | `h4-restart-under-slm-lost-jobs-counted` |
| Frozen client ABI, typed statuses | [lib/include/qcel/qcel.h](lib/include/qcel/qcel.h) | [test_abi_frozen.c](tests/host/test_abi_frozen.c); `a1-abi-1.0-client-against-current-server`, `a3-every-typed-status-produced` |
| Hostile `devctl` input, handle replay, table caps | [core/qcel_devctl.c](core/qcel_devctl.c), [server/src/resmgr.c](server/src/resmgr.c), [server/src/jobs.c](server/src/jobs.c) | [test_devctl.c](tests/host/test_devctl.c), [fuzz_devctl.c](tests/fuzz/fuzz_devctl.c); `h6-devctl-fuzz-100000-production-build` (and as controller, and as another uid), `h7-handle-replay-and-guess-refused`, `s3-one-process-cannot-take-every-table-slot`, `s4-import-holds-no-lock-and-a-vanished-importer-leaves-nothing` |
| Launcher: manifest, device facts, stamps, ranged locked abilities | [confine/manifest.c](confine/manifest.c), [confine/facts.c](confine/facts.c), [confine/stamp.c](confine/stamp.c), [confine/qnx/launch.c](confine/qnx/launch.c) | [test_manifest.c](tests/host/test_manifest.c), [test_facts.c](tests/host/test_facts.c), [test_stamp.c](tests/host/test_stamp.c); `x2-ranges-single-call`, `x2-confined-probe`, `x2-refuses-bad-manifest`, `o4-launcher-refuses-when-the-facts-moved` |
| Generated security policy, and least privilege under it | [confine/plan.c](confine/plan.c) | [test_plan.c](tests/host/test_plan.c) against a golden fragment; the secure suite's `launcher-refuses-the-server-with-a-stale-stamp`, `launched-server-runs-as-its-own-type-not-the-launchers`, `typed-server-cannot-attach-edus-vector`, `edu-probe-foreign-bar-denied` |
| A second driver under the same launcher | [examples/edu/edu_drv.c](examples/edu/edu_drv.c) | `o4-second-driver-under-qcel-confine` |
| Operating modes and the admission check | [modes/modefile.c](modes/modefile.c), [core/modes_core.c](core/modes_core.c), [modes/qnx/daemon.c](modes/qnx/daemon.c) | [test_modes.c](tests/host/test_modes.c), [test_modefile.c](tests/host/test_modefile.c); `g-modes-daemon`, `g-modes-real-server`, `m8-knobs-contracts-shed-subscriptions`, `m8-controller-only` |
| Thermal and machine-state inputs | [modes/serial.c](modes/serial.c), [server/src/plugin_simnpu.c](server/src/plugin_simnpu.c) | [test_serial.c](tests/host/test_serial.c); `m8-thermal-pulse-per-edge`; the serial suite, [serial_e2e.py](tests/target/serial_e2e.py) |
| Signed per-application profiles keyed by security type | [core/signed_profiles.c](core/signed_profiles.c), [modes/crypto/verify.c](modes/crypto/verify.c), [tools/qcel-sign.c](tools/qcel-sign.c) | [test_signed_profiles.c](tests/host/test_signed_profiles.c), [sign_test.sh](tests/host/sign_test.sh); `g13-signed-profiles`; the secure suite's `g5-renamed-binary-same-profile` |
| Commissioning tuner and the case file | [core/tuner.c](core/tuner.c), [core/casefile.c](core/casefile.c), [tools/qcel-tune.c](tools/qcel-tune.c), [tools/qcel-casefile.c](tools/qcel-casefile.c) | [test_tuner.c](tests/host/test_tuner.c), [casefile_test.sh](tests/host/casefile_test.sh); `b8-tuner-finds-planted-optimum-on-device`, `n7-casefile-from-a-real-run` |
| Runtime adapters | [lib/tflite](lib/tflite), [lib/ort](lib/ort), [lib/ggml](lib/ggml), [lib/asio](lib/asio) | [test_tflite.cc](tests/host/test_tflite.cc), [test_ort.cc](tests/host/test_ort.cc), [test_ggml.cpp](tests/host/test_ggml.cpp), [test_asio.cpp](tests/host/test_asio.cpp); `n1-tflite-toy-model-fc-offloaded`, `n2-ort-toy-model-matmulinteger-offloaded`, `n3-ggml-toy-model-matmuls-offloaded`, `n5-asio-n-jobs-n-completions-once`, `n9-shared-gemm-device-two-threads-never-swap-results` |

## What is verified

Counts only. Nothing here is a timing, and the tests assert counts and orderings, never durations.

- **Host:** 22 C test programs run by `make test`, among them a queue check of 200000 rounds against a reference model, a scheduling check of 100000 random task sets against brute force, and a validator check of 200000 random submits. Four C++ adapter tests build TFLite, ONNX Runtime, ggml and Asio from pinned, checksum-verified third-party releases. 15 libFuzzer targets run a fixed count in the smoke run (200000 each, 30000 for the modes target), and the tests also run under AddressSanitizer and UBSan, with `cppcheck` clean.
- **On target:** 65 checks in one boot of QNX 8.0 on QEMU `q35` with `intel-iommu` and simnpu, all passing. They include 20 DMA escapes per run in each confinement mode, each blocked and its context killed while the honest client's counter keeps rising; a stress run of 3 variants of 50 rounds in each mode with no honest client killed; and 100000 hostile `devctl` requests against the production server as root, as the controller and as another user.
- **Secure suite:** 36 checks with the driver and the modes daemon under an enforced, generated security policy, and a probe run as two policy types in which each of 3 out-of-bounds attempts (a foreign BAR, a foreign interrupt, a foreign path) is refused and the driver's own BAR is allowed.
- **Serial and RPC suites:** 11 checks of the machine-state input end to end through a guest serial port, and the development RPC path.
- **Arm (QEMU `virt`, SMMUv3):** the driver pattern runs, and 3 of 6 confinement checks pass. The other 3 need smmuman to report DMA faults back, which the SDP's `armsmmuv3` back-end does not do today.

## Repository layout

```
core/          the portable core: validator, priority queue, scheduling and admission, cost model, fault pairing,
               signed profiles, tuner, case file (plain C99, no QNX headers)
confine/       manifest, device facts, stamps and secpol generation; confine/qnx has the launcher and the
               driver library (PCI, interrupts, DMA memory, IOMMU window)
server/        qcel-server: the resource manager, jobs and watchdog, smmuman layer, device plug-ins
lib/           libqcel and its frozen header (lib/include/qcel/qcel.h); the TFLite, ONNX Runtime, ggml and Asio adapters
modes/         qcel-modes: mode files, profile sets, the serial input, the daemon (modes/qnx)
tools/         qcel-ctl, prio-client, rogue-client, qcel-tune, qcel-sign, qcel-casefile, the Flipper Zero bridge scripts
tests/         host unit tests (tests/host), on-target tests (tests/target), libFuzzer targets (tests/fuzz)
image/         the guest image builds: x86_64 (image/m0) and Arm (image/o3)
ci/            the gate: check.sh (host), target.sh, target-secure.sh, all.sh
examples/edu/  a second driver, for QEMU's edu device, started by the same launcher
pci-hw/        a generic-ECAM PCI hardware module for Arm, where the SDP ships none
packaging/     the installable set
rpcdev/        development only: runs accelerator operations in a host process
third_party/   fetch scripts, pins and patches; no third-party source is stored
```

## Development

The gate has two halves. `ci/check.sh` needs only a Linux toolchain and runs in public CI on every push and pull request (`.github/workflows/ci.yml`); it builds and tests with gcc and clang, runs the sanitizers, the fuzz smoke run and `cppcheck`, and refuses a test that asserts on time, a tracked file from the QNX SDP, a built artefact, GPL text in this repository, or a tracked `.md` file other than this README. `ci/all.sh` adds the on-target suites, which need the SDP and a simnpu QEMU, so they run locally before a merge.

- **Run one guest suite at a time.** A guest boots with 1 GB of RAM, and the suites share the VM folders under `build/vm/`.
- **Tests count, they do not time.** Hold a job with a test hook, park an import, count device generations; never wait for something to happen soon enough.
- **Third-party code is fetched, never stored.** `third_party/fetch*.sh` take a URL and a SHA-256 pin and refuse a wrong pin or plain HTTP.
- **No QNX material in the repository.** SDP headers, libraries, images and `qcc`-built binaries stay out, and no QNX performance result is published.
- **Commits are signed.** Commits on `main` are GPG-signed.

## Contributing

Contributions are welcome, from fixes to new device plug-ins. Open an issue first for anything larger than a fix, so the approach can be agreed. Before a pull request:

1. Run `ci/check.sh`, and `ci/all.sh` if you have the SDP; say in the pull request which you ran.
2. Add a test that fails without your change, in the style of the neighbouring tests.
3. Keep `core/` free of QNX headers, so it stays testable on Linux.
4. Sign off each commit with `git commit -s`, which certifies the [Developer Certificate of Origin](https://developercertificate.org), and write a one-line subject that says what changed.

A new accelerator needs a device plug-in (`server/src/plugin.h` is the interface; `server/src/plugin_simnpu.c` is the reference) and its facts for the launcher; the ABI, the confinement layers and the queue do not change.

## Prior work

- **QNX-vNPU-Gen** is a simulated NPU for QNX (PIO, constant delay). simnpu adds DMA through the IOMMU, a declarative cost model, deterministic completion and fault injection.
- **QEMU `edu`** is the teaching device whose DMA engine qcel's early tests used.
- **`qnx/hailo8-qnx-pcie-driver`** is QNX's Hailo-8 driver, whose SMMU hook is unused.
- **Linux `drivers/accel`** is the accelerator-driver shape.
- **QNX-Quiver** provides deterministic virtual hardware and fault injection for QNX DDK drivers under QEMU (ivshmem). qcel claims neither idea as new.

## Licence

qcel is Apache-2.0, see [LICENSE](./LICENSE). simnpu is GPL-2.0, in its own repository, because it is QEMU code, and no GPL code is in this repository. No QNX SDP material is in this repository.
