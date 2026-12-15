# AEGIS-CAN

AEGIS-CAN is a QNX Neutrino 8.0 autonomous emergency braking demonstrator built in C. It connects a user-space virtual CAN resource manager, a priority-scheduled controller, and a dependency-free Python telemetry dashboard. For the project background, design tradeoffs, and development challenges, see [ABOUT.md](ABOUT.md).

When radar distance falls below **1,200 cm** and speed exceeds **20 km/h**, the controller writes a **100% brake command** to the virtual bus. Otherwise it writes 0%. Every successful exchange verifies the actuator frame and exposes device counters.

**Scope:** measurements come from QNX 8.0 on two-vCPU Windows QEMU TCG. They describe virtual command delivery under emulation, not bare-metal timing bounds or physical braking. The project is a software demonstrator, not an ASIL-certified vehicle system.

## Quickstart

With a configured QNX guest running, launch from the repository root:

```powershell
powershell -ExecutionPolicy Bypass -File scripts/run_demo.ps1
```

Open **http://127.0.0.1:8080**. To verify all four scenarios, run this in a second terminal while the dashboard is idle:

```powershell
python scripts/verify_scenarios.py
```

The runner builds, deploys, restarts the guest services, and checks two samples before opening the HTTP server. Build prerequisites and configuration overrides are below.

## Key highlights

- **Architecture:** three isolated QNX processes, a user-space virtual device, synchronous native IPC, and a host-only visualizer.
- **Scheduling:** FIFO priorities **62 / 50 / 45** for controller / radar producer / resource manager; background stress workers use **SCHED_OTHER 8**.
- **Missing-data response:** a **150 ms** stale-radar deadline emits one **50%** virtual brake command, records a watchdog trip, and recovers on fresh valid radar.
- **Priority isolation:** four-worker mean latency fell from **104.27 to 3.08 ms**, with p95 falling from **202.60 to 7.05 ms**.
- **Demo proof:** all four scenarios pass exact counter checks; malformed DLC is rejected and dropout produces verified failsafe frames.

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

## Why QNX

Automotive safety functions need predictable scheduling, explicit communication contracts, and fault containment. QNX places drivers and services in separate user-space processes, so a driver fault need not become a kernel fault. Native IPC and priority-aware scheduling support architectures in which critical work can be prioritized and failures isolated.

`iofunc_*` and the resource-manager framework expose ordinary `read`, `write`, and `devctl` operations while keeping project driver code outside the kernel. Native IPC gives the controller an explicit request/reply path, and priority inheritance lets device services execute on behalf of higher-priority clients.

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

The sensor process is both producer and bridge: it reads the radar frame back from the device and forwards it through native IPC. The transport is a single-consumer FIFO rather than a broadcast/arbitrated CAN bus. `MsgSend` copies the message and blocks until the controller replies.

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

`aegis_proto.h` defines the native C ABI, including structure padding and native integer layout. Rebuild all guest binaries together when it changes.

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

Scheduling is checked at startup: controller **FIFO 62**, radar producer/IPC thread **FIFO 50**, resource-manager dispatch **FIFO 45**, and arithmetic stress workers **SCHED_OTHER 8**. Workers use explicit scheduling attributes and call `pthread_setschedparam` on entry, avoiding accidental inheritance of FIFO 50. IPC priority inheritance can temporarily elevate service execution above its base priority.

The watchdog follows **freshness supervision → degraded command → recovery**:

1. The first valid radar frame arms the watchdog. Subsequent radar ingress timestamps must be strictly increasing, not future-dated, and less than 150 ms old.
2. Before each `MsgReceive`, `TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, ...)` uses the remaining time to the last valid ingress plus 150 ms. Queries, malformed messages and connection pulses do not restart this deadline.
3. On expiry, the controller writes one 50% actuator command, sets `watchdog_tripped=1`, increments `watchdog_trips`, and records `watchdog_age_ns` at the detection check. The monitor remains latched without repeatedly filling the ring. It stays armed after any active session, including at low speed and between demo runs.
4. Fresh valid radar clears the degraded flag and resumes the nominal threshold rule. Cumulative trip count and last detection age remain available. A failsafe-write failure terminates the controller; a nominal-write failure returns an IPC error to the simulator. An independent recovery supervisor is not implemented.

Expiry replaces the previous command with 50%, including a previous 100% command. The receive timeout covers waiting for IPC; blocking actuator writes and service recovery require separate supervision.

During dropout, telemetry queries continue without refreshing radar validity. The dashboard shows HEALTHY or DEGRADED / FAILSAFE with the commanded pressure. Between scenarios it retains the last captured status.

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

## Benchmarks and verification

Captured December 15, 2026. Latency runs from the resource manager's radar ingress timestamp to completion of the controller's actuator `write()`. It includes radar read-back, IPC and the decision; it excludes sensor generation, actuator read-back verification, JSON, SSH and rendering. All samples are included; p95 uses nearest rank.

