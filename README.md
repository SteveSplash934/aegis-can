# AEGIS-CAN

**A QNX Neutrino 8.0 microkernel autonomous emergency braking demonstrator**, built in C with a virtual CAN resource manager, native synchronous IPC, and a dependency-free Python telemetry dashboard.

When radar distance falls below **1,200 cm** and speed exceeds **20 km/h**, the controller writes a **100% brake command** to the virtual bus. Otherwise it writes 0%. Every successful exchange verifies the actuator frame and exposes device counters.

## Judge's quick review

- **Architecture:** three isolated QNX processes, a user-space virtual device, synchronous native IPC, and a host-only visualizer.
- **Scheduling:** FIFO priorities **62 / 50 / 45** for controller / radar producer / resource manager; background stress workers use **SCHED_OTHER 8**.
- **Missing-data response:** a **150 ms** stale-radar deadline emits one **50%** virtual brake command, records a watchdog trip, and recovers on fresh valid radar.
- **Measured improvement:** four-worker mean **104.267 → 3.077 ms**, p95 **202.596 → 7.052 ms** in the recorded before/after comparison. These are QEMU measurements, not certified timing bounds.
- **Demo proof:** all four scenarios pass exact counter checks; malformed DLC is rejected and dropout produces verified failsafe frames.

**Fast path:** with a configured QNX guest already running, run `powershell -ExecutionPolicy Bypass -File scripts/run_demo.ps1`, open **http://127.0.0.1:8080**, then run `python scripts/verify_scenarios.py` in a second terminal while the dashboard is idle. Detailed prerequisites and overrides appear below.

> **Project story:** Read [ABOUT.md](ABOUT.md) for the author's narrative overview—its inspiration, architecture story, challenges, and takeaways. This README provides the measured results and technical scope.

For a three-minute review: show the architecture, run Idle → 4 stress threads → Malformed DLC → Sensor dropout, then compare the benchmark tables and explain the virtualization limits.

## Repository walkthrough

| File | What to inspect |
|---|---|
| `aegis_proto.h` | Native frame/reply ABI, CAN IDs, devctl commands, IPC message types, monotonic helper and 150 ms watchdog constant |
| `vcan_resmgr.c` | FIFO 45 user-space `/dev/vcan0`; `iofunc_*` validation, 64-frame ring, read/write/devctl handlers and ingress timestamp |
| `aeb_controller.c` | FIFO 62 named IPC server; freshness checks, threshold decision, actuator write, receive timeout and recovery |
| `sensor_sim.c` | FIFO 50 producer/bridge; explicit priority-8 workers, fault injection, actuator verification and exact counter accounting |
| `Makefile` | QNX x86_64 compiler flags, shared-header dependencies, ignored `output/` targets and clean rule |
| `scripts/run_demo.ps1` | Portable tool/image discovery, optional local boot, deployment, restart and two-sample smoke check |
| `scripts/dashboard.py` | Standard-library HTTP server, serialized SSH scenarios, JSONL evidence capture and target configuration |
| `scripts/dashboard.html` | Canvas plots, brake/watchdog indicators and 250 ms HTTP polling; no frontend package dependencies |
| `scripts/verify_scenarios.py` | Guest-target identity check and four 200-slot HTTP integration scenarios with assertions |
| `.gitignore` | Keeps `output/`, local `@docs/`, objects, executables and Python caches out of Git |

## Purpose and scope

Automotive safety functions need predictable scheduling, explicit communication contracts, and fault containment. QNX places drivers and services in separate user-space processes, so a driver fault need not become a kernel fault. Native IPC and priority-aware scheduling support architectures in which critical work can be prioritized and failures isolated.

Here `iofunc_*` and the resource-manager framework expose ordinary `read`, `write`, and `devctl` operations without placing project driver code in the kernel. Compared with a kernel-resident driver, this reduces the scope of a driver-process memory fault. It does not automatically restart the service, guarantee braking after a crash, or establish that other OS architectures cannot support safety-critical systems.

These are useful building blocks for ASIL-oriented engineering, **not an ASIL certification of this application**. This hackathon project has no physical CAN controller, vehicle actuator, redundant safety path, or established worst-case execution-time bound. Its decision rule is intentionally simple rather than a production stopping-distance model. A 150 ms stale-radar watchdog now commands a distinct 50% virtual failsafe brake.

