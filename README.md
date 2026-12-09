# HANGAR: QNX 8.0 on Firecracker & QEMU microVM

**Category:** Low-level Software (Board Support Components, VirtIO-MMIO Drivers, MicroVM Fleet Tooling)  
**QNX Version:** QNX SDP 8.0 (`qcc -Vgcc_ntox86_64`, `mkifs`) | **Target:** `x86_64` | **License:** Apache-2.0

HANGAR is a Board Support Package (BSP), interrupt-driven VirtIO-MMIO driver suite (including a native `x86_64` `io-sock` `devs-vtnet_mmio.so` driver), PVH ELF64 boot shim, and fleet orchestrator that boots **QNX 8.0** directly on **AWS Firecracker** and **QEMU `-M microvm`**—enabling shift-left virtual ECU fleets on a single laptop or CI runner.

---

## For Judges

| Criterion | HANGAR Evidence | Source / Proof |
|---|---|---|
| **Board Support Components** | Custom `mkifs` BSP (`startup-apic`, `procnto-smp-instr`, `ldqnx-64.so.2`), 8250 serial resource manager (`/dev/ser1`), and ELF64 Xen PVH trampoline (`XEN_ELFNOTE_PHYS32_ENTRY`) that translates the hypervisor `hvm_start_info` memory map to Multiboot1 (`0x2BADB002`) and installs a minimal ACPI 1.0 MADT when absent so `startup-apic` configures IOAPIC GSI `0..23` on Firecracker and QEMU `-M microvm` | [bsp/microvm.build](bsp/microvm.build), [bsp/pvh_shim/](bsp/pvh_shim/pvh_boot.c) |
| **QNX Driver Development Kit & `io-sock`** | Native `x86_64` `io-sock` network driver (`devs-vtnet_mmio.so`) built against QNX SDP 8.0's `usr/include/devs/` FreeBSD `ifnet`/`mbuf`/`kthread` DDK headers (filling the gap where SDP 8.0 ships `devs-vtnet_mmio.so` only for `aarch64le`), plus `libdrvr` interrupt-driven (`InterruptAttachEvent` + `MsgReceivePulse`) VirtIO-MMIO block (`/dev/vda` → `devb-loopback` → `io-blk.so`/`fs-qnx6.so`) with `VIRTIO_F_VERSION_1` negotiation | [drivers/devs-vtnet_mmio/](drivers/devs-vtnet_mmio/vtnet_iosock.c), [drivers/common/virtio_mmio.c](drivers/common/virtio_mmio.c), [drivers/virtio-blk/virtio_blk.c](drivers/virtio-blk/virtio_blk.c) |
| **Microkernel Isolation & Fault Resilience** | `hangar-blk` and `hangar-ser` run as isolated user-space resource managers (`/dev/vda`, `/dev/ser1`) with `SIGTERM` teardown; `devs-vtnet_mmio.so` runs inside `io-sock` with a dedicated `kthread` RX worker | [drivers/virtio-blk/virtio_blk.c](drivers/virtio-blk/virtio_blk.c), [drivers/serial/hangar_ser.c](drivers/serial/hangar_ser.c) |
| **Real Fleet & Shift-Left CI** | `hangar up` launches N QNX 8.0 microVMs with per-ECU sparse VirtIO-Blk disks; `hangar verify --junit` validates boot, block I/O, QNX6 mount, and (when configured) real `vtnet0`↔host networking, emitting JUnit XML; `hangar snapshot`/`restore` clones 100 Firecracker instances with per-clone `/drives/vda` disk overlays and `GET /` `Running` verification | [fleet/hangar.py](fleet/hangar.py), [docs/codelab/boot-qnx8-firecracker.md](docs/codelab/boot-qnx8-firecracker.md) |

---

## QNX Evidence (Functional Counts)

*Compliant with QNX License Section 4.6(i): functional counts only; no QNX boot-time benchmarks or OS comparisons.*

- **VirtIO-MMIO Unit Tests (`make test-virtio`):** `3 of 3` passed (`test_cmdline_discovery`, `test_mmio_and_vring`, `test_net_config_and_queues`).
- **Firecracker QNX 8.0 VirtIO-Blk + QNX6 Mount (`scripts/test-qnx-fc-blk.sh`):** `4 of 4` checks passed (`irq_enabled=1`, `HANGAR_BLK_TEST PASS`, `HANGAR_MOUNT_TEST PASS` via `mkqnx6fs` + `mount -t qnx6 /dev/lo0 /mnt`, `HANGAR_READY id=fc-virtio-01`).
- **Firecracker QNX 8.0 `io-sock` `devs-vtnet_mmio.so` (`scripts/test-qnx-fc-net.sh`):** `3 of 3` checks passed (`HANGAR_NET_TEST PASS` guest `vtnet0` `10.0.2.15` → host TAP `10.0.2.2`, host → guest `10.0.2.15` ping, `HANGAR_READY id=fc-net-01 net=1`).
- **QEMU `-M microvm` 5-ECU Fleet (`hangar up 5 --backend qemu --disk-mb 16`):** `5 of 5 booted, 5 of 5 blk-ok, 5 of 5 mounted, 0 of 5 net-ok, 5 of 5 passed` (`hangar-blk` attaches at `0xfeb02e00`, `irq=39`, `irq_enabled=1`).
- **Firecracker 20-ECU Fleet (`hangar up 20 --backend firecracker --disk-mb 16`):** `20 of 20 booted, 20 of 20 blk-ok, 20 of 20 mounted, 0 of 20 net-ok, 20 of 20 passed` (JUnit XML generated at `build/junit.xml`).
- **Firecracker Snapshot & 100-Clone Restore (`hangar restore 100`):** `100 of 100 QNX microVM clones restored and running` (each clone assigned its own `/tmp/hangar-disks/clone-XXX.img` via `PATCH /drives/vda` and verified `state == "Running"` via `GET /`).
- **Dynamic Memory Sizing (`--mem 32`):** PVH Multiboot1 handoff passes the exact hypervisor memory map (`0x01f00000` above 1 MiB) so `startup-apic` and `hangar-blk` (`irq=5, irq_enabled=1`) boot cleanly without hardcoded `-M` (full `io-sock` + `libcrypto.so.3` + `io-blk` IFS requires `--mem 48+`).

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

### 4. Run Strict Firecracker & QEMU Verification
```bash
bash tests/run_all_tests.sh
```

### 5. Launch a Virtual ECU Fleet & Collect JUnit Results
```bash
python3 fleet/hangar.py up 20 --backend firecracker --mem 64 --disk-mb 16
python3 fleet/hangar.py verify --junit build/junit.xml
python3 fleet/hangar.py down
```

### 6. Snapshot & Restore 100 QNX Clones (Per-Clone Disk Overlay)
```bash
python3 fleet/hangar.py snapshot --out /tmp/hangar-snap
python3 fleet/hangar.py restore 100 --snap /tmp/hangar-snap
python3 fleet/hangar.py down
```

---

## License
Apache-2.0 — see [LICENSE](LICENSE).
