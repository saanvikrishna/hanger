/*
 * HANGAR VirtIO-Net MMIO Hardware Bottom-Half (QNX 8.0)
 *
 * VirtIO 1.2 MMIO discovery and feature negotiation, RX/TX split virtqueues,
 * interrupt-driven RX completion via InterruptAttachEvent + MsgReceivePulse,
 * and per-descriptor DMA buffers for both directions.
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
#define VTNET_PKT_MAX    2048u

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
    size_t contig = 0;
    if (mem_offset64(mem, NOFD, sz, &phys, &contig) != 0 || contig < sz) {
        munmap(mem, sz);
        return -1;
    }
    memset(mem, 0, sz);
    *virt_out = (uint8_t *)mem;
    *phys_out = (uint64_t)phys;
    return 0;
}

static void free_dma(uint8_t **virt, size_t sz) {
    if (*virt) {
        munmap(*virt, sz);
        *virt = NULL;
    }
}

static void release_all(void) {
    hangar_mmio_reset(&g_vt.mmio); /* we own it: stop DMA before freeing memory */
    hangar_mmio_close(&g_vt.mmio);
    hangar_vring_free(&g_vt.rxq);
    hangar_vring_free(&g_vt.txq);
    free_dma(&g_vt.rx_buf, (size_t)VTNET_Q_SIZE * VTNET_PKT_MAX);
    free_dma(&g_vt.tx_buf, (size_t)VTNET_Q_SIZE * VTNET_PKT_MAX);
}

static void post_rx_slot(uint16_t slot) {
    int d = hangar_vring_alloc_desc(&g_vt.rxq);
    if (d < 0) {
        return;
    }
    g_vt.rxq.desc[d].addr = g_vt.rx_phys + (uint64_t)slot * VTNET_PKT_MAX;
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

    if (hangar_mmio_reset_and_init(&g_vt.mmio, VIRTIO_F_VERSION_1 | VIRTIO_NET_F_MAC) != 0 ||
        hangar_vring_init(&g_vt.mmio, 0, &g_vt.rxq, VTNET_Q_SIZE) != 0 ||
        hangar_vring_init(&g_vt.mmio, 1, &g_vt.txq, VTNET_Q_SIZE) != 0 ||
        alloc_dma((size_t)VTNET_Q_SIZE * VTNET_PKT_MAX, &g_vt.rx_buf, &g_vt.rx_phys) != 0 ||
        alloc_dma((size_t)VTNET_Q_SIZE * VTNET_PKT_MAX, &g_vt.tx_buf, &g_vt.tx_phys) != 0) {
        fprintf(stderr, "devs-vtnet_mmio: device initialisation failed\n");
        hangar_mmio_write32(&g_vt.mmio, VIRTIO_MMIO_STATUS, VIRTIO_STATUS_FAILED);
        release_all();
        return -1;
    }

    if (g_vt.mmio.features & VIRTIO_NET_F_MAC) {
        for (int i = 0; i < 6; i++) {
            mac_out[i] = hangar_mmio_read8(&g_vt.mmio, VIRTIO_MMIO_CONFIG + (uint32_t)i);
        }
    } else {
        /* Locally administered MAC derived from the MMIO slot address. */
        uint64_t b = g_vt.mmio.phys_base;
        uint8_t mac[6] = {0x02, 0x48, 0x47, (uint8_t)(b >> 16), (uint8_t)(b >> 8), (uint8_t)b};
        memcpy(mac_out, mac, 6);
    }

    if (hangar_mmio_attach_irq(&g_vt.mmio) != 0) {
        fprintf(stderr, "devs-vtnet_mmio: IRQ %u attach failed; device not started\n", g_vt.mmio.irq);
        hangar_mmio_write32(&g_vt.mmio, VIRTIO_MMIO_STATUS, VIRTIO_STATUS_FAILED);
        release_all();
        return -1;
    }

    /* virtio-net header: 12 bytes with VERSION_1 (num_buffers present), 10 legacy. */
    g_vt.hdr_len = (g_vt.mmio.features & VIRTIO_F_VERSION_1) ? 12u : 10u;

    hangar_mmio_driver_ok(&g_vt.mmio);
    for (uint16_t i = 0; i < g_vt.rxq.num; i++) {
        post_rx_slot(i);
    }

    g_vt.active = 1;
    g_vt.running = 1;
    fprintf(stderr, "devs-vtnet_mmio: attached @ 0x%llx ver=%u hdr=%u irq=%u irq_enabled=%d "
            "mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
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
        return g_vt.running ? 0 : -1;
    }
    if (used_id >= g_vt.rxq.num) {
        return 0; /* device returned an invalid descriptor index: ignore */
    }

    uint64_t addr = g_vt.rxq.desc[used_id].addr;
    hangar_vring_free_desc(&g_vt.rxq, used_id);

    uint64_t off = addr - g_vt.rx_phys;
    if (addr < g_vt.rx_phys || (off % VTNET_PKT_MAX) != 0 || off / VTNET_PKT_MAX >= g_vt.rxq.num) {
        return 0; /* not one of our buffers */
    }
    uint16_t slot = (uint16_t)(off / VTNET_PKT_MAX);

    int got_pkt = 0;
    /* Never trust the device-reported length beyond the posted buffer. */
    if (used_len > g_vt.hdr_len && used_len <= VTNET_PKT_MAX) {
        uint32_t frame_len = used_len - g_vt.hdr_len;
        if (frame_len <= max_len) {
            memcpy(pkt_out, g_vt.rx_buf + off + g_vt.hdr_len, frame_len);
            *len_out = frame_len;
            got_pkt = 1;
        }
    }
    post_rx_slot(slot);
    return got_pkt;
}