**Measured status:** the complete functional pipeline passes on QNX 8.0. The current two-vCPU QEMU environment does **not** meet a sub-millisecond latency target, particularly under CPU stress. Results below report the actual measurements.

## Architecture

```text
 QNX guest                                              Windows host
 ┌─────────────────────────┐
 │ sensor_sim              │
 │ 20 Hz nominal releases  │
 │ 0 / 4 stress workers    │
 │ fault injection         │
 └──────┬─────────▲────────┘
        │ write   │ read timestamped radar
        ▼         │
 ┌─────────────────────────┐
 │ /dev/vcan0              │◄───────────────┐
 │ vcan_resmgr             │               │ write CAN 0x080
 │ user-space char driver  │               │ brake pressure
 │ 64-frame FIFO ring      │       ┌───────┴──────────────────┐
 │ monotonic ingress time  │       │ aeb_controller           │
 │ devctl diagnostics     │       │ SCHED_FIFO priority 62   │
 └─────────────────────────┘       │ MsgReceive → decide      │
                                  │ → write brake → MsgReply │
 sensor_sim ── MsgSend(radar) ────►│ name: aegis_aeb_ctrl      │
            ◄── reply telemetry ──└──────────────────────────┘
      │
      ├─ read and verify actuator frame from /dev/vcan0
      ├─ devctl: verify counters
      └─ JSON stdout ── SSH :2222 ───────────────► Python HTTP server
                                                  │ polling /api/state
                                                  ▼
                                             127.0.0.1:8080
                                             plots + scenario controls
```

The sensor process is both producer and bridge: it reads the radar frame back from the device and forwards it through native IPC. This is a single-consumer FIFO demonstration, not broadcast CAN or simulated CAN arbitration. `MsgSend` blocks until the controller replies; native IPC is not claimed to be zero-copy.

The resource manager uses one dispatch thread to serialize ring ownership. At capacity it drops the oldest frame and increments a diagnostic counter. Empty reads return zero bytes. The normal demo drains both radar and actuator frames each cycle, so no backlog is expected.

### IPC sequence (one accepted sample)

```text
sensor_sim (FIFO 50)     vcan_resmgr (FIFO 45)      aeb_controller (FIFO 62)
    | write radar 0x101 ------>|                           |
    |                         | stamp CLOCK_MONOTONIC     |
    | read timestamped radar <|                           |
    | MsgSend(MSG_TYPE_CAN_FRAME) ------------------------>|
    | [blocked until reply]   |              MsgReceive; validate; decide
    |                         |<---- write actuator 0x080--|
    |                         |----- write completion --->|
    |<------------------------------- MsgReply(telemetry)--|
    | read/verify actuator <--|                           |
    | devctl(GET_STATS) ----->|                           |
    |<----- counters ---------|                           |
    | stdout JSON -> SSH -> Python HTTP -> browser plots   |

No fresh radar after first valid frame:
 controller receive timeout -> 0x080 / 50% -> latched watchdog state
 sensor telemetry queries observe state; next fresh radar clears latch
```

## Stack

| Component | Verified environment |
|---|---|
| Guest | QNX Neutrino 8.0.0, x86_64 |
| Toolchain | QNX SDP 8.0, `qcc -Vgcc_ntox86_64 -O2 -Wall -Wextra` |
| Emulator | Windows QEMU, two vCPUs, `-cpu max`, 1 GiB RAM |
| Networking | Virtio NIC (`vtnet0`), user networking, host TCP 2222 → guest 22 |
| Host | Windows, PowerShell, Windows OpenSSH, Python 3.13.15 |
| Dependencies | Python standard library only; QNX pthreads are integrated into libc |

## Protocol and diagnostics

`aegis_proto.h` is the shared native ABI contract. All guest binaries must be rebuilt together. This is **not** a portable packed network serialization: C structure padding and native integer layout apply between these same-architecture processes.

`can_frame_t` contains `uint32_t can_id`, `uint8_t dlc`, `uint8_t data[8]`, and `uint64_t ingress_ns`. The resource manager replaces the timestamp on successful write using `CLOCK_MONOTONIC`.

| CAN ID | Meaning | Payload |
|---|---|---|
| `0x101` | Radar obstacle | DLC 4: bytes 0–1 distance in cm, bytes 2–3 speed in km/h; both unsigned big-endian 16-bit |
| `0x102` | Reserved auxiliary wheel-speed ID | Declared; no independent wheel-speed producer implemented |
| `0x080` | Brake actuator command | DLC 1: byte 0 pressure; nominal 0/100, stale-radar failsafe 50 |

