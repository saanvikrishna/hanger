# Codelab: Boot QNX 8.0 on AWS Firecracker

**Target:** `x86_64` | **QNX Version:** QNX SDP 8.0 | **Hypervisors:** Firecracker v1.18.0 & QEMU `-M microvm`

## What You Will Build
A minimal QNX 8.0 Board Support Package (BSP) that boots on **AWS Firecracker** and **QEMU `-M microvm`** using a Xen PVH ELF64 trampoline (`pvh_boot.c` translating `hvm_start_info` to Multiboot1 `0x2BADB002` + minimal ACPI MADT for IOAPIC GSI `0..23`), `startup-apic`, interrupt-driven VirtIO-MMIO block storage mounted with `fs-qnx6.so`, and a native `x86_64` `io-sock` `devs-vtnet_mmio.so` network driver.

## Prerequisites
- Linux host or WSL2 with `/dev/kvm` read/write access
- QNX SDP 8.0 (`source ~/qnx800/qnxsdp-env.sh`)
- Firecracker (`v1.10+`) and QEMU (`8.0+`)

## Step 1: Understand Why Standard PC Images Fail on Firecracker
Firecracker strips the virtual PC down to APIC/IOAPIC, COM1 (`0x3f8`), and VirtIO-MMIO devices passed via `virtio_mmio.device=<size>@<base>:<irq>` on the kernel command line. It expects an ELF64 kernel with a `XEN_ELFNOTE_PHYS32_ENTRY` (type `18`) `PT_NOTE` segment.

## Step 2: Build the QNX Drivers & IFS
```bash
QNX_SDP=~/qnx800 bash scripts/build-qnx.sh
```
This compiles `hangar-blk`, `devs-vtnet_mmio.so` (against QNX SDP 8.0 `usr/include/devs/`), `hangar-agent`, and `hangar-ser` with `qcc -Vgcc_ntox86_64` and packs `build/hangar-microvm.ifs` via `mkifs`.

## Step 3: Link the PVH ELF64 Image
```bash
make -C bsp/pvh_shim qnx-pvh
```
`pvh_entry.S` enters in 32-bit flat protected mode, builds 4 GiB identity-mapped 4-level page tables, enables 64-bit long mode, parses `hvm_start_info` (`pvh_boot.c`), writes a Multiboot1 memory map + ACPI MADT, populates `/proc/boot/bootinfo.dat`, and jumps to `startup-apic` (`0x2BADB002`).

## Step 4: Boot & Verify on Firecracker & QEMU
```bash
bash tests/run_all_tests.sh
```
You will see:
- `hangar-blk: attached virtio-blk @ 0xc0001000 (32768 sectors, irq=5, irq_enabled=1)`
- `HANGAR_BLK_TEST PASS (/dev/vda 512B write+read verified)`
- `HANGAR_MOUNT_TEST PASS (/dev/lo0 -> /mnt qnx6fs verified)`
- `5 of 5 booted, 5 of 5 blk-ok, 5 of 5 mounted, 5 of 5 net-ok, 5 of 5 passed` (rootless QEMU `-M microvm --net` via `devs-vtnet_mmio.so`)
- `20 of 20` Firecracker fleet + `100 of 100` snapshot clone restore with live guest `ksh` verification.
