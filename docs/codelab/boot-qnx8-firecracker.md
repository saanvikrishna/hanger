# Codelab: Boot QNX 8.0 on AWS Firecracker

**Target:** `x86_64` | **QNX Version:** QNX SDP 8.0 | **Hypervisors:** Firecracker v1.18.0 & QEMU `-M microvm`

## What You Will Build
A minimal QNX 8.0 Board Support Package (BSP) that boots on **AWS Firecracker** (no PCI bus, no ACPI, no BIOS) using a Xen PVH ELF64 trampoline, `startup-apic`, interrupt-driven VirtIO-MMIO block storage mounted with `fs-qnx6.so`, and `io-sock` networking.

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
This compiles `hangar-blk`, `hangar-net`, `hangar-agent`, and `hangar-ser` with `qcc -Vgcc_ntox86_64` (linked against QNX DDK `-ldrvr`) and packs `build/hangar-microvm.ifs` via `mkifs`.

## Step 3: Link the PVH ELF64 Image
```bash
make -C bsp/pvh_shim qnx-pvh
```
`pvh_entry.S` enters in 32-bit flat protected mode, builds 4 GiB identity-mapped 4-level page tables, enables 64-bit long mode, parses `hvm_start_info` (`pvh_boot.c`), populates `/proc/boot/bootinfo.dat`, and jumps to `startup-apic`.

## Step 4: Boot & Verify on Firecracker
```bash
python3 scripts/test-qnx-fc-blk.sh
```
You will see:
- `hangar-blk: attached virtio-blk @ 0xc0001000`
- `HANGAR_BLK_TEST PASS (/dev/vda 512B write+read verified)`
- `HANGAR_MOUNT_TEST PASS (/dev/lo0 -> /mnt qnx6fs verified)`
- `HANGAR_NET_TEST PASS (io-sock tap0 10.0.2.15 ping verified)`
- `HANGAR_READY id=fc-virtio-01 blk=1 lo=1 net=0`

## Step 5: Fan Out a Virtual ECU Fleet
```bash
python3 fleet/hangar.py up 20 --backend firecracker --mem 64 --disk-mb 16
python3 fleet/hangar.py verify --junit build/junit.xml
python3 fleet/hangar.py down
```
