/*
 * HANGAR Guest Readiness & Fleet Agent
 *
 * Reads the per-instance ECU identity from /proc/boot/bootinfo.dat,
 * verifies /dev/vda block I/O and QNX6 filesystem mount if attached,
 * verifies VirtIO-Net MMIO (vtnet0) connectivity, starts a lightweight
 * TCP health responder on :8080 when vtnet0 is up, and emits HANGAR_READY.
 */

#include "../common/virtio_mmio.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static int parse_tcp_port_from_bootinfo(void) {
#ifdef __QNXNTO__
    FILE *fp = fopen("/proc/boot/bootinfo.dat", "rb");
    if (!fp) return 0;
    char buf[600];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    if (n >= 44) {
        buf[n] = '\0';
        const char *p = strstr(buf + 44, "hangar.tcp=");
        if (p) {
            return atoi(p + 11);
        }
    }
#endif
    return 0;
}

static int verify_tcp_host(const char *id, int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons((uint16_t)port);
    dst.sin_addr.s_addr = inet_addr("10.0.2.2");

    struct timeval tv = {2, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (connect(s, (struct sockaddr *)&dst, sizeof(dst)) != 0) {
        close(s);
        return -1;
    }
    char msg[96];
    int mlen = snprintf(msg, sizeof(msg), "HANGAR_TCP_HELLO id=%s\n", id);
    if (write(s, msg, (size_t)mlen) != mlen) {
        close(s);
        return -1;
    }
    char rbuf[64] = {0};
    ssize_t rn = read(s, rbuf, sizeof(rbuf) - 1);
    close(s);
    return (rn > 0 && strncmp(rbuf, "HANGAR_TCP_ACK", 14) == 0) ? 0 : -1;
}

static void spawn_tcp_health_responder(const char *id) {
    pid_t pid = fork();
    if (pid != 0) {
        return;
    }

    char reply[128];
    int rlen = snprintf(reply, sizeof(reply), "HANGAR_TCP_OK id=%s\n", id);

    while (1) {
        int srv = socket(AF_INET, SOCK_STREAM, 0);
        if (srv < 0) {
            usleep(200000);
            continue;
        }
        int one = 1;
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(8080);
        addr.sin_addr.s_addr = INADDR_ANY;

        if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 8) != 0) {
            close(srv);
            usleep(200000);
            continue;
        }

        while (1) {
            int cli = accept(srv, NULL, NULL);
            if (cli >= 0) {
                (void)write(cli, reply, (size_t)rlen);
                close(cli);
            } else if (errno != EINTR) {
                break;
            }
        }
        close(srv);
        usleep(200000);
    }
}

/*
 * Non-destructive block I/O check on the last sector of /dev/vda: save it,
 * write a pattern, read it back, then restore the original contents.
 * Runs before the filesystem is mounted. Returns 1 on success.
 */
static int verify_blk_io(void) {
    int fd = open("/dev/vda", O_RDWR);
    if (fd < 0) {
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 1024) {
        close(fd);
        return -1;
    }
    off_t off = (st.st_size / 512 - 1) * 512;

    char saved[512], wbuf[512], rbuf[512];
    memset(wbuf, 0, sizeof(wbuf));
    snprintf(wbuf, sizeof(wbuf), "HANGAR_QNX8_VIRTIO_BLK_VERIFIED pid=%d", (int)getpid());

    int ok = pread(fd, saved, sizeof(saved), off) == (ssize_t)sizeof(saved) &&
             pwrite(fd, wbuf, sizeof(wbuf), off) == (ssize_t)sizeof(wbuf) &&
             pread(fd, rbuf, sizeof(rbuf), off) == (ssize_t)sizeof(rbuf) &&
             memcmp(wbuf, rbuf, sizeof(wbuf)) == 0;
    if (pwrite(fd, saved, sizeof(saved), off) != (ssize_t)sizeof(saved)) {
        ok = 0;
    }
    fsync(fd);
    close(fd);
    return ok ? 1 : -1;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0); /* console agent: emit each marker line immediately */
    char id_buf[32] = "ecu-000";
    struct hangar_mmio_slot slots[8];
    hangar_discover_mmio_slots(slots, 8, id_buf, sizeof(id_buf));

    const char *id = (argc > 1) ? argv[1] : getenv("HANGAR_ID");
    if (!id) {
        id = id_buf;
    }

    /* Brief wait for backgrounded drivers to attach /dev/vda */
    usleep(100000);

    struct stat st;
    int has_blk = (stat("/dev/vda", &st) == 0);
    int has_vtnet = (system("/proc/boot/ifconfig vtnet0 >/dev/null 2>&1") == 0);
    int net_ok = 0;
    int blk_ok = 0;
    int mount_ok = 0;

    if (has_vtnet) {
        spawn_tcp_health_responder(id);
        int tcp_port = parse_tcp_port_from_bootinfo();
        if (tcp_port > 0) {
            if (verify_tcp_host(id, tcp_port) == 0) {
                net_ok = 1;
                printf("HANGAR_NET_TEST PASS (devs-vtnet_mmio vtnet0 -> host 10.0.2.2:%d TCP verified)\n", tcp_port);
            } else {
                printf("HANGAR_NET_TEST FAIL (vtnet0 -> 10.0.2.2:%d TCP failed)\n", tcp_port);
            }
        } else {
            int ping_rc = system("/proc/boot/ping -c 1 -t 2 10.0.2.2 >/dev/null 2>&1");
            if (ping_rc == 0) {
                net_ok = 1;
                printf("HANGAR_NET_TEST PASS (devs-vtnet_mmio vtnet0 -> host 10.0.2.2 ping verified)\n");
            } else {
                printf("HANGAR_NET_TEST FAIL (ping 10.0.2.2 rc=%d)\n", ping_rc);
            }
        }
    }

    if (has_blk) {
        int blk_rc = verify_blk_io();
        if (blk_rc == 1) {
            blk_ok = 1;
            printf("HANGAR_BLK_TEST PASS (/dev/vda 512B write+read verified)\n");
        } else {
            printf("HANGAR_BLK_TEST FAIL (rc=%d)\n", blk_rc);
        }
    }

    int has_lo = (stat("/dev/lo0", &st) == 0);
    if (has_lo) {
        /* Keep an existing per-ECU filesystem; format only a blank disk. */
        int mk_rc = 0;
        int mt_rc = system("/proc/boot/mount -t qnx6 -o sync=optional /dev/lo0 /mnt >/dev/null 2>&1");
        if (mt_rc != 0) {
            mk_rc = system("/proc/boot/mkqnx6fs -q /dev/lo0");
            mt_rc = (mk_rc == 0) ? system("/proc/boot/mount -t qnx6 -o sync=optional /dev/lo0 /mnt") : -1;
        }
        if (mt_rc == 0) {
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
                mount_ok = 1;
                printf("HANGAR_MOUNT_TEST PASS (/dev/lo0 -> /mnt qnx6fs verified)\n");
            } else {
                printf("HANGAR_MOUNT_TEST FAIL (readback mismatch)\n");
            }
        } else {
            system("/proc/boot/slog2info");
            printf("HANGAR_MOUNT_TEST FAIL (mk=%d mount=%d)\n", mk_rc, mt_rc);
        }
    }

    /* Report test outcomes, not device presence. */
    printf("HANGAR_READY id=%s blk=%d lo=%d net=%d\n", id, blk_ok, mount_ok, net_ok);
    fflush(stdout);
    return 0;
}
