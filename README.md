# HANGAR: QNX 8.0 on Firecracker & QEMU microVM

**Category:** Low-level Software (Board Support Components, VirtIO-MMIO Drivers, MicroVM Fleet Tooling)  
**QNX Version:** QNX SDP 8.0 (`qcc -Vgcc_ntox86_64`, `mkifs`) | **Target:** `x86_64` | **License:** Apache-2.0

HANGAR is a Board Support Package (BSP), interrupt-driven VirtIO-MMIO driver suite (including a native `x86_64` `io-sock` `devs-vtnet_mmio.so` driver), PVH ELF64 boot shim, and fleet orchestrator that boots **QNX 8.0** directly on **AWS Firecracker** and **QEMU `-M microvm`**—enabling shift-left virtual ECU fleets on a single laptop or CI runner.

---

## For Judges

| Criterion | HANGAR Evidence (Symbols & Behaviour) | Source / Proof |
|---|---|---|
| **Board Support Components** | Custom `mkifs` BSP (`startup-apic`, `procnto-smp-instr`, `ldqnx-64.so.2`), 8250 serial resource manager (`hangar_ser.c`, `/dev/ser1`), and ELF64 Xen PVH trampoline (`_start32` → `pvh_main`, `XEN_ELFNOTE_PHYS32_ENTRY`) that translates `hvm_start_info` memory maps via `build_multiboot_info()` (`0x2BADB002`) and installs a minimal ACPI 1.0 MADT via `ensure_acpi_madt()` when absent so `startup-apic` configures IOAPIC GSI `0..23` on Firecracker and QEMU `-M microvm` | [bsp/microvm.build](bsp/microvm.build), [pvh_boot.c](bsp/pvh_shim/pvh_boot.c), [pvh_entry.S](bsp/pvh_shim/pvh_entry.S) |
| **QNX Driver Development Kit & `io-sock`** | Native `x86_64` `io-sock` network driver (`devs-vtnet_mmio.so`: `vtnet_mmio_sysinit()`, `vtnet_rx_kthread()`, `vtnet_if_transmit()`, `vtnet_if_ioctl()`, `vtnet_hw_init()`, `vtnet_hw_tx()`, `vtnet_hw_wait_rx()`) built against SDP 8.0 `usr/include/devs/` FreeBSD `ifnet`/`mbuf`/`kthread` headers (filling the gap where SDP 8.0 ships `devs-vtnet_mmio.so` only for `aarch64le`), supporting both 12-byte MMIO v2 and 10-byte legacy MMIO v1 `virtio_net_hdr`. Block driver (`blk_init_device()`, `blk_xfer_chunk()`, `io_read()`, `io_write()`, `io_sync()`) links `-ldrvr`, negotiates `VIRTIO_F_VERSION_1`, attaches real IOAPIC interrupts via `hangar_mmio_attach_irq()` + `hangar_vring_wait_used()` (`InterruptAttachEvent` + `MsgReceivePulse` + `InterruptUnmask`, failing init if IRQ attach fails and resetting device on timeout), and mounts QNX6 via `devb-loopback` + `io-blk.so` + `fs-qnx6.so` | [vtnet_iosock.c](drivers/devs-vtnet_mmio/vtnet_iosock.c), [vtnet_mmio_hw.c](drivers/devs-vtnet_mmio/vtnet_mmio_hw.c), [virtio_mmio.c](drivers/common/virtio_mmio.c), [virtio_blk.c](drivers/virtio-blk/virtio_blk.c) |
| **Microkernel Isolation & Fault Resilience (M6)** | `hangar-blk` and `hangar-ser` run as isolated user-space resource managers (`/dev/vda`, `/dev/ser1`); `devs-vtnet_mmio.so` runs inside `io-sock` with a dedicated `kthread_add` RX worker and `hangar-net-supervisor` watchdog; `bsp/hangar.secpol` compiles via `secpolcompile` into `/etc/system/config/secpol.bin` (`secpolpush`/`secpolmonitor` included in IFS); `scripts/test-qnx-driver-restart.sh` kills `hangar-blk` (`slay -f hangar-blk`) mid-flight, restarts it without rebooting QNX, and verifies IOAPIC IRQ re-attachment and `/dev/vda` I/O recovery (`3 of 3` checks passed) | [virtio_blk.c](drivers/virtio-blk/virtio_blk.c), [hangar_ser.c](drivers/serial/hangar_ser.c), [hangar.secpol](bsp/hangar.secpol), [test-qnx-driver-restart.sh](scripts/test-qnx-driver-restart.sh) |
| **Real Fleet & Shift-Left CI** | `hangar up` (`launch_instance()`) launches N QNX 8.0 microVMs with per-ECU sparse VirtIO-Blk disks and optional VirtIO-Net (`--net`); `hangar verify --junit` (`cmd_verify()`) validates boot, block I/O, QNX6 mount, and TCP `:8080` hostfwd connectivity, emitting JUnit XML; `hangar snapshot` / `restore` (`cmd_snapshot()`, `restore_one()`) clones 100 Firecracker instances with per-clone `/drives/vda` overlays (`PATCH /drives/vda`), `GET /` `Running` check, and live `ksh` `/mnt/ecu_state.txt` + `HANGAR_CLONE_ALIVE` guest verification | [fleet/hangar.py](fleet/hangar.py), [boot-qnx8-firecracker.md](docs/codelab/boot-qnx8-firecracker.md) |

