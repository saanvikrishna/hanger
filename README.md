# HANGAR: QNX 8.0 on Firecracker & QEMU microVM

**Category:** Low-level Software (Board Support Components, VirtIO-MMIO Drivers, MicroVM Fleet Tooling)  
**QNX Version:** QNX SDP 8.0 (`qcc -Vgcc_ntox86_64`, `mkifs`) | **Target:** `x86_64` | **License:** Apache-2.0

HANGAR is a Board Support Package (BSP), interrupt-driven VirtIO-MMIO driver suite, PVH ELF64 boot shim, and fleet orchestrator that boots **QNX 8.0** directly on **AWS Firecracker** and **QEMU `-M microvm`**—enabling shift-left virtual ECU fleets on a single laptop or CI runner.

---

## For Judges

| Criterion | HANGAR Evidence | Source / Proof |
|---|---|---|
| **Board Support Components** | Custom `mkifs` BSP (`startup-apic`, `procnto-smp-instr`, `ldqnx-64.so.2`), 8250 serial resource manager (`/dev/ser1`), and ELF64 Xen PVH trampoline (`XEN_ELFNOTE_PHYS32_ENTRY`) booting on Firecracker & QEMU `microvm` | [bsp/microvm.build](bsp/microvm.build), [bsp/pvh_shim/](bsp/pvh_shim/pvh_entry.S) |
| **QNX Driver Development Kit** | Drivers link QNX's `libdrvr` (`-ldrvr`, `<drvr/support.h>`), use `InterruptAttachEvent` + `MsgReceivePulse` for interrupt-driven VirtIO-MMIO, plug into `io-blk.so`/`fs-qnx6.so` via `devb-loopback` (`/dev/vda` → `/dev/lo0` → `/mnt`), and bridge `io-sock` (`/dev/tap0`). *(Note: SDP 8.0 Education baseline does not ship commercial `devb-*` CAM XPT or `io-sock` `devs-*` kernel headers, so HANGAR integrates cleanly via `libdrvr`, `devb-loopback`, and `io-sock` `/dev/tap0`.)* | [drivers/common/virtio_mmio.c](drivers/common/virtio_mmio.c), [drivers/virtio-blk/virtio_blk.c](drivers/virtio-blk/virtio_blk.c), [drivers/virtio-net/virtio_net.c](drivers/virtio-net/virtio_net.c) |
| **Microkernel Isolation & Fault Resilience** | `hangar-blk`, `hangar-net`, and `hangar-ser` run as isolated user-space resource managers (`/dev/vda`, `/dev/vnet0`, `/dev/ser1`) with clean `SIGTERM` teardown and live restartability (`slay` + restart) | [drivers/virtio-net/virtio_net.c](drivers/virtio-net/virtio_net.c), [drivers/serial/hangar_ser.c](drivers/serial/hangar_ser.c) |
| **Real Fleet & Shift-Left CI** | `hangar up` launches N QNX 8.0 microVMs with per-ECU sparse VirtIO-Blk disks; `hangar verify --junit` validates boot, block I/O, QNX6 mount, and `io-sock` networking, emitting JUnit XML; `hangar snapshot`/`restore` clones 100 QNX instances from a single Firecracker snapshot | [fleet/hangar.py](fleet/hangar.py), [docs/codelab/boot-qnx8-firecracker.md](docs/codelab/boot-qnx8-firecracker.md) |

---

## QNX Evidence (Functional Counts)

*Compliant with QNX License Section 4.6(i): functional counts only; no QNX boot-time benchmarks or OS comparisons.*

- **VirtIO-MMIO Unit Tests (`make test-virtio`):** `3 of 3` passed (`test_cmdline_discovery`, `test_mmio_and_vring`, `test_net_config_and_queues`).
- **Firecracker QNX 8.0 Integration (`scripts/test-qnx-fc-blk.sh`):** `4 of 4` checks passed (`HANGAR_BLK_TEST PASS`, `HANGAR_MOUNT_TEST PASS` via `mkqnx6fs` + `mount -t qnx6 /dev/lo0 /mnt`, `HANGAR_NET_TEST PASS` via `io-sock` `tap0`, `HANGAR_READY id=fc-virtio-01`).
- **Real QNX 8.0 Fleet with Per-ECU Disk + Mount + Net (`hangar up 20 --disk-mb 16`):** `20 of 20 booted, 20 of 20 blk-ok, 20 of 20 mounted, 20 of 20 net-ok, 20 of 20 passed` (JUnit XML generated at `build/junit.xml`).
- **QNX 8.0 100-ECU Firecracker Fleet:** `100 of 100 microVMs reached ready`, `100 of 100 virtual ECUs passed`.
- **QNX 8.0 Firecracker Snapshot & Clone Restore (`hangar restore 100`):** `100 of 100 QNX microVM clones restored and running`.
- **QNX 8.0 QEMU `-M microvm` Fleet:** `20 of 20 microVMs reached ready`, `20 of 20 virtual ECUs passed`.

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

### 3. Build QNX 8.0 Drivers & MicroVM Image (Requires QNX SDP 8.0)
```bash
QNX_SDP=~/qnx800 bash scripts/build-qnx.sh
make -C bsp/pvh_shim qnx-pvh
```

### 4. Run Strict Firecracker QNX 8.0 Verification
```bash
python3 scripts/test-qnx-fc-blk.sh
```

### 5. Launch a Virtual ECU Fleet & Collect JUnit Results
```bash
python3 fleet/hangar.py up 20 --backend firecracker --mem 64 --disk-mb 16
python3 fleet/hangar.py verify --junit build/junit.xml
python3 fleet/hangar.py down
```

### 6. Snapshot & Restore 100 QNX Clones
```bash
python3 fleet/hangar.py snapshot --out /tmp/hangar-snap
python3 fleet/hangar.py restore 100 --snap /tmp/hangar-snap
python3 fleet/hangar.py down
```

---

## License
Apache-2.0 — see [LICENSE](LICENSE).