The device rejects IDs above `0x7ff`, DLC above 8, radar DLC other than 4, and actuator DLC other than 1. Invalid semantic frames increment `rejected_frames` and return `EINVAL`.

| Interface | Contract |
|---|---|
| `IOCTL_VCAN_GET_STATS` | `__DIOF(_DCMD_MISC, 1, struct vcan_stats)` |
| `IOCTL_VCAN_RESET_STATS` | `__DION(_DCMD_MISC, 2)`; resets counters, not queue contents |
| `MSG_TYPE_CAN_FRAME` | `_IO_MAX + 1`; native message type plus radar frame |
| `MSG_TYPE_GET_TELEMETRY` | `_IO_MAX + 2`; returns current controller state |

Stats are 64-bit `rx_frames` (frames read), `tx_frames` (frames accepted by write), `last_rx_ns`, `dropped_frames`, and `rejected_frames`. The reply includes brake state, distance, speed, last/min/max latency, processed count (`total_cycles`, a legacy field name—not CPU cycles), and transitions into braking (`hazard_trips`).

Each accepted sensor update produces **two writes and two reads**: radar plus actuator. Each watchdog transition adds one asynchronous actuator write/read. The bridge recognizes and drains those 50% frames without confusing them with radar or nominal acknowledgments. It drains residual failsafe frames before establishing the baseline, checks exact counter deltas at completion, and reports `failsafe_frames`; mismatches fail the run.

## Priority isolation and stale-sensor safety monitor

Scheduling is explicitly checked: controller **FIFO 62**, radar producer/IPC thread **FIFO 50**, resource-manager dispatch **FIFO 45**, and arithmetic stress workers **SCHED_OTHER 8**. Worker creation uses explicit scheduling attributes to avoid inheriting FIFO 50; each worker also calls `pthread_setschedparam`. QNX IPC priority inheritance can temporarily elevate service execution above its base priority. These settings isolate background load within QNX, not Windows/QEMU scheduling.

The ISO 26262-style monitoring pattern is **freshness supervision → degraded command → recovery**. It is an architectural demonstration, not a certified safety mechanism or validated deceleration policy:

1. The first valid radar frame arms the watchdog. Subsequent radar ingress timestamps must be strictly increasing, not future-dated, and less than 150 ms old.
2. Before each `MsgReceive`, `TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, ...)` uses the remaining time to the last valid ingress plus 150 ms. Queries, malformed messages and connection pulses do not restart this deadline.
3. On expiry, the controller writes one 50% actuator command, sets `watchdog_tripped=1`, increments `watchdog_trips`, and records `watchdog_age_ns` at the detection check. The monitor remains latched without repeatedly filling the ring. It stays armed after any active session, including at low speed and between demo runs.
4. Fresh valid radar clears the degraded flag and resumes the nominal threshold rule. Cumulative trip count and last detection age remain available. A failsafe-write failure terminates the controller; a nominal-write failure returns an IPC error to the simulator. An independent recovery supervisor is not implemented.

The 50% value is a distinct demonstration state, not a validated stopping policy: expiry can replace a previous 100% command with 50%. The receive timeout also does not bound blocking actuator writes or recover a failed resource manager. These require a separately justified safety design.

The simulator emits watchdog status even during injected dropout using telemetry queries that do not refresh radar validity. The dashboard shows HEALTHY versus DEGRADED / FAILSAFE and the commanded brake pressure. Between scenarios, the UI retains the last captured status rather than continuously monitoring the guest. The 150 ms value is a configured detection deadline, not a guaranteed physical braking response time under emulation.

## Build on Windows

Prerequisites: licensed/working QNX SDP 8.0, existing bootable QNX image with authorized SSH key, QEMU, Python, and Windows OpenSSH. No package installation is required by the demo.

From the repository root in PowerShell:

