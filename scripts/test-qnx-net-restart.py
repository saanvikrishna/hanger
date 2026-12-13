#!/usr/bin/env python3
"""QNX 8.0 microkernel driver restartability: network stack.

Boots QNX on QEMU -M microvm with virtio-net (rootless user-mode networking,
host port forwarded to guest :8080). Confirms host -> guest TCP through the
devs-vtnet_mmio.so io-sock driver, kills io-sock (and the driver inside it),
and confirms hangar-net-supervisor restarts it and TCP traffic resumes, without
rebooting QNX.
"""

import os
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qnx_guest import Checks, QemuGuest, report  # noqa: E402

PORT = 18190
ECU = "ecu-net-restart"


def tcp_ok(timeout: float) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", PORT), timeout=2.0) as s:
                if s.recv(128).decode(errors="replace").strip() == f"HANGAR_TCP_OK id={ECU}":
                    return True
        except OSError:
            pass
        time.sleep(0.5)
    return False


def main() -> int:
    g = QemuGuest(ECU, net_port=PORT)
    checks = Checks({
        "Boot: vtnet0 up, guest -> host TCP verified": False,
        "Host -> guest TCP :8080 before fault": False,
        "io-sock killed, supervisor restarted vtnet0": False,
        "Host -> guest TCP :8080 resumed after restart": False,
    })
    try:
        checks["Boot: vtnet0 up, guest -> host TCP verified"] = (
            g.wait_line(rf"HANGAR_READY id={ECU} .* net=1", 25)
            and g.wait_line(r"HANGAR_NET_TEST PASS .*", 1))
        checks["Host -> guest TCP :8080 before fault"] = tcp_ok(10)

        g.send("slay -s KILL io-sock")
        checks["io-sock killed, supervisor restarted vtnet0"] = (
            g.wait_line(r"HANGAR_NET_SUPERVISOR: io-sock exited, restarting\.\.\.", 10, anchored=False)
            and g.wait_line(r"HANGAR_NET_SUPERVISOR: vtnet0 recovered", 15, anchored=False))
        checks["Host -> guest TCP :8080 resumed after restart"] = tcp_ok(20)
    finally:
        g.stop()
    return report("Network driver restart", checks)


if __name__ == "__main__":
    sys.exit(main())
