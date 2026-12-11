# HANGAR 3-Minute Demo & Submission Guide

## Compliance Note (QNX License Section 4.6(i))
Report only functional counts of HANGAR software (e.g., `"20 of 20 microVMs passed"`, `"5 of 5 net-ok"`, `"100 of 100 clones restored"`). Do **not** publish QNX boot-time benchmarks or QNX-vs-Linux comparisons.

## Video Storyboard Commands
1. **0:00–0:20 (Hook)**: Virtual ECU fleet overview (`README.md` — QNX 8.0 on AWS Firecracker & QEMU `-M microvm`).
2. **0:20–0:50 (Firecracker & QEMU `-M microvm` QNX boot, no PCI, real IOAPIC IRQs)**:
   - Run `python3 scripts/test-qnx-fc-blk.sh` showing `irq=5, irq_enabled=1`, `HANGAR_BLK_TEST PASS`, `HANGAR_MOUNT_TEST PASS`.
3. **0:50–1:30 (Native `x86_64` `io-sock` `devs-vtnet_mmio.so` networking + M6 driver restartability)**:
   - Run `python3 fleet/hangar.py doctor && python3 fleet/hangar.py up 5 --backend qemu --mem 64 --disk-mb 16 --net && python3 fleet/hangar.py status && python3 fleet/hangar.py verify && python3 fleet/hangar.py down` (`5 of 5 net-ok`, zero `sudo`).
   - Run `python3 scripts/test-qnx-driver-restart.sh` (`3 of 3` checks passed: kill `hangar-blk` live, restart, resume `/dev/vda` I/O).
4. **1:30–2:20 (20-ECU Firecracker Fleet + JUnit XML)**:
   ```bash
   python3 fleet/hangar.py up 20 --backend firecracker --mem 64 --disk-mb 16
   python3 fleet/hangar.py verify --junit build/junit.xml
   python3 fleet/hangar.py down
   ```
5. **2:20–2:45 (100-Clone Firecracker Snapshot & Per-Disk Restore)**:
   ```bash
   python3 fleet/hangar.py snapshot --out /tmp/hangar-snap
   python3 fleet/hangar.py restore 100 --snap /tmp/hangar-snap
   python3 fleet/hangar.py down
   ```
