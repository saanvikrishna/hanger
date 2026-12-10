/*
 * HANGAR VirtIO-Net MMIO Hardware Bottom-Half (QNX 8.0)
 *
 * Implements VirtIO 1.2 MMIO discovery, RX/TX split virtqueues,
 * interrupt-driven completion via InterruptAttachEvent + MsgReceivePulse,
 * and DMA bounce buffers.
 */

#include "vtnet_mmio_hw.h"
#include "../common/virtio_mmio.h"
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

#define VIRTIO_NET_F_MAC (1ULL << 5)
#define VTNET_Q_SIZE     64
#define VTNET_PKT_MAX    2048

struct virtio_net_hdr_v1 {
    uint8_t flags;
    uint8_t gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
    uint16_t num_buffers;
} __attribute__((packed));

static struct {
    int active;
    volatile int running;
    uint32_t hdr_len;
    struct hangar_mmio_dev mmio;
    struct hangar_vring rxq;
    struct hangar_vring txq;
    uint8_t *rx_buf;
    uint64_t rx_phys;
    uint8_t *tx_buf;
    uint64_t tx_phys;
    pthread_mutex_t tx_lock;
} g_vt;

static int alloc_dma(size_t sz, uint8_t **virt_out, uint64_t *phys_out) {
    void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE | PROT_NOCACHE,
                     MAP_PHYS | MAP_ANON | MAP_PRIVATE, NOFD, 0);
    if (mem == MAP_FAILED) {
        return -1;
    }
    off64_t phys = 0;
    if (mem_offset64(mem, NOFD, 1, &phys, NULL) != 0) {
        munmap(mem, sz);
        return -1;
    }
    memset(mem, 0, sz);
    *virt_out = (uint8_t *)mem;
    *phys_out = (uint64_t)phys;
    return 0;
}

static void post_rx_slot(uint16_t slot) {
    int d = hangar_vring_alloc_desc(&g_vt.rxq);
    if (d < 0) {
        return;
    }
    uint64_t off = (uint64_t)slot * VTNET_PKT_MAX;
    g_vt.rxq.desc[d].addr = g_vt.rx_phys + off;
    g_vt.rxq.desc[d].len = VTNET_PKT_MAX;
    g_vt.rxq.desc[d].flags = VRING_DESC_F_WRITE;
    g_vt.rxq.desc[d].next = 0;
    hangar_vring_submit(&g_vt.mmio, 0, &g_vt.rxq, (uint16_t)d);
}

int vtnet_hw_init(uint8_t mac_out[6]) {
    memset(&g_vt, 0, sizeof(g_vt));
    pthread_mutex_init(&g_vt.tx_lock, NULL);

    struct hangar_mmio_slot slots[24];
    int nslots = hangar_discover_mmio_slots(slots, 24, NULL, 0);
    int found = 0;

    for (int i = 0; i < nslots; i++) {
        if (hangar_mmio_open(&g_vt.mmio, slots[i].base, slots[i].size, slots[i].irq) != 0) {
            continue;
        }
        if (g_vt.mmio.device_id == VIRTIO_DEV_NET) {
            found = 1;
            break;
        }
        hangar_mmio_close(&g_vt.mmio);
    }

    if (!found) {
        return -1;
    }

    if (hangar_mmio_reset_and_init(&g_vt.mmio, VIRTIO_F_VERSION_1 | VIRTIO_NET_F_MAC) != 0) {
        hangar_mmio_close(&g_vt.mmio);
        return -1;
    }

    if (hangar_vring_init(&g_vt.mmio, 0, &g_vt.rxq, VTNET_Q_SIZE) != 0 ||
        hangar_vring_init(&g_vt.mmio, 1, &g_vt.txq, VTNET_Q_SIZE) != 0) {
        hangar_mmio_close(&g_vt.mmio);
        return -1;
    }

    if (alloc_dma(VTNET_Q_SIZE * VTNET_PKT_MAX, &g_vt.rx_buf, &g_vt.rx_phys) != 0 ||
        alloc_dma(VTNET_PKT_MAX, &g_vt.tx_buf, &g_vt.tx_phys) != 0) {
        hangar_mmio_close(&g_vt.mmio);
        return -1;
    }

    for (int i = 0; i < 6; i++) {
        mac_out[i] = (uint8_t)hangar_mmio_read8(&g_vt.mmio, VIRTIO_MMIO_CONFIG + (uint32_t)i);
    }

    if (hangar_mmio_attach_irq(&g_vt.mmio) != 0) {
        fprintf(stderr, "devs-vtnet_mmio: failed to attach IRQ %u\n", g_vt.mmio.irq);
    }

    hangar_mmio_driver_ok(&g_vt.mmio);

    /* Pre-populate RX ring */
    for (uint16_t i = 0; i < g_vt.rxq.num && i < VTNET_Q_SIZE; i++) {
        post_rx_slot(i);
    }

    g_vt.active = 1;
    g_vt.running = 1;
    g_vt.hdr_len = (g_vt.mmio.version >= 2) ? (uint32_t)sizeof(struct virtio_net_hdr_v1) : 10u;
    fprintf(stderr, "devs-vtnet_mmio: attached @ 0x%llx ver=%u hdr=%u irq=%u irq_enabled=%d mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
            (unsigned long long)g_vt.mmio.phys_base, g_vt.mmio.version, g_vt.hdr_len,
            g_vt.mmio.irq, g_vt.mmio.irq_enabled,
            mac_out[0], mac_out[1], mac_out[2], mac_out[3], mac_out[4], mac_out[5]);
    return 0;
}

