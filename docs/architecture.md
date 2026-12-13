# HANGAR architecture

HANGAR turns QNX 8.0 into a microVM guest. A microVM (Firecracker, QEMU `-M microvm`) is a virtual machine with the PC taken away: no PCI bus, no BIOS tables to enumerate devices, no VGA, no disk controller. What remains is a CPU, an IOAPIC, a 16550 UART and a handful of virtio-MMIO windows. HANGAR supplies everything QNX needs to boot and do useful work on that machine.

```mermaid
flowchart LR
    subgraph Host["Host: Linux / WSL2 with KVM"]
        CLI["fleet/hangar.py<br/>up · verify · snapshot · restore"]
        FC["Firecracker"]
        QM["QEMU -M microvm"]
        CLI --> FC
        CLI --> QM
    end
    subgraph Guest["QNX 8.0 guest (one per virtual ECU)"]
        PVH["PVH boot shim<br/>bsp/pvh_shim"]
        SU["startup-apic + procnto"]
        SER["hangar-ser<br/>/dev/ser1"]
        BLK["hangar-blk<br/>/dev/vda"]
        DEVB["devb-loopback<br/>io-blk + fs-qnx6 → /mnt"]
        NET["io-sock + devs-vtnet_mmio.so<br/>vtnet0"]
        SUP["hangar-net-supervisor"]
        AG["hangar-agent<br/>HANGAR_READY, TCP :8080"]
        PVH --> SU --> SER & BLK & NET
        BLK --> DEVB
        SUP -. restarts .-> NET
        AG --> DEVB & NET
    end
    FC & QM -- "PVH entry + virtio-MMIO" --> PVH
```

## 1. Boot path: PVH to QNX startup

Firecracker and QEMU's microvm load an ELF64 kernel and enter it through the Xen **PVH** protocol: 32-bit protected mode, paging off, `%ebx` pointing at `struct hvm_start_info`. QNX 8.0's x86_64 startup expects a Multiboot hand-off instead. The shim in `bsp/pvh_shim` bridges the two.

```mermaid
sequenceDiagram
    participant VMM as Firecracker / QEMU
    participant E as pvh_entry.S
    participant B as pvh_boot.c
    participant S as QNX startup-apic
    VMM->>E: _pvh_start (32-bit, %ebx = hvm_start_info)
    E->>E: identity-map 4 GiB, enable long mode
    E->>B: pvh_main(start_info)
    B->>B: patch bootinfo.dat in the IFS (hangar.id, virtio_mmio.device=…)
    B->>B: build Multiboot info + memory map (shim pages reserved)
    B->>B: install ACPI RSDP/RSDT/MADT when the VMM provides none
    B->>S: pvh_handoff_mb1: EAX=0x2BADB002, EBX=&mbi, jump to IFS entry
```

| Step | Where | What it does |
|---|---|---|
| PVH ELF note | `pvh_entry.S` (`.note.Xen`, `XEN_ELFNOTE_PHYS32_ENTRY`) | Tells the VMM to enter at `_pvh_start` in 32-bit mode. |
| Long mode | `pvh_entry.S` (`_pvh_start`) | Builds identity-mapped page tables for the first 4 GiB and switches to 64-bit mode. |
| Per-instance identity | `pvh_boot.c` (`pvh_main`) | Finds the `bootinfo.dat` template inside the embedded IFS (signature + `HBI1` version word, bounded by `_qnx_ifs_start/_qnx_ifs_end`) and writes the ECU id and the VMM's `virtio_mmio.device=` list into it. The same image boots as any number of distinct ECUs. |
| Memory map | `pvh_boot.c` (`build_multiboot_info`) | Converts the PVH memory map to a Multiboot map, reserving the shim's own page tables and stack so startup never reuses live memory. |
| Interrupt routing | `pvh_boot.c` (`ensure_acpi_madt`) | When the VMM passes no ACPI tables, the shim builds a minimal RSDP/RSDT/MADT describing the LAPIC and IOAPIC (GSI 0–23). Either way, `startup-apic` programs the IOAPIC and the drivers get real interrupts. |
| Hand-off | `pvh_entry.S` (`pvh_handoff_mb1`) | Enters the IFS entry point (64-bit code in QNX 8.0 x86_64 startup) with the Multiboot magic and info pointer. |

