"""Shared helpers for HANGAR QNX 8.0 guest integration tests (QEMU -M microvm)."""

import re
import shutil
import subprocess
import time
from pathlib import Path


def guest_line(txt: str, pattern: str) -> bool:
    """True if `pattern` matches a whole console line of real guest output.

    The serial console echoes typed input; markers in typed commands are split
    with empty quotes (HANGAR_""X) so the echo can never satisfy a match.
    """
    return re.search(rf"^{pattern}\r?$", txt, re.MULTILINE) is not None


class QemuGuest:
    def __init__(self, name: str, disk_mb: int = 0, net_port: int = 0, mem_mb: int = 64):
        self.name = name
        self.kernel = Path(f"/tmp/hangar-kernel-{name}.elf")
        shutil.copy2("build/hangar-qnx-pvh.elf", self.kernel)
        self.log_path = Path(f"/tmp/qemu-qnx-{name}.log")
        qboot = "/usr/share/qemu/qboot.rom"
        args = [
            "qemu-system-x86_64",
            "-M", "microvm,x-option-roms=off,isa-serial=on,rtc=on",
            *(["-bios", qboot] if Path(qboot).exists() else []),
            "-accel", "kvm", "-cpu", "host", "-m", f"{mem_mb}M",
            "-kernel", str(self.kernel),
            "-append", f"hangar.id={name}",
        ]
        if disk_mb:
            disk = Path(f"/tmp/hangar-disk-{name}.img")
            with open(disk, "wb") as f:
                f.truncate(disk_mb * 1024 * 1024)
            args += ["-drive", f"id=hd0,file={disk},format=raw,if=none",
                     "-device", "virtio-blk-device,drive=hd0"]
        if net_port:
            args += ["-netdev", f"user,id=net0,hostfwd=tcp:127.0.0.1:{net_port}-:8080",
                     "-device", "virtio-net-device,netdev=net0"]
        args += ["-nographic", "-serial", "stdio", "-monitor", "none", "-no-reboot"]
        with open(self.log_path, "w", buffering=1) as log_fh:
            self.proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=log_fh,
                                         stderr=subprocess.STDOUT)

    def text(self) -> str:
        return self.log_path.read_text(errors="replace")

    def wait_line(self, pattern: str, timeout: float, count: int = 1, anchored: bool = True) -> bool:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            txt = self.text()
            rx = rf"^{pattern}\r?$" if anchored else pattern
            if len(re.findall(rx, txt, re.MULTILINE)) >= count:
                return True
            if self.proc.poll() is not None:
                return False
            time.sleep(0.1)
        return False

    def send(self, line: str) -> None:
        assert self.proc.stdin is not None
        self.proc.stdin.write((line + "\n").encode())
        self.proc.stdin.flush()

    def stop(self) -> None:
        self.proc.terminate()
        try:
            self.proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            self.proc.kill()


class Checks(dict):
    """Named pass/fail checks that are printed the moment each one is decided."""

    def __init__(self, names):
        super().__init__(names)
        self.shown = set()

    def __setitem__(self, name, ok):
        super().__setitem__(name, bool(ok))
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}", flush=True)
        self.shown.add(name)


def report(title: str, checks: dict) -> int:
    passed = sum(1 for v in checks.values() if v)
    for name, ok in checks.items():
        if name not in getattr(checks, "shown", ()):
            print(f"  [{'PASS' if ok else 'FAIL'}] {name}")
    print(f"{title}: {passed} of {len(checks)} checks passed", flush=True)
    return 0 if passed == len(checks) else 1