### Priority Isolation Impact (200 Samples, QEMU x86_64)

The change isolates the critical path at FIFO **62 / 50 / 45** and moves stress workers to **SCHED_OTHER 8**. Values are **milliseconds**, shown as **mean / p95**.

| Scenario | Before (`a440b57`) | After (`57ae040`) | Latest verified (`d04ea53`) |
|---|---:|---:|---:|
| Idle | 6.56 / 25.66 | 5.56 / 26.99 | 1.82 / 4.73 |
| 4 stress workers | **104.27 / 202.60** | **3.08 / 7.05** | **1.58 / 4.31** |

These are three separate runs. The large stress penalty disappeared after priority isolation; idle p95 was largely unchanged in the first comparison. Host scheduling varies between runs. The four arithmetic workers generate load; per-core utilization was not measured.

### Fault-Injection & Watchdog Verification (200 Slots per Scenario)

Latest run (`d04ea53`), through the HTTP dashboard on port 8081. Every scenario returned **`stats_ok: true`** with **zero dropped frames**.

| Scenario | Accepted | Rejected | Skipped | Failsafe frames | Verified behavior |
|---|---:|---:|---:|---:|---|
| Idle | 200 | 0 | 0 | 0 | Nominal threshold and actuator read-back |
| 4 stress workers | 200 | 0 | 0 | 0 | Priority-isolated pipeline under load |
| Malformed DLC | 180 | **20** | 0 | 0 | DLC 9 rejected with `EINVAL` |
| Sensor dropout | 150 | 0 | **50** | **5** | 150 ms deadline triggers 50% failsafe; fresh radar restores nominal control |

Status queries continue during dropout without renewing the radar deadline. Initial watchdog detection checks occurred at **155–160 ms** on the emulator. The earlier `57ae040` malformed run also recorded one watchdog frame caused by a timing gap; its latest rerun recorded none.

`scripts/verify_scenarios.py` checks the threshold outputs, actuator/counter accounting, rejection counts, watchdog age ≥150 ms, trip increments, failsafe pressure and final recovery. Raw captures are kept under ignored `output/`.

<details>
<summary>Full-precision measurements and earlier verification records</summary>

Values below are microseconds, preserving the recorded precision. Columns: accepted samples, minimum, mean, p95, maximum.

```text
Run        Scenario       n       Minimum       Mean           p95          Maximum
a440b57    Idle           200       685.006      6564.047      25657.845     123497.890
a440b57    Stress4        200     43485.337    104267.115     202595.566     468919.358
57ae040    Idle           200       586.534      5557.452      26992.403      53573.542
57ae040    Stress4        200       608.043      3076.694       7052.118      57726.890
57ae040    Malformed      180       489.925      1795.877       5452.729      26094.257
57ae040    Dropout        150       468.093      1717.177       3187.336      43939.698

Latest run (d04ea53), mean / p95:
Idle        1823.670 / 4731.249
Stress4     1578.175 / 4305.111
Malformed   1671.126 / 4890.835
Dropout     1628.735 / 5704.749
```

The two baseline latency runs each verified 400 writes and 400 reads, with no rejected or dropped frames. Baseline 80-slot fault tests accepted 72 malformed-mode frames and rejected 8; dropout accepted 60 and skipped 20. That version preceded the watchdog and held its last command during dropout.

The `57ae040` 200-slot fault runs accepted 180/rejected 20 in malformed mode and accepted 150/skipped 50 in dropout mode. They recorded one and five failsafe frames respectively, with counter checks passing. Initial dashboard smoke integration used 40 slots: 40 accepted for idle/stress, 36 accepted plus 4 rejected for malformed, and 30 accepted plus 10 skipped for dropout.

The latest portability run used auto-discovered tools and port 8081 because an older dashboard occupied 8080. Historical raw-cycle terminal output predates the clock fix and is excluded from these results. `CLOCK_MONOTONIC` replaced cross-vCPU raw-cycle subtraction and the overflow-prone `delta_cycles * 1e9` conversion.

</details>

## Verification and engineering lessons

- All three programs cross-compiled with `-Wall -Wextra` without warnings.
- Live guest benchmark and fault runs exited zero and verified actuator payloads plus exact counter deltas.
- PowerShell build/deploy/restart path passed its two-sample guest smoke check.
- Python syntax validation passed and HTML delivery was checked. Interactive browser rendering was not part of this verification.
- Resource-manager read replies are sent while frame storage is still valid, avoiding an iovec referring to an expired stack variable.
- Controller handles the named-channel connection handshake and disconnect pulses, validates radar messages, and refuses to run if FIFO scheduling cannot be established.

Next engineering steps: measure on native QNX hardware; instrument deadline overruns and CPU utilization; validate the chosen stale-sensor deceleration policy; add independent supervised service recovery; validate overload and concurrent-client handling; integrate a physical CAN driver and actuator model.