---

## QNX Evidence (Functional Counts)

*Compliant with QNX License Section 4.6(i): functional counts only; no QNX boot-time benchmarks or OS comparisons.*

- **VirtIO-MMIO Unit Tests (`make test-virtio`):** `3 of 3` passed (`test_cmdline_discovery`, `test_mmio_and_vring`, `test_net_config_and_queues`).
- **Firecracker QNX 8.0 VirtIO-Blk + QNX6 Mount (`scripts/test-qnx-fc-blk.sh`):** `4 of 4` checks passed (`irq_enabled=1`, `HANGAR_BLK_TEST PASS`, `HANGAR_MOUNT_TEST PASS` via `mkqnx6fs` + `mount -t qnx6 /dev/lo0 /mnt`, `HANGAR_READY id=fc-virtio-01`).
- **QEMU `-M microvm` 5-ECU Fleet with Rootless VirtIO-Net (`hangar up 5 --backend qemu --mem 64 --disk-mb 16 --net`):** `5 of 5 booted, 5 of 5 blk-ok, 5 of 5 mounted, 5 of 5 net-ok, 5 of 5 passed` — zero `sudo` required; every ECU verified end-to-end via `devs-vtnet_mmio.so` (`vtnet0`) TCP `:8080` hostfwd (`HANGAR_TCP_OK id=ecu-XXX`), `hangar-blk` (`irq=39, irq_enabled=1`), and QNX6 mount.
- **M6 Microkernel Driver Restartability (`scripts/test-qnx-driver-restart.sh`):** `3 of 3` checks passed (pre-kill VirtIO-Blk I/O OK, `slay -f hangar-blk` & re-attach with IOAPIC IRQ, post-restart `/dev/vda` 512B write+read resumed without rebooting QNX).
- **Firecracker QNX 8.0 TAP Bidirectional ICMP (`scripts/test-qnx-fc-net.sh`, optional with host TAP `hgrtap0`):** `3 of 3` checks passed (`HANGAR_NET_TEST PASS` guest `vtnet0` `10.0.2.15` → host TAP `10.0.2.2`, host → guest `10.0.2.15` ping, `HANGAR_READY id=fc-net-01 net=1`).
- **Firecracker 20-ECU Fleet (`hangar up 20 --backend firecracker --mem 64 --disk-mb 16`):** `20 of 20 booted, 20 of 20 blk-ok, 20 of 20 mounted, 0 of 20 net-ok, 20 of 20 passed` (JUnit XML generated at `build/junit.xml`).
- **Firecracker Snapshot & 100-Clone Restore (`hangar restore 100`):** `100 of 100 QNX microVM clones restored and running` (clones share the snapshotted guest `hangar.id=ecu-snap` in RAM while each clone receives its own `/tmp/hangar-disks/clone-XXX.img` via `PATCH /drives/vda`, passes `GET /` `state == "Running"`, and executes `cat /mnt/ecu_state.txt && echo HANGAR_CLONE_ALIVE` in QNX `ksh`).
- **Memory Sizing:** PVH Multiboot1 handoff passes the exact hypervisor memory map dynamically; `--mem 64` (minimum `--mem 48`) boots the full `io-sock` + `libcrypto.so.3` + `io-blk` + `ksh` IFS (`--mem 32` is insufficient for the 19.3 MiB IFS plus `io-sock`/`libcrypto.so.3`).

---

## Build & Run

### 1. Host Setup (WSL2 / Linux with `/dev/kvm`)
```bash
bash scripts/setup-host.sh
```

### 2. Build PVH Boot Shim & Run Unit Tests (No QNX SDP required)
```bash
make all
```

### 3. Build QNX 8.0 Drivers (`devs-vtnet_mmio.so`, `hangar-blk`, etc.) & MicroVM Image (Requires QNX SDP 8.0)
```bash
QNX_SDP=~/qnx800 bash scripts/build-qnx.sh
make -C bsp/pvh_shim qnx-pvh
```

### 4. Run Full Strict Verification Suite (Rootless QEMU Net + Firecracker Blk + 20-ECU Fleet + 100-Clone Restore)
```bash
bash tests/run_all_tests.sh
```

### 5. Launch a Virtual ECU Fleet & Collect JUnit Results
```bash
python3 fleet/hangar.py doctor
python3 fleet/hangar.py up 5 --backend qemu --mem 64 --disk-mb 16 --net
python3 fleet/hangar.py status
python3 fleet/hangar.py verify
python3 fleet/hangar.py down
```

### 6. Snapshot & Restore 100 QNX Clones (Per-Clone Disk Overlay + Live Guest Check)
```bash
python3 fleet/hangar.py snapshot --out /tmp/hangar-snap
python3 fleet/hangar.py restore 100 --snap /tmp/hangar-snap
python3 fleet/hangar.py down
```

---

## License
Apache-2.0 — see [LICENSE](LICENSE).
