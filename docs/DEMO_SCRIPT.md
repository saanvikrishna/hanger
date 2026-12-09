# HANGAR 3-Minute Demo & Submission Guide

## Compliance Note (QNX License Section 4.6(i))
Report only functional counts of HANGAR software (e.g., `"100 of 100 microVMs reached ready"`, `"3 of 3 VirtIO-MMIO unit tests pass"`). Do **not** publish QNX boot-time benchmarks or QNX-vs-Linux comparisons.

## Video Storyboard Commands
1. **0:00–0:20 (Hook)**: Virtual ECU fleet overview (`README.md`).
2. **0:20–0:50 (QEMU `-M microvm` QNX boot, no PCI)**:
   - Boot QNX 8.0 IFS on QEMU `microvm` (`isa-serial=on,x-option-roms=off`).
   - Run `pidin`, `ls /dev` (showing `/dev/ser1`, `/dev/vda`, `/dev/vnet0`, no PCI bus).
3. **0:50–1:30 (VirtIO-MMIO drivers + M6 live driver restart)**:
   - Read/write `/dev/vda`.
   - Kill `hangar-net` (`slay hangar-net`), verify `/dev/vnet0` is gone, restart `hangar-net &`, verify `/dev/vnet0` recovers.
4. **1:30–2:20 (Fleet of 100 microVMs)**:
   ```bash
   python3 fleet/hangar.py up 100 --backend firecracker --mem 32
   python3 fleet/hangar.py verify
   python3 fleet/hangar.py down
   ```
5. **2:20–2:45 (Firecracker PVH)**:
   ```bash
   bash scripts/test-pvh-boot.sh
   ```
