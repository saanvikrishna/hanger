#!/usr/bin/env bash
set -euo pipefail

cat > /tmp/fc-test.json << 'EOF'
{
  "boot-source": {
    "kernel_image_path": "build/hangar-pvh-shim.elf",
    "boot_args": "console=ttyS0 hangar.id=fc-000"
  },
  "machine-config": {
    "vcpu_count": 1,
    "mem_size_mib": 64
  },
  "drives": []
}
EOF

echo "=== Booting HANGAR PVH shim on Firecracker v1.18.0 ==="
timeout 2 "$HOME/.local/bin/firecracker" --no-api --config-file /tmp/fc-test.json 2>&1 || true