```powershell
$env:QNX_SDP_DIR = Join-Path $HOME 'qnx800' # adjust to your SDP installation
cmd /d /c "call `"$env:QNX_SDP_DIR\qnxsdp-env.bat`" >nul && make"
```

Outputs are `output/vcan_resmgr`, `output/aeb_controller`, and `output/sensor_sim`. Do not add `-lpthread`: QNX supplies pthread APIs in libc. `make clean` removes compiled outputs. Both `output/` and local engineering notes under `@docs/` are ignored by Git.

## Boot QNX

The runner discovers existing images or accepts `-TargetDir` / `QNX_TARGET_DIR`. To start QEMU manually (with QEMU on PATH):

```powershell
$env:QNX_TARGET_DIR = Join-Path $HOME 'qnx_target' # adjust to your image directory
Set-Location $env:QNX_TARGET_DIR
$qemu = if ($env:QEMU_BIN) { $env:QEMU_BIN } else { (Get-Command qemu-system-x86_64 -CommandType Application | Select-Object -First 1).Source }
& $qemu `
  -smp 2 -cpu max -m 1G `
  -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 `
  -kernel output/ifs.bin `
  -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22 `
  -device virtio-net-pci,netdev=net0 -nographic
```

Use virtio rather than e1000 for this image's `vtnet0` startup configuration. Windows QEMU does not support the Linux `rng-random,filename=/dev/urandom` option generated by some image launch scripts.

## One-command demo

From the repository root, with QNX already running:

```powershell
powershell -ExecutionPolicy Bypass -File scripts/run_demo.ps1
```

Or use `-Boot` to launch the existing image first. The runner checks for an existing QEMU process before booting. The optional cold-boot branch is supplied but was not exercised during the captured verification; the existing-guest path was verified.

Open **http://127.0.0.1:8080**. Choose Idle, 4 stress threads, Malformed DLC, or Sensor dropout. Each button starts 200 nominal 50 ms release slots. Runs are serialized; controls become available again when the current run ends. Overloaded runs can take longer than 10 seconds.

### Portable configuration and discovery

Explicit parameters override environment defaults. No personal installation paths are required.

| PowerShell parameter | Environment variable | Discovery / default |
|---|---|---|
| `-QnxSdpDir` | `QNX_SDP_DIR` | If `qcc` is already on PATH, use the existing environment. Otherwise find `qnxsdp-env.bat` in the override, ancestors of `QNX_HOST`, `~/qnx800`, or the system-drive root's `qnx800` directory |
| `-QemuBin` | `QEMU_BIN` | QEMU on PATH, then the `qemu` directory under ProgramFiles / ProgramFiles(x86); needed only for `-Boot` |
| `-TargetDir` | `QNX_TARGET_DIR` | `~/qnx_target`, system-drive root's `qnx_target`, then repository-relative `./qnx_target`; both `output/ifs.bin` and `output/disk-qemu.vmdk` must exist |
| `-TargetHost` | `AEGIS_TARGET_HOST` | `127.0.0.1` |
| `-TargetPort` | `AEGIS_TARGET_PORT` | `2222` (SSH port; also local QEMU forwarding port with `-Boot`) |
| `-Port` | — | `8080` (dashboard HTTP port) |

SSH/SCP resolve from PATH, then the Windows system OpenSSH directory. Python resolves as `python`, then `python3`. Missing tools produce actionable errors. `-Boot` is local-only; omit it for an already-running remote QNX guest. The PowerShell build runner targets Windows SDP; the Python dashboard and verifier also run on Linux/macOS with `ssh` on PATH and `/dev/null` handling.

Both Python scripts accept `--target-host`, `--target-port` (same environment defaults as above) and `--port` (HTTP port, default 8080). The verifier uses HTTP rather than invoking SSH itself and checks that the running dashboard targets the requested guest before starting scenarios:

```powershell
$env:AEGIS_TARGET_HOST = '127.0.0.1'
$env:AEGIS_TARGET_PORT = '2222'
python scripts/dashboard.py --port 8080
# In another terminal with the same target settings:
python scripts/verify_scenarios.py --port 8080
```

Use `python3` instead where that is the installed interpreter. CLI target options override the corresponding environment variables. Custom SDP/image paths can be supplied as `-QnxSdpDir <path>` and `-TargetDir <path>`; quote paths containing spaces.

The UI displays brake commands, distance/speed curves, latency jitter, p95/max, device counters, and fault-event counts. Speed is a constant 95 km/h stimulus, not a braking physics model. Raw JSONL and stderr are saved to `output/demo-<UTC>-<scenario>.*`.

Guest CLI: `sensor_sim [--stress 0..32] [--samples 0..1000000] [--fault none|dropout|malformed]`; defaults are 0 workers, 200 slots and no fault. Zero slots performs setup/accounting only. Radar distance is `4500 - (step % 36) * 120` cm. Malformed mode sends DLC 9 every tenth slot; dropout suppresses slots 20–29 in each 40-slot cycle. Releases use an absolute 50 ms schedule, but missed deadlines can result in catch-up iterations. The HTTP API restricts sample counts to 1–2000; buttons/verifier use 200.

