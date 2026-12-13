# Codelab: Boot QNX 8.0 on Firecracker and QEMU microvm

| | |
|---|---|
| **You will build** | A QNX 8.0 image that boots as a microVM, mounts a virtio disk, brings up virtio networking and runs as a fleet of isolated virtual ECUs |
| **QNX version** | QNX SDP 8.0 |
| **Target** | x86_64 guest on Firecracker v1.18 and QEMU 8.2 `-M microvm` |
| **Host** | Linux or WSL2 with read/write `/dev/kvm` |
| **Time** | About 45 minutes |

## What you will learn

- Why a stock x86 QNX image cannot boot on a microVM, and what a microVM provides instead.
- How to enter QNX startup from the Xen PVH boot protocol that Firecracker and QEMU microvm use.
- How to give the IOAPIC to `startup-apic` when the hypervisor provides no ACPI tables.
- How QNX drivers find virtio-MMIO devices without PCI, and how interrupts reach a resource manager.
- How to boot one image as many ECUs, and verify every one of them from CI.

## Prerequisites

- QNX SDP 8.0 installed (this codelab assumes `~/qnx800`) and a QNX license.
- A clone of the HANGAR repository.
- `gcc`, `binutils`, `make`, `python3`, `curl`.
- KVM access. Check it with `ls -l /dev/kvm`; your user must be able to read and write it.

Install Firecracker and check QEMU and KVM:

```bash
bash scripts/setup-host.sh
```

## Step 1: Understand the target machine

A microVM keeps only what a cloud guest needs:

| A PC has | A microVM has |
|---|---|
| BIOS/UEFI, ACPI tables describing devices | A PVH entry point; at most a minimal MADT, and on some VMM versions and configurations no ACPI at all |
| PCI bus, enumerated devices | virtio-MMIO windows at fixed addresses |
| IDE/AHCI/NVMe disk controllers | virtio-blk on MMIO |
| e1000, virtio-net on PCI | virtio-net on MMIO |
| 8259 PIC + IOAPIC | LAPIC + IOAPIC; legacy UART on COM1 (`0x3f8`) |

Firecracker tells the guest where the devices are on the kernel command line, for example `virtio_mmio.device=4K@0xc0001000:5`: a 4 KiB register window at `0xc0001000` on GSI 5. QEMU microvm places up to 24 windows at `0xfeb00000` + 512 bytes × n, on GSI 16 + n.

QNX therefore needs four things from a BSP:

1. a way to be entered;
2. a description of the interrupt controller;
3. drivers that talk virtio over MMIO;
4. a way for each instance to learn its own identity.

## Step 2: Enter QNX through PVH

Firecracker loads an ELF64 file and looks for a Xen ELF note that names a 32-bit physical entry point. `bsp/pvh_shim/pvh_entry.S` declares it:

```asm
.section .note.Xen, "a", @note
    .long 4                     /* namesz: "Xen\0" */
    .long 4                     /* descsz */
    .long 18                    /* XEN_ELFNOTE_PHYS32_ENTRY */
    .asciz "Xen"
    .long _pvh_start
```

The VMM enters `_pvh_start` in 32-bit protected mode with paging off and `%ebx` pointing at `struct hvm_start_info`. The entry code clears `.bss`, builds identity-mapped page tables for the first 4 GiB (2 MiB pages), enables PAE and `EFER.LME`, turns on paging and far-jumps to 64-bit code. Then it calls `pvh_main()` in `pvh_boot.c`.

The QNX IFS is linked into the same ELF at `0x400200` (`linker_qnx.ld`). QNX 8.0's x86_64 startup entry is 64-bit code that expects the Multiboot magic in `EAX` and the Multiboot info pointer in `EBX`. `pvh_handoff_mb1` does exactly that:

```asm
pvh_handoff_mb1:
    cli
    movq %rdi, %rcx          /* IFS entry point */
    movl %esi, %ebx          /* &multiboot_info */
    movl $0x2BADB002, %eax
    jmp *%rcx
```

`build_multiboot_info()` converts the PVH memory map (`hvm_memmap_table_entry`) into a Multiboot memory map. It marks the shim's own pages as reserved, because they are still in use when startup begins.

## Step 3: Describe the IOAPIC when there is no ACPI

