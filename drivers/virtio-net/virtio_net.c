/*
 * HANGAR VirtIO-Net MMIO Driver & io-sock /dev/tap0 Bridge
 *
 * Bridges raw Ethernet frames between QNX 8.0's io-sock (/dev/tap0) and
 * VirtIO-Net MMIO RX/TX virtqueues using interrupt pulses, while exposing
 * /dev/vnet0 for status/health checks and clean SIGTERM restartability (M6).
 */

#include "../common/virtio_mmio.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __QNXNTO__
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#endif

#define VIRTIO_NET_F_MAC (1ULL << 5)
#define RX_BUF_COUNT     16
#define PKT_BUF_SIZE     2048

struct virtio_net_hdr_v1 {
    uint8_t flags;
    uint8_t gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
    uint16_t num_buffers;
} __attribute__((packed));

struct hangar_net_device {
    struct hangar_mmio_dev mmio;
    struct hangar_vring rx_vq;
    struct hangar_vring tx_vq;
    uint8_t mac[6];
    int tap_fd;
    void *rx_dma;
    uint64_t rx_phys;
    void *tx_dma;
    uint64_t tx_phys;
    uint64_t rx_packets;
    uint64_t tx_packets;
};

static volatile sig_atomic_t g_running = 1;
static struct hangar_net_device g_ndev;

static void handle_sigterm(int sig) {
    (void)sig;
    g_running = 0;
}

static void *alloc_dma(size_t sz, uint64_t *out_phys) {
#ifdef __QNXNTO__
    void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE | PROT_NOCACHE,
                   MAP_PHYS | MAP_ANON | MAP_PRIVATE, NOFD, 0);
    if (p == MAP_FAILED) return NULL;
    off64_t phys = 0;
    if (mem_offset64(p, NOFD, 1, &phys, NULL) != 0) {
        munmap(p, sz);
        return NULL;
    }
    *out_phys = (uint64_t)phys;
    return p;
#else
    void *p = NULL;
    if (posix_memalign(&p, 4096, sz) != 0) return NULL;
    *out_phys = (uint64_t)(uintptr_t)p;
    return p;
#endif
}

static void post_rx_buffer(struct hangar_net_device *ndev, int slot) {
    int d = hangar_vring_alloc_desc(&ndev->rx_vq);
    if (d < 0) return;
    ndev->rx_vq.desc[d].addr = ndev->rx_phys + (uint64_t)slot * PKT_BUF_SIZE;
    ndev->rx_vq.desc[d].len = PKT_BUF_SIZE;
    ndev->rx_vq.desc[d].flags = VRING_DESC_F_WRITE;
    ndev->rx_vq.desc[d].next = 0;
    hangar_vring_submit(&ndev->mmio, 0, &ndev->rx_vq, (uint16_t)d);
}

static int net_init_device(struct hangar_net_device *ndev, uint64_t base, uint64_t size, uint32_t irq) {
    memset(ndev, 0, sizeof(*ndev));
    ndev->tap_fd = -1;
    if (hangar_mmio_open(&ndev->mmio, base, size, irq) != 0) {
        return -1;
    }
    if (ndev->mmio.device_id != VIRTIO_DEV_NET) {
        hangar_mmio_close(&ndev->mmio);
        return -1;
    }
    if (hangar_mmio_reset_and_init(&ndev->mmio, VIRTIO_NET_F_MAC) != 0) {
        hangar_mmio_close(&ndev->mmio);
        return -1;
    }
    if (hangar_vring_init(&ndev->mmio, 0, &ndev->rx_vq, 64) != 0 ||
        hangar_vring_init(&ndev->mmio, 1, &ndev->tx_vq, 64) != 0) {
        hangar_vring_free(&ndev->rx_vq);
        hangar_vring_free(&ndev->tx_vq);
        hangar_mmio_close(&ndev->mmio);
        return -1;
    }

    ndev->rx_dma = alloc_dma(RX_BUF_COUNT * PKT_BUF_SIZE, &ndev->rx_phys);
    ndev->tx_dma = alloc_dma(PKT_BUF_SIZE, &ndev->tx_phys);
    if (!ndev->rx_dma || !ndev->tx_dma) {
        hangar_vring_free(&ndev->rx_vq);
        hangar_vring_free(&ndev->tx_vq);
        hangar_mmio_close(&ndev->mmio);
        return -1;
    }

    for (int i = 0; i < 6; i++) {
        ndev->mac[i] = hangar_mmio_read8(&ndev->mmio, VIRTIO_MMIO_CONFIG + (uint32_t)i);
    }

    hangar_mmio_attach_irq(&ndev->mmio);
    hangar_mmio_driver_ok(&ndev->mmio);

    for (int i = 0; i < RX_BUF_COUNT; i++) {
        post_rx_buffer(ndev, i);
    }
    return 0;
}