Use `-NoDashboard` for build/deploy/smoke verification only. Start just the dashboard with `python scripts/dashboard.py` once services are running. Ctrl+C stops the host server; an already-running finite guest scenario may continue to completion. Do not run another simulator concurrently against this single-consumer transport.

### Manual SSH and deployment

```powershell
$opts = @('-F','NUL','-c','aes128-ctr','-o','MACs=hmac-sha2-256',
          '-o','StrictHostKeyChecking=no','-o','UserKnownHostsFile=NUL')
$ssh = (Get-Command ssh -CommandType Application | Select-Object -First 1).Source
$scp = (Get-Command scp -CommandType Application | Select-Object -First 1).Source
& $ssh @opts -p 2222 root@127.0.0.1 'slay -f sensor_sim; slay -f aeb_controller; slay -f vcan_resmgr; true'
& $scp -O @opts -P 2222 output/vcan_resmgr output/aeb_controller output/sensor_sim root@127.0.0.1:/tmp/
& $ssh @opts -p 2222 root@127.0.0.1 'chmod +x /tmp/vcan_resmgr /tmp/aeb_controller /tmp/sensor_sim; /tmp/vcan_resmgr >/tmp/vcan.log 2>&1 & sleep 1; /tmp/aeb_controller >/tmp/aeb.log 2>&1 & sleep 1; /tmp/sensor_sim --samples 200 --stress 0'
& $ssh @opts -p 2222 root@127.0.0.1 '/tmp/sensor_sim --samples 200 --stress 4'
& $ssh @opts -p 2222 root@127.0.0.1 '/tmp/sensor_sim --samples 80 --fault malformed'
& $ssh @opts -p 2222 root@127.0.0.1 '/tmp/sensor_sim --samples 80 --fault dropout'
```

These manual examples use the default local disposable guest. For custom targets use the runner's host/port overrides. `-O` applies to SCP, not SSH. `127.0.0.1` avoids localhost IPv6 selection. For MSYS tools use `/dev/null` instead of Windows `NUL`; the scripts choose the null device according to the platform/tool path.

## Captured QNX benchmarks — before priority isolation

Captured December 15, 2026 on the existing two-vCPU QNX 8.0 guest. Each benchmark contains 200 accepted samples with no warm-up exclusions. p95 uses the nearest-rank method. Values are **microseconds**.

| Scenario | Samples | Minimum | Mean | p95 | Maximum |
|---|---:|---:|---:|---:|---:|
| Idle / 0 stress workers | 200 | 685.006 | 6,564.047 | 25,657.845 | 123,497.890 |
| 4 CPU stress workers | 200 | 43,485.337 | 104,267.115 | 202,595.566 | 468,919.358 |

Both runs completed with `stats_ok=true`, exactly 400 device writes and 400 reads, and zero dropped/rejected frames. Stress workers run arithmetic loops; per-core utilization was not measured, so full CPU saturation is not asserted.

**Measurement boundary:** timestamp taken by the resource manager when accepting radar → controller timestamp after successful actuator `write()` return. This includes radar read-back, IPC delivery, decision, and actuator device write. It excludes sensor generation, actuator read-back verification, telemetry serialization, SSH transport, and browser rendering. It measures virtual command delivery, not physical braking.

`CLOCK_MONOTONIC` removes application-level raw-TSC subtraction across vCPUs and the old `delta_cycles * 1e9` overflow. Nanosecond representation is not a claim of nanosecond accuracy. QNX FIFO priority does not bound Windows scheduling or QEMU emulation delays. The results demonstrate functionality and quantify this environment's jitter; they do not prove deterministic sub-millisecond behavior or a hard-real-time bound.

### Fault-injection results

| Scenario | Attempted slots | Accepted | Fault events | Result |
|---|---:|---:|---:|---|
| Malformed DLC | 80 | 72 | 8 rejected | DLC 9 every tenth slot returns `EINVAL`; no actuator generated for those frames; counters pass |
| Sensor dropout | 80 | 60 | 20 skipped | Ten missing updates per 40 slots; pipeline resumes; counters pass |

The preceding fault table describes the original implementation, which held its last command. The upgraded implementation below supersedes that behavior.

### After priority isolation and watchdog (200 slots per scenario)

