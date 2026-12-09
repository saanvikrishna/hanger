#!/usr/bin/env bash
set -euo pipefail

echo "=== 1. Build PVH Shim & Run VirtIO-MMIO Unit Tests ==="
make all

echo "=== 2. Firecracker QNX 8.0 Blk + QNX6 Mount + io-sock Integration ==="
python3 scripts/test-qnx-fc-blk.sh

echo "=== 3. Firecracker QNX 8.0 20-ECU Fleet (Disk + Mount + Net + JUnit) ==="
python3 fleet/hangar.py up 20 --backend firecracker --kernel build/hangar-qnx-pvh.elf --mem 64 --disk-mb 16 --timeout 45 --parallel 8
python3 fleet/hangar.py verify --junit build/junit.xml
python3 fleet/hangar.py down

echo "=== 4. Firecracker QNX 8.0 Snapshot & 20-Clone Restore ==="
python3 fleet/hangar.py snapshot --kernel build/hangar-qnx-pvh.elf --mem 64 --out /tmp/hangar-snap
python3 fleet/hangar.py restore 20 --snap /tmp/hangar-snap
python3 fleet/hangar.py down

echo "=== ALL STRICT HANGAR TESTS PASSED ==="
