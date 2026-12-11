#!/usr/bin/env bash
set -euo pipefail

echo "=== 1. Build PVH Shim & Run VirtIO-MMIO Unit Tests ==="
make all

echo "=== 2. Firecracker QNX 8.0 Interrupt-Driven VirtIO-Blk + QNX6 Mount ==="
python3 scripts/test-qnx-fc-blk.sh

if ip link show hgrtap0 >/dev/null 2>&1; then
    echo "=== 3. Firecracker QNX 8.0 io-sock devs-vtnet_mmio.so Bidirectional Ping ==="
    python3 scripts/test-qnx-fc-net.sh
fi

echo "=== 4. QEMU -M microvm QNX 8.0 5-ECU Fleet (Disk + Mount + Rootless VirtIO-Net TCP) ==="
python3 fleet/hangar.py doctor
python3 fleet/hangar.py up 5 --backend qemu --kernel build/hangar-qnx-pvh.elf --mem 64 --disk-mb 16 --net --timeout 30 --parallel 5
python3 fleet/hangar.py status
python3 fleet/hangar.py verify
python3 fleet/hangar.py down

echo "=== 4b. M6 Microkernel Driver Restartability (slay hangar-blk -> re-attach & I/O resume) ==="
python3 scripts/test-qnx-driver-restart.sh

echo "=== 5. Firecracker QNX 8.0 20-ECU Fleet (Disk + Mount + JUnit) ==="
python3 fleet/hangar.py up 20 --backend firecracker --kernel build/hangar-qnx-pvh.elf --mem 64 --disk-mb 16 --timeout 45 --parallel 8
python3 fleet/hangar.py verify --junit build/junit.xml
python3 fleet/hangar.py down

echo "=== 6. Firecracker QNX 8.0 Snapshot & 100-Clone Per-Disk Restore ==="
python3 fleet/hangar.py snapshot --kernel build/hangar-qnx-pvh.elf --mem 64 --out /tmp/hangar-snap
python3 fleet/hangar.py restore 100 --snap /tmp/hangar-snap
python3 fleet/hangar.py down

echo "=== ALL STRICT HANGAR TESTS PASSED ==="