`startup-apic` reads the MADT to find the LAPIC and IOAPIC. When the VMM passes no RSDP in `hvm_start_info`, `ensure_acpi_madt()` builds the minimum at `0xd0000` and points the BIOS data area's EBDA segment at it:

- an RSDP (`"RSD PTR "`, revision 0);
- an RSDT with one entry;
- a MADT with one LAPIC and one IOAPIC at `0xfec00000`, GSI base 0.

When the VMM does provide ACPI (Firecracker v1.18 does), the shim leaves its tables untouched. Either way, startup programs the IOAPIC, and a driver that calls `InterruptAttachEvent()` on GSI 5 receives real interrupts.

## Step 4: Give every instance its own identity

One image should boot as `ecu-000`, `ecu-001` and so on, without rebuilding. The IFS contains a 1 KiB file, `/proc/boot/bootinfo.dat`, created by `scripts/build-qnx.sh` as a template: the signature `HANGBOOT` followed by the version word `HBI1`. At boot, `pvh_main()` scans the embedded IFS (between the linker symbols `_qnx_ifs_start` and `_qnx_ifs_end`) for that pair. It then copies in the VMM command line and the `hangar.id=` value.

Drivers read it back with ordinary file I/O, in `hangar_discover_mmio_slots()`:

```c
FILE *fp = fopen("/proc/boot/bootinfo.dat", "rb");
/* signature + version == patched → parse virtio_mmio.device= entries */
nslots = hangar_parse_mmio_cmdline(bi.cmdline, slots, max_slots);
```

When the command line carries no device list (QEMU microvm), the function falls back to QEMU's fixed slot layout.

## Step 5: Drive virtio-MMIO from a resource manager

`drivers/common/virtio_mmio.c` implements the transport:

1. `hangar_mmio_open()`: `mmap_device_memory()` the window and check the magic value, version (1 = legacy, 2 = modern) and device ID.
2. `hangar_mmio_reset_and_init()`: reset, then set `ACKNOWLEDGE` and `DRIVER`, and negotiate features (`VIRTIO_F_VERSION_1` is required on v2). Set `FEATURES_OK` and confirm it was accepted.
3. `hangar_vring_init()`: allocate physically contiguous ring memory with `mmap(MAP_PHYS | MAP_ANON)`, look it up with `mem_offset64()`, and program the queue. Modern devices use `QUEUE_DESC/AVAIL/USED`; legacy devices use `QUEUE_PFN`.
4. `hangar_mmio_attach_irq()`: `InterruptAttachEvent()` with a pulse. Completion waits use `TimerTimeout()` + `MsgReceivePulse()`, acknowledge `INTERRUPT_STATUS` and call `InterruptUnmask()`.

`hangar-blk` (`drivers/virtio-blk/virtio_blk.c`) builds a resource manager on top of this transport. Each read or write becomes a chain of descriptors: request header, data and status byte. Requests are bounds-checked against the disk capacity. `io_sync()` issues `VIRTIO_BLK_T_FLUSH` when the device has a write cache. If a request never completes, the driver resets the device, rebuilds the queue and keeps serving.

The boot script hands `/dev/vda` to QNX's block stack:

```text
on -T hangar_blk_t -u 21:21 /proc/boot/hangar-blk &
waitfor /dev/vda 1
on -T devb_t /proc/boot/devb-loopback loopback denyno,rw,heads=64,tracks=32,fd=/dev/vda,blksz=512 blk cache=512k &
```

The agent then mounts `/dev/lo0` as QNX6.

Networking follows the same pattern inside io-sock. `devs-vtnet_mmio.so` registers with `SYSINIT` and allocates an `ifnet` with `ether_ifattach()`. It transmits from per-descriptor DMA buffers and delivers received frames with `if_input()` from a `kthread_add()` receive thread.

## Step 6: Build

```bash
QNX_SDP=~/qnx800 bash scripts/build-qnx.sh   # drivers, policy, IFS
make -C bsp/pvh_shim qnx-pvh                  # PVH ELF with the IFS inside
```