The boot script (`bsp/microvm.build`) then pushes the security policy and starts every service under its own security type.

## 2. Device discovery

Drivers find devices without PCI. `hangar_discover_mmio_slots()` (`drivers/common/virtio_mmio.c`) reads `/proc/boot/bootinfo.dat` and parses `virtio_mmio.device=<size>@<base>:<irq>` entries (Firecracker). When none are present it walks QEMU microvm's fixed MMIO window (24 slots at `0xfeb00000`, GSI 16+n). Each slot is mapped with `mmap_device_memory()` and identified by its magic, version and device ID. Probing never changes the state of a device another driver owns.

## 3. Drivers

### Shared virtio-MMIO core: `drivers/common/virtio_mmio.c`
- Supports both legacy (v1) and modern (v2) MMIO transports; v2 devices must offer `VIRTIO_F_VERSION_1`.
- Feature negotiation stores the agreed feature set on the device (`dev->features`) for drivers to act on.
- Device reset waits for `STATUS` to read back 0 before any memory is reused (VirtIO 1.2 §4.2.3.1).
- Split virtqueues use physically contiguous DMA memory, verified via `mem_offset64()`.
- Interrupts use `InterruptAttachEvent()` with a pulse, `MsgReceivePulse()` with `TimerTimeout()`, `INTERRUPT_ACK`, then `InterruptUnmask()`.

### Block: `hangar-blk` → `/dev/vda` (`drivers/virtio-blk/virtio_blk.c`)
A user-space resource manager. It bounds-checks every request against the device capacity and has QNX's `io-blk` stack mount it as QNX6 through `devb-loopback`.
- **Durable sync:** negotiates `VIRTIO_BLK_F_FLUSH`; `fsync()` and `O_SYNC`/`O_DSYNC` writes issue a flush request.
- **Self-healing:** if a request does not complete, the driver resets the device, rebuilds the virtqueue and stays in service (`blk_recover()`).
- **Least privilege:** runs as uid 21 under `hangar_blk_t`; the raw disk is mode `0600`.

### Network: `devs-vtnet_mmio.so` inside io-sock (`drivers/devs-vtnet_mmio/`)
A native x86_64 io-sock driver. SDP 8.0 ships `devs-vtnet_mmio.so` only for aarch64.
- `vtnet_iosock.c` is the FreeBSD `ifnet`/`mbuf` side: `vtnet_mmio_sysinit()`, `vtnet_if_transmit()`, and the `vtnet_rx_kthread()` receive thread.
- `vtnet_mmio_hw.c` is the hardware side: RX and TX virtqueues, with one DMA buffer per descriptor in each direction.
- Transmit copies each frame straight into its descriptor's buffer under the TX lock and reclaims completed descriptors on the next send. It never busy-waits.
- Receive validates every device-reported length and buffer address before copying.
- Interface counters (`OPACKETS`, `IPACKETS`, `OERRORS`, `IQDROPS`) are maintained.
- Unload stops and wakes the RX thread before any MMIO or DMA memory is released.
- `hangar-net-supervisor` watches io-sock and `vtnet0` and restarts the network stack with back-off.

### Console: `hangar-ser` → `/dev/ser1` (`drivers/serial/hangar_ser.c`)
A 16550 resource manager for VMs without hwinfo.
- An RX thread waits on the UART interrupt (IRQ 4) and fills a ring buffer.
- Reads never block the resource manager: waiting readers are queued and answered from a pulse, so console output is never delayed by a reader.
- Implements `ICANON`, `ECHO`, `ICRNL`, `O_NONBLOCK` and `io_unblock` (signals interrupt a blocked read).
- Supports terminal sessions: it can be a controlling terminal (`tcsetsid()`, `tcsetpgrp()` through `procmgr_session()`), and Ctrl-C/Ctrl-\\ signal the foreground process group, so the shell has full job control.

