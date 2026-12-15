## Inspiration
In modern software-defined vehicles, safety-critical Advanced Driver Assistance Systems (ADAS) like Autonomous Emergency Braking (AEB) cannot afford unbounded OS jitter or monolithic kernel failures. When a vehicle is traveling at $95\text{ km/h}$ ($\approx 26.4\text{ m/s}$), every $100\text{ ms}$ of scheduling delay translates into $2.64\text{ meters}$ of lost stopping distance—easily the difference between a safe stop and a collision.

I built **Aegis-CAN: Microsecond ADAS Safety Bus** on **QNX Neutrino RTOS 8.0** to demonstrate how a true microkernel architecture isolates hardware drivers in user space, enforces strict real-time priority preemption, and guarantees failsafe braking even under heavy CPU contention or sensor dropouts.

## What it does
Aegis-CAN is an end-to-end deterministic CAN-bus safety pipeline and live telemetry suite running on QNX Neutrino 8.0 (`x86_64`):

* **User-Space Virtual CAN Resource Manager (`/dev/vcan0`):** A custom QNX character driver (`vcan_resmgr`) built with `iofunc` callbacks, a 64-slot circular ring buffer, `CLOCK_MONOTONIC` nanosecond ingress timestamping, DLC frame validation, and custom `devctl()` diagnostic counters (`rx`, `tx`, `dropped`, `rejected`). Because it runs in user space rather than the kernel, a driver fault cannot crash the OS.
* **Hard Real-Time AEB Controller (`aeb_controller`):** Locked to `SCHED_FIFO` at **Priority 62**, receiving synchronous QNX Native IPC messages (`MsgSend` / `MsgReceive` / `MsgReply`) over a named channel (`aegis_aeb_ctrl`). Whenever radar obstacle distance drops below $1200\text{ cm}$ at speeds above $20\text{ km/h}$, it immediately computes actuation latency and writes a `100%` emergency brake command (`CAN ID 0x080`) back to `/dev/vcan0`.
* **150 ms Stale-Sensor Watchdog & Failsafe Mode:** Using QNX's `TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, ...)`, the controller tracks the timestamp of the last valid radar frame (`CAN ID 0x101`). If radar telemetry stalls for more than $150\text{ ms}$, the controller transitions into a degraded failsafe state (`50%` braking on `0x080`), increments `watchdog_trips`, and automatically recovers once valid sensor frames resume.
* **Sensor Simulator & Live Host Telemetry Dashboard:** `sensor_sim` generates 20 Hz radar/wheel-speed traffic alongside built-in fault-injection modes (4-thread CPU saturation, malformed DLC frames, and sensor dropouts), streaming JSON telemetry to a zero-dependency Python web dashboard (`http://127.0.0.1:8080`) for live visualization and verification.

## How I built it
1. **Protocol & Binary Contracts (`aegis_proto.h`):** Defined fixed-width CAN frames (`0x101` Radar Obstacle, `0x102` Wheel Speed, `0x080` Brake Actuator), QNX native `devctl` macros (`__DIOF` / `__DION`), and synchronous IPC message structs.
2. **QNX Microkernel Services (C11 / `qcc`):**
   * `vcan_resmgr.c` (`SCHED_FIFO` Priority 45): Implements `io_read`, `io_write`, and `io_devctl` on `/dev/vcan0`, validating DLC bounds (`<= 8` bytes) and stamping every frame with `CLOCK_MONOTONIC` nanoseconds.
   * `aeb_controller.c` (`SCHED_FIFO` Priority 62): Attaches a QNX IPC channel, enforces the $150\text{ ms}$ stale-radar receive timeout, executes deterministic braking logic, and writes actuator frames back to `/dev/vcan0`.
   * `sensor_sim.c` (Acquisition at `SCHED_FIFO` Priority 50, Stress Workers at `SCHED_OTHER` Priority 8): Bridges `/dev/vcan0` to `aeb_controller` via `MsgSend()`, verifies actuator read-back counters, and exposes CLI flags for stress threads, malformed DLC injection, and periodic packet dropouts.
