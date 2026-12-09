#!/usr/bin/env bash
set -euo pipefail

cat > /tmp/fc-qnx.json << 'EOF'
{
  "boot-source": {
    "kernel_image_path": "build/hangar-qnx-pvh.elf",
    "boot_args": "console=ttyS0 hangar.id=fc-000 pci=off"
  },
  "machine-config": {
    "vcpu_count": 1,
    "mem_size_mib": 128
  },
  "drives": []
}
EOF

echo "=== Booting QNX 8.0 (hangar-qnx-pvh.elf) on Firecracker v1.18.0 ==="
timeout 3 "$HOME/.local/bin/firecracker" --no-api --config-file /tmp/fc-qnx.json 2>&1 || true
