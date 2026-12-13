#!/usr/bin/env bash
# HANGAR full verification suite: host unit tests + QNX 8.0 guest tests on
# QEMU -M microvm and Firecracker. Requires KVM and a built image
# (QNX_SDP=~/qnx800 bash scripts/build-qnx.sh && make -C bsp/pvh_shim qnx-pvh).
set -euo pipefail
cd "$(dirname "$0")/.."

echo "=== 1. Host: PVH shim build + virtio-MMIO unit tests ==="
make all

echo "=== 2. Firecracker: interrupt-driven virtio-blk + QNX6 mount ==="
python3 scripts/test-qnx-fc-blk.py

if ip link show hgrtap0 >/dev/null 2>&1; then
    echo "=== 2b. Firecracker: devs-vtnet_mmio.so over host TAP ==="
    python3 scripts/test-qnx-fc-net.py
fi

echo "=== 3. QEMU microvm: 5-ECU fleet with disk, QNX6 mount and virtio-net TCP ==="
python3 fleet/hangar.py doctor
python3 fleet/hangar.py up 5 --backend qemu --kernel build/hangar-qnx-pvh.elf --mem 64 --disk-mb 16 --net --timeout 40 --parallel 5
python3 fleet/hangar.py status
python3 fleet/hangar.py verify --junit build/junit-qemu.xml
python3 fleet/hangar.py down

echo "=== 4. Driver restartability: block storage stack ==="
python3 scripts/test-qnx-driver-restart.py

echo "=== 5. Driver restartability: network stack ==="
python3 scripts/test-qnx-net-restart.py

echo "=== 6. QNX security policy enforcement ==="
python3 scripts/test-qnx-secpol.py

echo "=== 7. Firecracker: 20-ECU fleet with disk + QNX6 mount ==="
python3 fleet/hangar.py up 20 --backend firecracker --kernel build/hangar-qnx-pvh.elf --mem 64 --disk-mb 16 --timeout 45 --parallel 8
python3 fleet/hangar.py verify --junit build/junit.xml
python3 fleet/hangar.py down

echo "=== 8. Firecracker: snapshot + 100 clones with per-clone identity and disk isolation ==="
python3 fleet/hangar.py snapshot --kernel build/hangar-qnx-pvh.elf --mem 64 --out /tmp/hangar-snap
python3 fleet/hangar.py restore 100 --snap /tmp/hangar-snap
python3 fleet/hangar.py down

echo "=== ALL HANGAR TESTS PASSED ==="