The first command compiles `hangar-blk`, `hangar-ser`, `hangar-agent` and `devs-vtnet_mmio.so` with `qcc -Vgcc_ntox86_64`. It then compiles `bsp/hangar.secpol` with `secpolcompile` and packs `build/hangar-microvm.ifs` with `mkifs`. The second command reads the IFS entry point with `readelf`, embeds the IFS and links `build/hangar-qnx-pvh.elf`.

## Step 7: Boot on Firecracker

```bash
python3 scripts/test-qnx-fc-blk.py
```

The script writes a Firecracker config with one virtio-blk drive and boots the image. Expected output:

```text
[HANGAR-PVH] QNX 8.0 microVM PVH boot shim active
[HANGAR-PVH] discovered virtio_mmio.device=4K@0xc0001000:5
[HANGAR-PVH] Handing off to QNX 8.0 startup (MB1) @ 0x0000000000402008...
HANGAR: QNX 8.0 microVM BSP booting...
hangar-blk: attached virtio-blk @ 0xc0001000 (32768 sectors, irq=5, irq_enabled=1, flush=0)
HANGAR_BLK_TEST PASS (/dev/vda 512B write+read verified)
HANGAR_MOUNT_TEST PASS (/dev/lo0 -> /mnt qnx6fs verified)
HANGAR_READY id=fc-virtio-01 blk=1 lo=1 net=0
Firecracker QNX 8.0 Blk+Mount Checks: 4 of 4 passed
```

`irq_enabled=1` confirms the IOAPIC route from Step 3. `id=fc-virtio-01` confirms the identity patch from Step 4.

## Step 8: Boot a fleet and verify it from CI

```bash
python3 fleet/hangar.py up 5 --backend qemu --disk-mb 16 --net
python3 fleet/hangar.py verify --junit build/junit.xml
python3 fleet/hangar.py down
```

```text
5 of 5 microVMs reached ready (5 of 5 running)
5 of 5 booted, 5 of 5 blk-ok, 5 of 5 mounted, 5 of 5 net-ok, 5 of 5 passed
JUnit XML written to build/junit.xml
```

Each ECU gets its own sparse disk and a forwarded TCP port. `verify` connects to every ECU and expects `HANGAR_TCP_OK id=<that ecu>`, served through `devs-vtnet_mmio.so`. It writes one JUnit test case per ECU, with `boot`/`blk`/`mount`/`net` properties.

Clone a running ECU a hundred times:

```bash
python3 fleet/hangar.py snapshot --out /tmp/hangar-snap
python3 fleet/hangar.py restore 100 --snap /tmp/hangar-snap
python3 fleet/hangar.py down
```

```text
100 of 100 QNX microVM clones restored and wrote+read back a unique token; 100 of 100 disk images isolated (own token only); 100 of 100 passed
```

## Step 9: See the microkernel at work

```bash
python3 scripts/test-qnx-driver-restart.py
python3 scripts/test-qnx-net-restart.py
python3 scripts/test-qnx-secpol.py
```

- **Block driver restart.** The test kills `hangar-blk` while QNX6 is mounted. It then relaunches the driver, restarts `devb-loopback`, remounts and reads back a file written before the fault, with no reboot.
- **Network driver restart.** The test kills io-sock. `hangar-net-supervisor` restarts it with `devs-vtnet_mmio.so`, and host→guest TCP resumes.
- **Security policy.** Every service runs under its own type, and a driver started under another driver's type is refused that driver's device path.

## Troubleshooting

| Symptom | Fix |
|---|---|
| `/dev/kvm is not read/write accessible` | `sudo usermod -aG kvm $USER`, then sign in again (on WSL2: `wsl --shutdown`). |
| `Unable to start "ksh" (12)` | Give the guest at least 48 MiB (`--mem 64` is the default). |
| No `HANGAR_READY` on Firecracker | Check that the image was rebuilt with `make -C bsp/pvh_shim qnx-pvh` after the IFS changed. The shim embeds the IFS at link time. |
| `irq_enabled=0` | Startup did not configure the IOAPIC. Look for the `[HANGAR-PVH] installed ACPI MADT` line, or for the VMM's own MADT in the startup output. |

## Next steps

- Read [docs/architecture.md](../architecture.md) for the driver internals and the security policy.
- Add your own service to `bsp/microvm.build`, give it a type in `bsp/hangar.secpol`, and run your test across the fleet with `hangar verify --junit`.