Final verification used `scripts/verify_scenarios.py` through the HTTP dashboard against the live QNX guest. Units remain microseconds; all samples included, nearest-rank p95.

| Scenario | Accepted | Minimum | Mean | p95 | Maximum |
|---|---:|---:|---:|---:|---:|
| Idle | 200 | 586.534 | 5,557.452 | 26,992.403 | 53,573.542 |
| 4 background stress workers | 200 | 608.043 | 3,076.694 | 7,052.118 | 57,726.890 |
| Malformed DLC | 180 | 489.925 | 1,795.877 | 5,452.729 | 26,094.257 |
| Sensor dropout | 150 | 468.093 | 1,717.177 | 3,187.336 | 43,939.698 |

Stress p95 fell from **202.596 ms to 7.052 ms**, with no large stress penalty relative to this idle run. This is not a controlled hardware timing study: host load varies, stress can alter emulator scheduling, and neither run establishes a sub-ms or worst-case bound.

For video narration, the direct comparison in **milliseconds**, rounded to three decimals, is:

| Scenario | Before mean | After mean | Before p95 | After p95 |
|---|---:|---:|---:|---:|
| Idle | 6.564 | 5.557 | 25.658 | 26.992 |
| 4 stress workers | 104.267 | 3.077 | 202.596 | 7.052 |

The baseline is the `a440b57` pipeline; the after-run was captured during the `57ae040` upgrade. Do not mix these with the later portability rerun below. Native QNX hardware is the next measurement target, not a promise of a particular future latency. Windows scheduling and TCG vCPU execution remain outside QNX's priority control.

All four runs passed exact accounting with **zero dropped frames**. Idle/stress each produced zero in-run failsafe frames. Malformed rejected 20 of 200 attempts and observed one asynchronous failsafe frame; timing gaps can legitimately trigger the watchdog outside deliberate dropout. Dropout skipped 50 slots, produced **five verified 50% failsafe frames**, and recovered to nominal mode after every gap. Queries continued throughout the missing-data periods, proving they did not mask stale radar. An initial validation run observed watchdog checks at 155–160 ms; emulator scheduling causes overshoot beyond the configured 150 ms deadline.

To repeat integration assertions with the dashboard running:

```powershell
python scripts/verify_scenarios.py
```

Assertions cover nominal threshold outputs, zero dropped frames, counter accounting, malformed rejection, five dropout trips, failsafe pressure, detection age at least 150 ms, and final recovery. Raw evidence remains under ignored `output/`.

### Latest portability verification (`d04ea53`)

This separate run used auto-discovered tools and HTTP port 8081 because an older dashboard occupied 8080. All scenarios had `stats_ok=true` and zero dropped frames; values below are **microseconds**.

| Scenario | Accepted / slots | Mean | p95 | Rejected | Skipped | Failsafe frames |
|---|---:|---:|---:|---:|---:|---:|
| Idle | 200 / 200 | 1,823.670 | 4,731.249 | 0 | 0 | 0 |
| 4 stress workers | 200 / 200 | 1,578.175 | 4,305.111 | 0 | 0 | 0 |
| Malformed DLC | 180 / 200 | 1,671.126 | 4,890.835 | 20 | 0 | 0 |
| Sensor dropout | 150 / 200 | 1,628.735 | 5,704.749 | 0 | 50 | 5 |

Historical numbers are recorded observations, not values to expect on every machine. The original raw cycle-based terminal transcript predates the corrected clock measurement and is not benchmark evidence.

## Verification and engineering lessons

- All three programs cross-compiled with `-Wall -Wextra` without warnings.
- Live guest benchmark and fault runs exited zero and verified actuator payloads plus exact counter deltas.
- PowerShell build/deploy/restart path passed its two-sample guest smoke check.
- Initial dashboard integration used 40 slots per scenario; the watchdog and portability verification tables above use the later 200-slot integration runs.
- Python syntax validation passed and HTML delivery was checked. Interactive browser rendering was not part of this verification.
- Resource-manager read replies are sent while frame storage is still valid, avoiding an iovec referring to an expired stack variable.
- Controller handles the named-channel connection handshake and disconnect pulses, validates radar messages, and refuses to run if FIFO scheduling cannot be established.

Next engineering steps: measure on native QNX hardware; instrument deadline overruns and CPU utilization; validate the chosen stale-sensor deceleration policy; add independent supervised service recovery; validate overload and concurrent-client handling; integrate a physical CAN driver and actuator model.
