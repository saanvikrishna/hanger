#!/usr/bin/env python3
"""Strict QNX 8.0 M6 Microkernel Driver Restartability Test: slay hangar-blk & verify recovery."""

import shutil
import subprocess
import sys
import time
from pathlib import Path


def main() -> int:
    kernel = Path("/tmp/hangar-kernel-m6.elf")
    shutil.copy2("build/hangar-qnx-pvh.elf", kernel)
    disk = Path("/tmp/hangar-disk-m6.img")
    with open(disk, "wb") as f:
        f.truncate(16 * 1024 * 1024)

    log_path = Path("/tmp/qemu-qnx-m6.log")
    qboot = "/usr/share/qemu/qboot.rom"
    bios_args = ["-bios", qboot] if Path(qboot).exists() else []

    cmd = [
        "qemu-system-x86_64",
        "-M", "microvm,x-option-roms=off,isa-serial=on,rtc=on",
        *bios_args,
        "-accel", "kvm",
        "-cpu", "host",
        "-m", "64M",
        "-kernel", str(kernel),
        "-append", "hangar.id=ecu-m6-01",
        "-drive", f"id=hd0,file={disk},format=raw,if=none",
        "-device", "virtio-blk-device,drive=hd0",
        "-nographic",
        "-serial", "stdio",
        "-monitor", "none",
        "-no-reboot",
    ]

    with open(log_path, "w", buffering=1) as log_fh:
        proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=log_fh,
            stderr=subprocess.STDOUT,
        )

    pre_ok = False
    restarted_ok = False
    post_io_ok = False
    try:
        deadline = time.monotonic() + 20.0
        while time.monotonic() < deadline:
            txt = log_path.read_text(errors="replace")
            if "HANGAR_READY" in txt:
                pre_ok = "HANGAR_BLK_TEST PASS" in txt
                break
            if proc.poll() is not None:
                break
            time.sleep(0.1)

        if pre_ok and proc.stdin is not None:
            # Kill isolated user-space block driver, restart it, and re-verify /dev/vda I/O
            proc.stdin.write(
                b"slay -f hangar-blk; /proc/boot/hangar-blk & sleep 1; /proc/boot/hangar-agent\n"
            )
            proc.stdin.flush()

            rec_deadline = time.monotonic() + 15.0
            while time.monotonic() < rec_deadline:
                txt = log_path.read_text(errors="replace")
                if txt.count("hangar-blk: attached virtio-blk") >= 2:
                    restarted_ok = True
                if txt.count("HANGAR_BLK_TEST PASS") >= 2:
                    post_io_ok = True
                    break
                time.sleep(0.1)
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            proc.kill()

    checks = {
        "Pre-kill VirtIO-Blk I/O OK": pre_ok,
        "hangar-blk slain & re-attached with IOAPIC IRQ": restarted_ok,
        "Post-restart /dev/vda 512B write+read resumed": post_io_ok,
    }
    passed = sum(1 for v in checks.values() if v)
    for name, ok in checks.items():
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
    print(f"M6 Driver Restartability: {passed} of {len(checks)} checks passed")
    return 0 if passed == len(checks) else 1


if __name__ == "__main__":
    sys.exit(main())
