<div align="center">

# HANGAR

**QNX 8.0 on Firecracker and QEMU microVMs: a board support package, virtio-MMIO drivers and a virtual-ECU fleet tool.**

Boot one QNX image as a hundred isolated virtual ECUs on a laptop or a CI runner.

[![CI](https://github.com/saanvikrishna/hanger/actions/workflows/ci.yml/badge.svg)](https://github.com/saanvikrishna/hanger/actions/workflows/ci.yml)
![QNX SDP 8.0](https://img.shields.io/badge/QNX-SDP%208.0-0a7bbb)
![Target x86_64](https://img.shields.io/badge/target-x86__64-555)
![Firecracker | QEMU microvm](https://img.shields.io/badge/VMM-Firecracker%20%7C%20QEMU%20microvm-orange)
[![License: Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-blue)](LICENSE)

**[▶ Watch the 3-minute demo](https://youtu.be/IniqXCbbjUw)**

**Category:** Low-level Software (board support components and device drivers)

</div>

---

## For judges

| | |
|---|---|
| **What it is** | A QNX 8.0 board support package for microVMs. It includes a PVH boot shim, interrupt-driven virtio-MMIO block and network drivers, a console driver, an enforced security policy, and a fleet CLI that launches, verifies, snapshots and clones QNX virtual ECUs. |
| **Runs on** | QNX SDP 8.0 guests, x86_64, on Firecracker v1.18 and QEMU 8.2 `-M microvm` (Linux or WSL2 with KVM) |
| **Try it** | `bash scripts/setup-host.sh` → `QNX_SDP=~/qnx800 bash scripts/build-qnx.sh && make -C bsp/pvh_shim qnx-pvh` → `bash tests/run_all_tests.sh` |
| **Key files** | [`pvh_boot.c`](bsp/pvh_shim/pvh_boot.c) · [`virtio_blk.c`](drivers/virtio-blk/virtio_blk.c) · [`vtnet_iosock.c`](drivers/devs-vtnet_mmio/vtnet_iosock.c) · [`hangar.secpol`](bsp/hangar.secpol) · [`hangar.py`](fleet/hangar.py) |
| **Demo video** | [youtu.be/IniqXCbbjUw](https://youtu.be/IniqXCbbjUw): every feature running live on QNX 8.0 |
| **Deep dive** | [Architecture](docs/architecture.md) · [Codelab: boot QNX 8.0 on Firecracker](docs/codelab/boot-qnx8-firecracker.md) |

## Why it matters

Software-defined vehicles are tested by running ECU software in CI long before hardware exists. Teams want hundreds of disposable ECU instances per pipeline run: fast to start, isolated from each other, cheap enough to throw away. MicroVMs are built for that. They are the technology behind serverless platforms, where thousands of minimal VMs start and stop on demand.

QNX is the OS inside many of those ECUs, but a stock QNX image expects a PC: a BIOS, PCI enumeration and ACPI-described devices. A microVM has none of these. HANGAR is the missing layer. With it, the same QNX 8.0 image boots on Firecracker or QEMU microvm, finds its storage and network devices, isolates every driver in its own least-privilege process, and reports a clean pass/fail per instance to a CI system.

**Why QNX is the right guest:** the drivers HANGAR adds are ordinary QNX processes. A storage or network driver can be killed in the middle of I/O and brought back without rebooting the ECU, and the security policy confines each driver to its own device path and abilities. Those properties come from the QNX microkernel, and HANGAR exercises both of them in its test suite.

## See it work

One image, booted on Firecracker. The PVH shim injects this instance's identity and device list, the drivers come up on real IOAPIC interrupts, and the agent reports readiness:

```text
[HANGAR-PVH] QNX 8.0 microVM PVH boot shim active
[HANGAR-PVH] cmdline: console=ttyS0 hangar.id=fc-virtio-01 pci=off virtio_mmio.device=4K@0xc0001000:5
[HANGAR-PVH] discovered virtio_mmio.device=4K@0xc0001000:5
[HANGAR-PVH] Handing off to QNX 8.0 startup (MB1) @ 0x0000000000402008...
HANGAR: QNX 8.0 microVM BSP booting...
hangar-blk: attached virtio-blk @ 0xc0001000 (32768 sectors, irq=5, irq_enabled=1, flush=0)
HANGAR_BLK_TEST PASS (/dev/vda 512B write+read verified)
HANGAR_MOUNT_TEST PASS (/dev/lo0 -> /mnt qnx6fs verified)
HANGAR_READY id=fc-virtio-01 blk=1 lo=1 net=0
```

The full suite, from `bash tests/run_all_tests.sh`:

```text
=== 1. Host: PVH shim build + virtio-MMIO unit tests ===
ALL VIRTIO TESTS PASSED (7/7)
=== 2. Firecracker: interrupt-driven virtio-blk + QNX6 mount ===
Firecracker QNX 8.0 Blk+Mount Checks: 4 of 4 passed
=== 3. QEMU microvm: 5-ECU fleet with disk, QNX6 mount and virtio-net TCP ===
5 of 5 booted, 5 of 5 blk-ok, 5 of 5 mounted, 5 of 5 net-ok, 5 of 5 passed
=== 4. Driver restartability: block storage stack ===
Block driver restart: 4 of 4 checks passed
=== 5. Driver restartability: network stack ===
Network driver restart: 4 of 4 checks passed
=== 6. QNX security policy enforcement ===
QNX security policy enforcement: 4 of 4 checks passed
=== 7. Firecracker: 20-ECU fleet with disk + QNX6 mount ===
20 of 20 booted, 20 of 20 blk-ok, 20 of 20 mounted, net-ok n/a (not attached), 20 of 20 passed
=== 8. Firecracker: snapshot + 100 clones with per-clone identity and disk isolation ===
100 of 100 QNX microVM clones restored and wrote+read back a unique token; 100 of 100 disk images isolated (own token only); 100 of 100 passed
=== ALL HANGAR TESTS PASSED ===
```

## Features

- **Boots QNX 8.0 on microVMs.** A PVH ELF64 shim translates `hvm_start_info` into the Multiboot hand-off QNX startup expects. It also builds an ACPI MADT when the VMM provides none, so `startup-apic` routes real IOAPIC interrupts.
- **One image, many identities.** The shim patches each instance's ECU id and virtio device list into the IFS at boot. No per-ECU image builds.
- **Storage driver.** `hangar-blk` serves `/dev/vda` as a QNX resource manager. It is interrupt-driven, bounds-checked and durable (`VIRTIO_BLK_F_FLUSH` backs `fsync`), resets and recovers a stalled device, and is mounted as QNX6 through `io-blk`.
- **Native x86_64 io-sock network driver.** `devs-vtnet_mmio.so` is built against the SDP 8.0 io-sock headers, with per-descriptor TX/RX DMA buffers, validated receive lengths and interface counters. It supports legacy and modern virtio-MMIO.
- **Console driver.** `hangar-ser` provides `/dev/ser1` with interrupt-driven RX, termios canonical/echo handling, readers that never stall the console, and terminal sessions with job control.
- **Driver restartability.** Killing `hangar-blk` mid-mount or `io-sock` mid-traffic is recovered without a reboot. File contents and TCP service survive.
- **Enforced least privilege.** Each service runs under its own security type with `on -T`; the HANGAR drivers also run as non-root users.
- **Fleet tool for CI.** `hangar up / verify / snapshot / restore / shell` launches 20 Firecracker or 5 networked QEMU ECUs, verifies each one, emits JUnit XML and restores 100 isolated clones from one snapshot.

## Architecture

![HANGAR architecture: the fleet tool starts Firecracker or QEMU microvm; the PVH boot shim hands off to QNX startup; the HANGAR drivers bring up the console, storage and networking inside each QNX guest](docs/hangar-architecture.svg)

| Layer | Component | Source |
|---|---|---|
| Boot | PVH entry, long mode, Multiboot + ACPI MADT hand-off, per-instance boot info | [`bsp/pvh_shim/`](bsp/pvh_shim) |
| Image | IFS buildfile, boot script, service types | [`bsp/microvm.build`](bsp/microvm.build) |
| Policy | Security types and rules for every service | [`bsp/hangar.secpol`](bsp/hangar.secpol) |
| Drivers | virtio-MMIO core, block, network (io-sock), console, agent | [`drivers/`](drivers) |
| Fleet | Launch, verify (JUnit), snapshot, clone | [`fleet/hangar.py`](fleet/hangar.py) |
| Tests | Unit tests + QNX guest integration tests | [`tests/`](tests), [`scripts/`](scripts) |

The full design, from the boot sequence through the driver internals to the policy, is in [docs/architecture.md](docs/architecture.md).

## Evidence of QNX use

| QNX 8.0 technology | Where it is used |
|---|---|
| **Startup and boot customization** | `bsp/microvm.build`: custom IFS for `startup-apic` + `procnto-smp-instr` with a typed boot script. `bsp/pvh_shim/pvh_boot.c`: `pvh_main()`, `build_multiboot_info()`, `ensure_acpi_madt()`. `pvh_entry.S`: `_pvh_start`, `pvh_handoff_mb1`. |
| **Resource managers** | `hangar-blk` (`/dev/vda`: `io_read()`, `io_write()`, `io_sync()`) and `hangar-ser` (`/dev/ser1`: `io_read()`, `io_write()`, `io_devctl()`, `io_unblock()`, `io_close_ocb()`), built on `resmgr_attach()`, `iofunc_*`, `dispatch_*`, `pulse_attach()`. |
| **Interrupt handling** | `hangar_mmio_attach_irq()` uses `InterruptAttachEvent()` + `SIGEV_PULSE` + `MsgReceivePulse()` + `TimerTimeout()` + `InterruptUnmask()` (`drivers/common/virtio_mmio.c`). `hangar-ser` uses `SIGEV_INTR` + `InterruptWait()`. |
| **Native message passing** | Pulses drive I/O completion and console wakeups (`MsgSendPulse()`, `message_connect()`); blocked readers are replied to with `MsgReply()`/`MsgError()`. |
| **io-sock driver model** | `devs-vtnet_mmio.so`: `SYSINIT`/`SYSUNINIT`, `if_alloc()`, `ether_ifattach()`, `if_input()` under `NET_EPOCH`, `kthread_add()`, `m_devget()`/`m_copydata()`, `if_inc_counter()`. |
| **Block stack** | `devb-loopback` + `io-blk.so` + `fs-qnx6.so` mount the virtio disk; `mkqnx6fs` formats blank ECU disks. |
| **Physical memory and DMA** | `mmap_device_memory()`, `mmap(MAP_PHYS \| MAP_ANON)`, `mem_offset64()` with contiguity checks, `ThreadCtl(_NTO_TCTL_IO)`. |
| **Security policies** | `bsp/hangar.secpol` compiled with `secpolcompile`, rules recorded with `secpolgenerate`, pushed with `secpolpush`, enforced with `on -T` (`scripts/test-qnx-secpol.py`). |
| **Microkernel fault isolation** | `slay -s KILL` of `hangar-blk` and `io-sock` with recovery and no reboot (`scripts/test-qnx-driver-restart.py`, `scripts/test-qnx-net-restart.py`). |

All counts in this README are pass/fail counts of HANGAR's own tests.

## Build and run

**Requirements:** QNX SDP 8.0 (`qcc -Vgcc_ntox86_64`, `mkifs`, `secpolcompile`) · x86_64 Linux or WSL2 with read/write `/dev/kvm` · QEMU 8.2+ with `microvm` · Firecracker 1.10+ · Python 3.10+.

```bash
# 1. Host tools (installs Firecracker into ~/.local/bin, checks QEMU and KVM)
bash scripts/setup-host.sh

# 2. Host build + unit tests (no QNX SDP needed)
make all

# 3. QNX drivers, policy and IFS, then the bootable PVH image
QNX_SDP=~/qnx800 bash scripts/build-qnx.sh
make -C bsp/pvh_shim qnx-pvh

# 4. Everything: unit tests, guest tests, fleets, restarts, policy, 100 clones
bash tests/run_all_tests.sh
```

Run a fleet yourself (`./hangar` is the same CLI as `python3 fleet/hangar.py`):

```bash
python3 fleet/hangar.py doctor
python3 fleet/hangar.py up 5 --backend qemu --disk-mb 16 --net
python3 fleet/hangar.py verify --junit build/junit.xml
python3 fleet/hangar.py down

python3 fleet/hangar.py snapshot --out /tmp/hangar-snap
python3 fleet/hangar.py restore 100 --snap /tmp/hangar-snap
python3 fleet/hangar.py down

python3 fleet/hangar.py shell     # QNX console of one ECU (Ctrl-A then X to power off)
```

Firecracker networking uses a host TAP device. Create `hgrtap0` (10.0.2.2/24), and `tests/run_all_tests.sh` also runs the Firecracker network test (`scripts/test-qnx-fc-net.py`). Rootless QEMU networking needs no setup.

## Repository layout

```text
bsp/
  microvm.build            QNX IFS buildfile and typed boot script
  hangar.secpol            security policy (all services)
  pvh_shim/                PVH entry, long mode, Multiboot/ACPI hand-off
drivers/
  common/virtio_mmio.[ch]  virtio-MMIO transport, virtqueues, IRQ + pulses
  virtio-blk/              hangar-blk: /dev/vda resource manager
  devs-vtnet_mmio/         io-sock virtio-net driver (vtnet0)
  serial/                  hangar-ser: /dev/ser1 resource manager
  agent/                   hangar-agent: per-ECU readiness and health
fleet/hangar.py            fleet CLI: up, verify, snapshot, restore, shell
hangar                     CLI launcher (./hangar <command>)
scripts/                   build, host setup, network supervisor, guest tests
tests/                     unit tests and the full suite runner
docs/                      architecture guide, diagram and codelab
```

## License

Apache-2.0. See [LICENSE](LICENSE).