### Fleet agent: `hangar-agent` (`drivers/agent/hangar_agent.c`)
- Verifies block I/O with a save/write/verify/restore cycle on the last sector.
- Mounts the per-ECU QNX6 filesystem, formatting only a blank disk so state persists across reboots.
- Verifies networking and serves `HANGAR_TCP_OK id=<ecu>` on TCP :8080.
- Prints `HANGAR_READY id=<ecu> blk=<ok> lo=<ok> net=<ok>`, where each field is a test result, not device presence.

## 4. Microkernel fault isolation

Every driver is an ordinary QNX process. Killing one affects only its own clients, and restarting it restores service without a reboot:

| Fault | Recovery | Verified by |
|---|---|---|
| `slay -s KILL hangar-blk` while QNX6 is mounted | Driver relaunched, IRQ re-attached, `devb-loopback` restarted, filesystem remounted, file written before the fault read back intact | `scripts/test-qnx-driver-restart.py` |
| `slay -s KILL io-sock` | `hangar-net-supervisor` restarts io-sock + `devs-vtnet_mmio.so`, `vtnet0` reconfigured, host→guest TCP resumes | `scripts/test-qnx-net-restart.py` |

## 5. Security policy

`bsp/hangar.secpol` is compiled with `secpolcompile`, pushed by `secpolpush` at the start of the boot script, and enforced for every long-running service started with `on -T`:

| Type | Process | Highlights |
|---|---|---|
| `hangar_ser_t` | `hangar-ser` (uid 20) | `io`, `interrupt`, may attach only `/dev/ser1` |
| `hangar_blk_t` | `hangar-blk` (uid 21) | `io`, `interrupt`, `mem_phys`, may attach only `/dev/vda` |
| `io_sock_t` | io-sock + `devs-vtnet_mmio.so` | network stack paths only |
| `netsup_t` | `hangar-net-supervisor` | may start processes only as `io_sock_t` |
| `devb_t` | `devb-loopback` | `/dev/lo0`, `/mnt` |
| `hangar_agent_t`, `console_t`, `slogger2_t`, `pipe_t`, `random_t` | agent, operator shell, system services | as recorded |

The service rules were recorded with `secpolgenerate` while the full workload ran (boot, block I/O, QNX6 mount, networking, driver kill/restart, clone identity writes). Address and IRQ ranges were then generalised so one policy serves both QEMU and Firecracker. `scripts/test-qnx-secpol.py` checks two things: every service runs under its type, and the policy is enforced. A driver launched under another driver's type is refused that driver's device path, and the console cannot launch processes under types it was not granted.

## 6. Fleet orchestration: `fleet/hangar.py`

| Command | What it does |
|---|---|
| `doctor` | Checks KVM access, Firecracker, QEMU and the built images. |
| `up N --backend {firecracker,qemu} [--disk-mb M] [--net]` | Launches N ECUs from one image, each with its own identity, sparse disk and (QEMU) a forwarded TCP port. |
| `verify [--junit FILE]` | Matches exact guest output lines per ECU and probes each ECU over TCP. Features not attached are reported as not applicable. JUnit test cases carry `boot`/`blk`/`mount`/`net` properties for CI. |
| `snapshot` / `restore N` | Boots a template ECU, snapshots it with Firecracker, and restores N clones, each with its own disk copy. Every clone writes a unique token to its own QNX6 filesystem, reads it back and unmounts. The host then confirms each disk image holds that clone's token and no other's. |
| `shell` | Boots one ECU with its QNX console on your terminal: type QNX commands at the `ksh` prompt, Ctrl-A then X powers it off. |
| `status` / `down` | Lists and stops the fleet. |