int vtnet_hw_wait_rx(uint8_t *pkt_out, uint32_t max_len, uint32_t *len_out) {
    if (!g_vt.active || !g_vt.running) {
        return -1;
    }
    uint16_t used_id = 0;
    uint32_t used_len = 0;
    if (!hangar_vring_wait_used(&g_vt.mmio, &g_vt.rxq, &used_id, &used_len, 200000000ULL)) {
        return 0;
    }

    int got_pkt = 0;
    if (used_id < g_vt.rxq.num) {
        uint64_t addr = g_vt.rxq.desc[used_id].addr;
        uint32_t slot = (uint32_t)((addr - g_vt.rx_phys) / VTNET_PKT_MAX);
        hangar_vring_free_desc(&g_vt.rxq, used_id);

        if (slot < VTNET_Q_SIZE && used_len > g_vt.hdr_len) {
            uint32_t frame_len = used_len - g_vt.hdr_len;
            const uint8_t *frame = g_vt.rx_buf + (uint64_t)slot * VTNET_PKT_MAX + g_vt.hdr_len;
            if (frame_len <= max_len) {
                memcpy(pkt_out, frame, frame_len);
                *len_out = frame_len;
                got_pkt = 1;
            }
        }
        if (slot < VTNET_Q_SIZE) {
            post_rx_slot((uint16_t)slot);
        }
    } else {
        hangar_vring_free_desc(&g_vt.rxq, used_id);
    }
    return got_pkt;
}

int vtnet_hw_tx(const uint8_t *pkt, uint32_t len) {
    if (!g_vt.active || len == 0 || len > (VTNET_PKT_MAX - sizeof(struct virtio_net_hdr_v1))) {
        return -EINVAL;
    }

    pthread_mutex_lock(&g_vt.tx_lock);

    uint16_t used_id = 0;
    uint32_t used_len = 0;
    while (hangar_vring_poll_used(&g_vt.txq, &used_id, &used_len)) {
        hangar_vring_free_desc(&g_vt.txq, used_id);
    }

    int d = hangar_vring_alloc_desc(&g_vt.txq);
    if (d < 0) {
        pthread_mutex_unlock(&g_vt.tx_lock);
        return -EBUSY;
    }

    memset(g_vt.tx_buf, 0, g_vt.hdr_len);
    memcpy(g_vt.tx_buf + g_vt.hdr_len, pkt, len);

    g_vt.txq.desc[d].addr = g_vt.tx_phys;
    g_vt.txq.desc[d].len = g_vt.hdr_len + len;
    g_vt.txq.desc[d].flags = 0;
    g_vt.txq.desc[d].next = 0;

    hangar_vring_submit(&g_vt.mmio, 1, &g_vt.txq, (uint16_t)d);

    for (int i = 0; i < 1000; i++) {
        if (hangar_vring_poll_used(&g_vt.txq, &used_id, &used_len)) {
            hangar_vring_free_desc(&g_vt.txq, used_id);
            break;
        }
        usleep(10);
    }

    pthread_mutex_unlock(&g_vt.tx_lock);
    return 0;
}

void vtnet_hw_shutdown(void) {
    if (!g_vt.active) {
        return;
    }
    g_vt.running = 0;
    hangar_mmio_close(&g_vt.mmio);
    g_vt.active = 0;
}
