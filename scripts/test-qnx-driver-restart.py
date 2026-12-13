#!/usr/bin/env python3
"""QNX 8.0 microkernel driver restartability: block storage stack.

Boots QNX on QEMU -M microvm with a virtio-blk disk, writes a file to the
mounted QNX6 filesystem, then kills the user-space hangar-blk driver while the
filesystem is mounted. The driver, devb-loopback and the QNX6 mount are brought
back without rebooting QNX, and the file written before the fault is read back.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qnx_guest import Checks, QemuGuest, report  # noqa: E402

LOOPBACK = ("on -T devb_t /proc/boot/devb-loopback loopback "
            "denyno,rw,heads=64,tracks=32,fd=/dev/vda,blksz=512 blk cache=512k &")


def main() -> int:
    g = QemuGuest("ecu-blk-restart", disk_mb=16)
    checks = Checks({
        "Boot: hangar-blk attached, QNX6 mounted": False,
        "Pre-fault: file written and flushed to /dev/vda": False,
        "hangar-blk killed while /mnt mounted, re-attached with IRQ": False,
        "Storage stack restarted, file read back intact": False,
    })
    try:
        checks["Boot: hangar-blk attached, QNX6 mounted"] = (
            g.wait_line(r"HANGAR_READY id=ecu-blk-restart blk=1 .*", 25)
            and g.wait_line(r"HANGAR_MOUNT_TEST PASS .*", 1))
        if not checks["Boot: hangar-blk attached, QNX6 mounted"]:
            return report("Block driver restart", checks)

        # Write a sentinel, flush it to disk with a clean unmount, remount.
        g.send('echo HANGAR_PERSIST_""DATA=blk-$$ > /mnt/persist.txt')
        g.send("umount /mnt && mount -t qnx6 -o sync=optional /dev/lo0 /mnt && cat /mnt/persist.txt")
        checks["Pre-fault: file written and flushed to /dev/vda"] = g.wait_line(
            r"HANGAR_PERSIST_DATA=blk-\d+", 10)

        # Fault: kill the block driver underneath the mounted filesystem.
        g.send("slay -s KILL hangar-blk; sleep 1; umount -f /mnt; slay -f devb-loopback; sleep 1")
        g.send("on -T hangar_blk_t -u 21:21 /proc/boot/hangar-blk &")
        checks["hangar-blk killed while /mnt mounted, re-attached with IRQ"] = g.wait_line(
            r"hangar-blk: attached virtio-blk .*irq_enabled=1[,)]", 40, count=2, anchored=False)

        # Recover: restart io-blk via devb-loopback, remount, read the sentinel.
        g.send("sleep 1; " + LOOPBACK)
        g.send('sleep 2; mount -t qnx6 -o sync=optional /dev/lo0 /mnt && cat /mnt/persist.txt && echo HANGAR_BLK_""RECOVERED')
        checks["Storage stack restarted, file read back intact"] = (
            g.wait_line(r"HANGAR_BLK_RECOVERED", 15)
            and g.wait_line(r"HANGAR_PERSIST_DATA=blk-\d+", 1, count=2))
    finally:
        g.stop()
    return report("Block driver restart", checks)


if __name__ == "__main__":
    sys.exit(main())
