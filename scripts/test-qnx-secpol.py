#!/usr/bin/env python3
"""QNX 8.0 security policy enforcement (bsp/hangar.secpol).

Boots QNX on QEMU -M microvm with the policy pushed at boot and checks that:
  * every HANGAR service runs under its own security type;
  * the policy is enforced: a driver started under another driver's type is
    refused the path-space attachment it needs, and the operator console may
    only launch processes under the types the policy grants it.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qnx_guest import Checks, QemuGuest, report  # noqa: E402

ECU = "ecu-secpol"


def main() -> int:
    g = QemuGuest(ECU, disk_mb=16, net_port=18192)
    checks = Checks({
        "Boot with policy enforced: block, mount and network ready": False,
        "Services typed: hangar_ser_t, hangar_blk_t, io_sock_t, devb_t": False,
        "hangar-ser under hangar_blk_t: /dev/ser1 attach denied": False,
        "console may not launch processes as hangar_ser_t": False,
    })
    try:
        checks["Boot with policy enforced: block, mount and network ready"] = g.wait_line(
            rf"HANGAR_READY id={ECU} blk=1 lo=1 net=1", 40)

        g.send("pidin -f a_n")
        typed = all(
            g.wait_line(rf"\s*\d+ {t}\s+proc/boot/{n}\s*", 10)
            for t, n in [("hangar_ser_t", "hangar-ser"), ("hangar_blk_t", "hangar-blk"),
                         ("io_sock_t", "io-sock"), ("devb_t__run", "devb-loopback")])
        checks["Services typed: hangar_ser_t, hangar_blk_t, io_sock_t, devb_t"] = typed

        # The serial driver needs /dev/ser1, which only hangar_ser_t may attach.
        g.send('on -T hangar_blk_t -u 21:21 /proc/boot/hangar-ser; echo SECPOL_""NEG1_DONE')
        checks["hangar-ser under hangar_blk_t: /dev/ser1 attach denied"] = (
            g.wait_line(r"SECPOL_NEG1_DONE", 10)
            and g.wait_line(r"resmgr_attach /dev/ser1: Permission denied", 1, anchored=False))

        # console_t holds settypeid only for hangar_blk_t, devb_t and io_sock_t.
        g.send('on -T hangar_ser_t -u 20:20 /proc/boot/hangar-blk; echo SECPOL_""NEG2_DONE')
        checks["console may not launch processes as hangar_ser_t"] = (
            g.wait_line(r"SECPOL_NEG2_DONE", 10)
            and g.wait_line(r"on: Operation not permitted \(/proc/boot/hangar-blk\)", 1, anchored=False))
    finally:
        g.stop()
    return report("QNX security policy enforcement", checks)


if __name__ == "__main__":
    sys.exit(main())
