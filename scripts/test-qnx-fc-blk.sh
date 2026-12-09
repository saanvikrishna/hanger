#!/usr/bin/env python3
"""Strict Firecracker QNX 8.0 VirtIO-Blk + QNX6 Mount Integration Test (no || true)."""

import json
import subprocess
import sys
import time
from pathlib import Path

disk = Path("/tmp/fc-test-disk.img")
with open(disk, "wb") as f:
    f.truncate(16 * 1024 * 1024)

cfg = {
    "boot-source": {
        "kernel_image_path": str(Path("build/hangar-qnx-pvh.elf").resolve()),
        "boot_args": "console=ttyS0 hangar.id=fc-virtio-01 pci=off",
    },
    "machine-config": {"vcpu_count": 1, "mem_size_mib": 128},
    "drives": [
        {
            "drive_id": "vda",
            "path_on_host": str(disk.resolve()),
            "is_root_device": False,
            "is_read_only": False,
        }
    ],
}
cfg_path = Path("/tmp/fc-qnx-blk.json")
cfg_path.write_text(json.dumps(cfg, indent=2))
log_path = Path("/tmp/fc-qnx-blk.log")

fc = Path.home() / ".local" / "bin" / "firecracker"
with open(log_path, "w", buffering=1) as log_fh:
    proc = subprocess.Popen(
        [str(fc), "--no-api", "--config-file", str(cfg_path)],
        stdin=subprocess.DEVNULL,
        stdout=log_fh,
        stderr=subprocess.STDOUT,
    )

try:
    deadline = time.monotonic() + 15.0
    content = ""
    while time.monotonic() < deadline:
        content = log_path.read_text(errors="replace")
        if "HANGAR_READY" in content:
            break
        if proc.poll() is not None:
            break
        time.sleep(0.1)
finally:
    proc.terminate()
    try:
        proc.wait(timeout=2)
    except subprocess.TimeoutExpired:
        proc.kill()

content = log_path.read_text(errors="replace")
for line in content.splitlines():
    if any(k in line for k in ("HANGAR", "hangar-", "Process ", "ksh:")):
        print(line)

checks = {
    "virtio-blk IOAPIC IRQ enabled (irq_enabled=1)": "irq_enabled=1" in content,
    "HANGAR_BLK_TEST PASS": "HANGAR_BLK_TEST PASS" in content,
    "HANGAR_MOUNT_TEST PASS": "HANGAR_MOUNT_TEST PASS" in content,
    "HANGAR_READY id=fc-virtio-01": "HANGAR_READY id=fc-virtio-01" in content,
}
passed = sum(1 for v in checks.values() if v)
print(f"Firecracker QNX 8.0 Blk+Mount Checks: {passed} of {len(checks)} passed")
if passed != len(checks):
    for name, ok in checks.items():
        if not ok:
            print(f"FAILED: {name}", file=sys.stderr)
    sys.exit(1)