3. **Portable Automation & Live Dashboard (`scripts/`):** Built a PowerShell runner (`run_demo.ps1`) with dynamic QNX SDP, QEMU, and OpenSSH path discovery, a standard-library Python dashboard (`dashboard.py` + `dashboard.html`) with live canvas plots, and an automated integration verifier (`verify_scenarios.py`).

## Challenges I ran into
* **QNX 8.0 `devctl` & `libc` Threading Differences:** Standard BSD `_IOR`/`_IO` macros triggered implicit-declaration errors under `qcc -Wall -Wextra`, and linking `-lpthread` failed because QNX Neutrino integrates POSIX threads directly into `libc`. Migrating to `<devctl.h>` (`__DIOF`/`__DION`) and removing `-lpthread` produced clean, zero-warning builds.
* **Cross-vCPU TSC Drift & 64-Bit Overflow:** Initial latency calculations using `ClockCycles()` suffered from 64-bit multiplication overflow and virtual CPU RDTSC drift under QEMU TCG emulation on Windows. Standardizing on kernel-synchronized `clock_gettime(CLOCK_MONOTONIC, &ts)` nanosecond timestamps resolved both issues.
* **Producer Priority Inversion Under CPU Stress:** Spawning 4 CPU stress threads at the same default scheduling priority as the radar producer initially starved frame generation (`p95` latency spiked to $202.60\text{ ms}$). Isolating the real-time pipeline (`FIFO 62 / 50 / 45`) and explicitly demoting stress workers to `SCHED_OTHER` Priority 8 eliminated producer starvation.
* **QEMU SLIRP Networking & SSH/SCP Cipher Negotiation:** Configuring `virtio-net-pci` (`vtnet0`) with host port forwarding (`2222 -> 22`) and enforcing `aes128-ctr` with `hmac-sha2-256` enabled reliable automated binary deployment to QNX's writable `/tmp/` filesystem.

## Accomplishments that I'm proud of
* **Dramatic Priority-Isolation Latency Drop:** Under 4-thread CPU saturation on a 2-vCPU QEMU guest, priority isolation reduced mean end-to-end actuation latency from **$104.27\text{ ms}$ down to $3.08\text{ ms}$** (and `p95` latency from **$202.60\text{ ms}$ down to $7.05\text{ ms}$**)—outperforming even my unisolated idle baseline—with **zero dropped frames** (`tx == rx`).
* **Verified Fault Tolerance Across All 4 Scenarios:** Automated verification passes 100% across Idle (`200/200` frames), 4-Thread CPU Stress (`200/200` frames), Malformed DLC Injection (`180` accepted, `20` rejected cleanly), and Sensor Dropout (`50` skipped slots, `5` deterministic $150\text{ ms}$ watchdog failsafe triggers, and clean recovery).
* **Zero-Hardcode Portability:** Built auto-discovery for QNX SDP 8.0, QEMU, OpenSSH, and Python so any judge or developer can clone and run the full demo out of the box.

## What I learned
* **Architecture Beats Raw Clock Speed:** Priority inheritance, deterministic `SCHED_FIFO` scheduling, and synchronous zero-copy message passing (`MsgSend`/`MsgReceive`) allow a microkernel to maintain bounded control loops even when background threads saturate every available core.
* **Watchdogs Are Non-Negotiable in Safety Loops:** In real-time control, silence from a sensor is just as dangerous as a hazard reading; using `TimerTimeout` on `MsgReceive` ensures malformed traffic or telemetry queries never mask a dead radar sensor.

## What's next for Aegis-CAN: Microsecond ADAS Safety Bus
* **Bare-Metal Hardware Deployment:** Deploy Aegis-CAN onto physical QNX 8.0 ARM64/x86 automotive boards (such as Raspberry Pi 4 or NXP S32G) with physical SocketCAN/SPI CAN transceivers to measure sub-$50\mu\text{s}$ hardware actuation bounds without hypervisor overhead.
* **Multi-Sensor Fusion & Redundant Voting:** Add dual-radar + LiDAR plausibility cross-checking and CRC-16 frame integrity verification inside `vcan_resmgr` to detect spoofed or degraded sensors before braking actuation.