#ifdef __QNXNTO__
static void *rx_worker(void *arg) {
    struct hangar_net_device *ndev = (struct hangar_net_device *)arg;
    size_t hdr_sz = sizeof(struct virtio_net_hdr_v1);
    while (g_running) {
        uint16_t id = 0;
        uint32_t len = 0;
        if (hangar_vring_wait_used(&ndev->mmio, &ndev->rx_vq, &id, &len, 50000000ULL)) {
            if (len > hdr_sz && ndev->tap_fd >= 0) {
                uint8_t *pkt = (uint8_t *)ndev->rx_dma + ((uint64_t)(id % RX_BUF_COUNT) * PKT_BUF_SIZE) + hdr_sz;
                (void)write(ndev->tap_fd, pkt, len - hdr_sz);
                ndev->rx_packets++;
            }
            hangar_vring_free_desc(&ndev->rx_vq, id);
            post_rx_buffer(ndev, id % RX_BUF_COUNT);
        }
    }
    return NULL;
}

static void *tx_worker(void *arg) {
    struct hangar_net_device *ndev = (struct hangar_net_device *)arg;
    size_t hdr_sz = sizeof(struct virtio_net_hdr_v1);
    uint8_t frame[PKT_BUF_SIZE];
    while (g_running && ndev->tap_fd >= 0) {
        ssize_t n = read(ndev->tap_fd, frame, sizeof(frame) - hdr_sz);
        if (n <= 0) {
            usleep(1000);
            continue;
        }
        memset(ndev->tx_dma, 0, hdr_sz);
        memcpy((uint8_t *)ndev->tx_dma + hdr_sz, frame, (size_t)n);

        int d = hangar_vring_alloc_desc(&ndev->tx_vq);
        if (d < 0) continue;
        ndev->tx_vq.desc[d].addr = ndev->tx_phys;
        ndev->tx_vq.desc[d].len = (uint32_t)(hdr_sz + (size_t)n);
        ndev->tx_vq.desc[d].flags = 0;
        ndev->tx_vq.desc[d].next = 0;
        hangar_vring_submit(&ndev->mmio, 1, &ndev->tx_vq, (uint16_t)d);

        uint16_t uid = 0;
        uint32_t ulen = 0;
        for (int t = 0; t < 10000; t++) {
            if (hangar_vring_poll_used(&ndev->tx_vq, &uid, &ulen)) {
                hangar_vring_free_desc(&ndev->tx_vq, uid);
                ndev->tx_packets++;
                break;
            }
        }
    }
    return NULL;
}

int main(int argc, char **argv) {
    signal(SIGTERM, handle_sigterm);
    signal(SIGINT, handle_sigterm);

    struct hangar_mmio_slot slots[8];
    int nslots = 0;
    for (int i = 1; i < argc; i++) {
        nslots += hangar_parse_mmio_cmdline(argv[i], slots + nslots, 8 - nslots);
    }
    if (nslots == 0) {
        nslots = hangar_discover_mmio_slots(slots, 8, NULL, 0);
    }

    int found = 0;
    for (int i = 0; i < nslots; i++) {
        if (net_init_device(&g_ndev, slots[i].base, slots[i].size, slots[i].irq) == 0) {
            printf("hangar-net: attached virtio-net @ 0x%llx mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
                   (unsigned long long)slots[i].base,
                   g_ndev.mac[0], g_ndev.mac[1], g_ndev.mac[2],
                   g_ndev.mac[3], g_ndev.mac[4], g_ndev.mac[5]);
            found = 1;
            break;
        }
    }
    if (!found) {
        fprintf(stderr, "hangar-net: no virtio-net MMIO device found\n");
        return 1;
    }

    g_ndev.tap_fd = open("/dev/tap0", O_RDWR);
    if (g_ndev.tap_fd >= 0) {
        printf("hangar-net: bridged to io-sock /dev/tap0\n");
    }

    pthread_t rx_tid, tx_tid;
    pthread_create(&rx_tid, NULL, rx_worker, &g_ndev);
    if (g_ndev.tap_fd >= 0) {
        pthread_create(&tx_tid, NULL, tx_worker, &g_ndev);
    }

    dispatch_t *dpp = dispatch_create();
    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    iofunc_attr_t attr;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 4096;

    if (resmgr_attach(dpp, &rattr, "/dev/vnet0", _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr) < 0) {
        perror("resmgr_attach /dev/vnet0");
        return 1;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    while (g_running) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            break;
        }
        dispatch_handler(ctp);
    }

    if (g_ndev.tap_fd >= 0) {
        close(g_ndev.tap_fd);
    }
    hangar_mmio_write32(&g_ndev.mmio, VIRTIO_MMIO_STATUS, 0);
    hangar_vring_free(&g_ndev.rx_vq);
    hangar_vring_free(&g_ndev.tx_vq);
    hangar_mmio_close(&g_ndev.mmio);
    return 0;
}
#endif
