/*
 * HANGAR Guest Readiness & Fleet Agent
 *
 * Reads the per-instance ECU identity from HANGAR_BOOT_INFO (0x9f000),
 * verifies /dev/vda block I/O if attached, and emits HANGAR_READY.
 */

#include "../common/virtio_mmio.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

static int verify_blk_io(void) {
    int fd = open("/dev/vda", O_RDWR);
    if (fd < 0) {
        return 0;
    }

    char wbuf[512];
    char rbuf[512];
    memset(wbuf, 0, sizeof(wbuf));
    memset(rbuf, 0, sizeof(rbuf));
    snprintf(wbuf, sizeof(wbuf), "HANGAR_QNX8_VIRTIO_BLK_VERIFIED");

    if (write(fd, wbuf, sizeof(wbuf)) != (ssize_t)sizeof(wbuf)) {
        close(fd);
        return -1;
    }
    if (lseek(fd, 0, SEEK_SET) != 0) {
        close(fd);
        return -1;
    }
    if (read(fd, rbuf, sizeof(rbuf)) != (ssize_t)sizeof(rbuf)) {
        close(fd);
        return -1;
    }
    close(fd);

    return (memcmp(wbuf, rbuf, 31) == 0) ? 1 : -1;
}

int main(int argc, char **argv) {
    char id_buf[32] = "ecu-000";
    struct hangar_mmio_slot slots[8];
    hangar_discover_mmio_slots(slots, 8, id_buf, sizeof(id_buf));

    const char *id = (argc > 1) ? argv[1] : getenv("HANGAR_ID");
    if (!id) {
        id = id_buf;
    }

    /* Brief wait for backgrounded drivers to attach /dev/vda & /dev/vnet0 */
    usleep(100000);

    struct stat st;
    int has_blk = (stat("/dev/vda", &st) == 0);
    int has_net = (stat("/dev/vnet0", &st) == 0);
    int has_tap = (stat("/dev/tap0", &st) == 0 || stat("/dev/socket", &st) == 0);

    if (has_tap) {
        int ping_rc = system("/proc/boot/ping -c 1 -t 1 10.0.2.15 >/dev/null 2>&1");
        if (ping_rc == 0) {
            printf("HANGAR_NET_TEST PASS (io-sock tap0 10.0.2.15 ping verified)\n");
        } else {
            printf("HANGAR_NET_TEST FAIL (ping rc=%d)\n", ping_rc);
        }
    }

    if (has_net) {
        int r1 = system("/proc/boot/slay -f hangar-net >/dev/null 2>&1");
        usleep(100000);
        int r2 = system("/proc/boot/hangar-net &");
        usleep(150000);
        int alive = (stat("/dev/vnet0", &st) == 0);
        if (r1 == 0 && r2 == 0 && alive) {
            printf("HANGAR_RESTART_TEST PASS (hangar-net killed and restarted)\n");
        } else {
            printf("HANGAR_RESTART_TEST FAIL (r1=%d r2=%d alive=%d)\n", r1, r2, alive);
        }
    }

    if (has_blk) {
        int blk_rc = verify_blk_io();
        if (blk_rc == 1) {
            printf("HANGAR_BLK_TEST PASS (/dev/vda 512B write+read verified)\n");
        } else {
            printf("HANGAR_BLK_TEST FAIL (rc=%d)\n", blk_rc);
        }
    }

    int has_lo = (stat("/dev/lo0", &st) == 0);
    if (has_lo) {
        int mk_rc = system("/proc/boot/mkqnx6fs -q /dev/lo0");
        int mt_rc = (mk_rc == 0) ? system("/proc/boot/mount -t qnx6 -o sync=optional /dev/lo0 /mnt") : -1;
        if (mk_rc == 0 && mt_rc == 0) {
            FILE *fp = fopen("/mnt/ecu_state.txt", "w");
            if (fp) {
                fprintf(fp, "HANGAR_QNX6_MOUNT_OK id=%s\n", id);
                fclose(fp);
            }
            char buf[64] = {0};
            fp = fopen("/mnt/ecu_state.txt", "r");
            if (fp) {
                fgets(buf, sizeof(buf), fp);
                fclose(fp);
            }
            if (strncmp(buf, "HANGAR_QNX6_MOUNT_OK", 20) == 0) {
                printf("HANGAR_MOUNT_TEST PASS (/dev/lo0 -> /mnt qnx6fs verified)\n");
            } else {
                printf("HANGAR_MOUNT_TEST FAIL (readback mismatch)\n");
            }
        } else {
            system("/proc/boot/slog2info");
            printf("HANGAR_MOUNT_TEST FAIL (mk=%d mount=%d)\n", mk_rc, mt_rc);
        }
    }

    printf("HANGAR_READY id=%s blk=%d lo=%d net=%d\n", id, has_blk, has_lo, has_net);
    fflush(stdout);
    return 0;
}
