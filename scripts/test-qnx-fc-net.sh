#!/usr/bin/env python3
"""Strict Firecracker QNX 8.0 VirtIO-Net MMIO (devs-vtnet_mmio.so) Host<->Guest Ping Test."""

import json
import shutil
import subprocess
import sys
import time
from pathlib import Path

kernel = Path("/tmp/hangar-kernel-net.elf")
shutil.copy2("build/hangar-qnx-pvh.elf", kernel)

cfg = {
    "boot-source": {
        "kernel_image_path": str(kernel),
        "boot_args": "console=ttyS0 hangar.id=fc-net-01 pci=off",
    },
    "machine-config": {"vcpu_count": 1, "mem_size_mib": 128},
    "drives": [],
    "network-interfaces": [
        {
            "iface_id": "eth0",
            "guest_mac": "AA:FC:00:00:00:01",
            "host_dev_name": "hgrtap0",
        }
    ],
}

cfg_path = Path("/tmp/fc-qnx-net.json")
cfg_path.write_text(json.dumps(cfg, indent=2))
log_path = Path("/tmp/fc-qnx-net.log")

fc = Path.home() / ".local" / "bin" / "firecracker"
with open(log_path, "w", buffering=1) as log_fh:
    proc = subprocess.Popen(
        [str(fc), "--no-api", "--config-file", str(cfg_path)],
        stdin=subprocess.DEVNULL,
        stdout=log_fh,
        stderr=subprocess.STDOUT,
    )

host_ping_ok = False
try:
    deadline = time.monotonic() + 15.0
    content = ""
    while time.monotonic() < deadline:
        content = log_path.read_text(errors="replace")
        if "HANGAR_READY" in content:
            rc = subprocess.run(
                ["ping", "-c", "1", "-W", "2", "10.0.2.15"],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            ).returncode
            host_ping_ok = (rc == 0)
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
    if any(k in line for k in ("HANGAR", "devs-vtnet", "vtnet", "io-sock", "hangar-")):
        print(line)

checks = {
    "Guest->Host ping 10.0.2.2 (HANGAR_NET_TEST PASS)": "HANGAR_NET_TEST PASS" in content,
    "Host->Guest ping 10.0.2.15": host_ping_ok,
    "HANGAR_READY id=fc-net-01 net=1": "HANGAR_READY id=fc-net-01" in content and "net=1" in content,
}
passed = sum(1 for v in checks.values() if v)
print(f"Firecracker QNX 8.0 VirtIO-Net MMIO Checks: {passed} of {len(checks)} passed")
if passed != len(checks):
    for name, ok in checks.items():
        if not ok:
            print(f"FAILED: {name}", file=sys.stderr)
    sys.exit(1)