uint8_t *vtnet_hw_tx_reserve(uint32_t len, int *slot_out) {
    if (!g_vt.active || !g_vt.running || len == 0 || len > VTNET_PKT_MAX - g_vt.hdr_len) {
        return NULL;
    }
    pthread_mutex_lock(&g_vt.tx_lock);

    /* Reclaim descriptors the device has finished with. */
    uint16_t used_id = 0;
    uint32_t used_len = 0;
    while (hangar_vring_poll_used(&g_vt.txq, &used_id, &used_len)) {
        if (used_id < g_vt.txq.num) {
            hangar_vring_free_desc(&g_vt.txq, used_id);
        }
    }

    int d = hangar_vring_alloc_desc(&g_vt.txq);
    if (d < 0) {
        pthread_mutex_unlock(&g_vt.tx_lock);
        return NULL;
    }
    uint8_t *buf = g_vt.tx_buf + (size_t)d * VTNET_PKT_MAX;
    memset(buf, 0, g_vt.hdr_len);
    *slot_out = d;
    return buf + g_vt.hdr_len;
}

void vtnet_hw_tx_commit(int slot, uint32_t len) {
    g_vt.txq.desc[slot].addr = g_vt.tx_phys + (uint64_t)slot * VTNET_PKT_MAX;
    g_vt.txq.desc[slot].len = g_vt.hdr_len + len;
    g_vt.txq.desc[slot].flags = 0;
    g_vt.txq.desc[slot].next = 0;
    hangar_vring_submit(&g_vt.mmio, 1, &g_vt.txq, (uint16_t)slot);
    pthread_mutex_unlock(&g_vt.tx_lock);
}

void vtnet_hw_stop(void) {
    g_vt.running = 0;
    hangar_mmio_wake(&g_vt.mmio);
}

void vtnet_hw_shutdown(void) {
    if (!g_vt.active) {
        return;
    }
    g_vt.running = 0;
    pthread_mutex_lock(&g_vt.tx_lock);
    g_vt.active = 0;
    release_all();
    pthread_mutex_unlock(&g_vt.tx_lock);
}
