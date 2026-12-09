#include "virtio_mmio.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>

#ifdef __QNXNTO__
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <hw/inout.h>
#include <drvr/support.h>
#endif

static inline void hangar_mb(void) {
    __sync_synchronize();
}

static uint64_t parse_size_token(const char *s, const char **endp) {
    char *end = NULL;
    uint64_t val = strtoull(s, &end, 0);
    if (end && (*end == 'K' || *end == 'k')) {
        val *= 1024ULL;
        end++;
    } else if (end && (*end == 'M' || *end == 'm')) {
        val *= 1024ULL * 1024ULL;
        end++;
    }
    if (endp) {
        *endp = end;
    }
    return val;
}

int hangar_parse_mmio_cmdline(const char *cmdline, struct hangar_mmio_slot *slots, int max_slots) {
    if (!cmdline || !slots || max_slots <= 0) {
        return 0;
    }
    int count = 0;
    const char *p = cmdline;
    const char *prefix = "virtio_mmio.device=";
    size_t plen = strlen(prefix);

    while ((p = strstr(p, prefix)) != NULL && count < max_slots) {
        p += plen;
        const char *after_size = NULL;
        uint64_t sz = parse_size_token(p, &after_size);
        if (!after_size || *after_size != '@') {
            continue;
        }
        char *after_base = NULL;
        uint64_t base = strtoull(after_size + 1, &after_base, 0);
        if (!after_base || *after_base != ':') {
            continue;
        }
        uint32_t irq = (uint32_t)strtoul(after_base + 1, NULL, 0);
        slots[count].base = base;
        slots[count].size = sz ? sz : 4096ULL;
        slots[count].irq = irq;
        count++;
    }
    return count;
}

struct hangar_boot_info {
    char sig[8];
    uint32_t version;
    char hangar_id[32];
    char cmdline[512];
} __attribute__((packed));

int hangar_discover_mmio_slots(struct hangar_mmio_slot *slots, int max_slots,
                               char *out_id, size_t out_id_sz) {
    int nslots = 0;
#ifdef __QNXNTO__
    FILE *fp = fopen("/proc/boot/bootinfo.dat", "rb");
    if (fp) {
        struct hangar_boot_info bi;
        if (fread(&bi, 1, sizeof(bi), fp) == sizeof(bi) &&
            memcmp(bi.sig, "HANGBOOT", 8) == 0) {
            if (out_id && out_id_sz > 0 && bi.hangar_id[0]) {
                snprintf(out_id, out_id_sz, "%s", bi.hangar_id);
            }
            nslots = hangar_parse_mmio_cmdline(bi.cmdline, slots, max_slots);
            if (nslots == 0 && strstr(bi.cmdline, "pci=off") != NULL) {
                fclose(fp);
                return 0;
            }
        }
        fclose(fp);
    }
#endif
    if (nslots == 0 && max_slots > 0) {
        /* QEMU -M microvm places 24 VirtIO-MMIO slots at 0xfeb00000..0xfeb02e00 (top-down, GSI 16+i) */
        for (int idx = 23; idx >= 0 && nslots < max_slots; idx--) {
            slots[nslots].base = 0xfeb00000ULL + (uint64_t)idx * 0x200ULL;
            slots[nslots].size = 0x200ULL;
            slots[nslots].irq = 16u + (uint32_t)idx;
            nslots++;
        }
    }
    return nslots;
}

uint32_t hangar_mmio_read32(const struct hangar_mmio_dev *dev, uint32_t offset) {
    volatile uint32_t *reg = (volatile uint32_t *)(dev->mmio + offset);
    uint32_t val = *reg;
    hangar_mb();
    return val;
}

void hangar_mmio_write32(const struct hangar_mmio_dev *dev, uint32_t offset, uint32_t val) {
    volatile uint32_t *reg = (volatile uint32_t *)(dev->mmio + offset);
    hangar_mb();
    *reg = val;
}

uint8_t hangar_mmio_read8(const struct hangar_mmio_dev *dev, uint32_t offset) {
    volatile uint8_t *reg = (volatile uint8_t *)(dev->mmio + offset);
    uint8_t val = *reg;
    hangar_mb();
    return val;
}

int hangar_mmio_open(struct hangar_mmio_dev *dev, uint64_t phys_base, uint64_t size, uint32_t irq) {
    memset(dev, 0, sizeof(*dev));
    dev->phys_base = phys_base;
    dev->size = size ? size : 4096ULL;
    dev->irq = irq;

#ifdef __QNXNTO__
    ThreadCtl(_NTO_TCTL_IO, 0);
    uint64_t page_base = phys_base & ~0xFFFULL;
    uint64_t page_off = phys_base & 0xFFFULL;
    size_t map_len = (size_t)((page_off + dev->size + 0xFFFULL) & ~0xFFFULL);
    void *mapped = mmap_device_memory(NULL, map_len,
                                      PROT_READ | PROT_WRITE | PROT_NOCACHE,
                                      0, page_base);
    if (mapped == MAP_FAILED) {
        return -1;
    }
    dev->mmio = (volatile uint8_t *)mapped + page_off;
#else
    /* Host/unit-test mode: caller may pre-populate dev->mmio or pass virtual addr */
    dev->mmio = (volatile uint8_t *)(uintptr_t)phys_base;
#endif

    uint32_t magic = hangar_mmio_read32(dev, VIRTIO_MMIO_MAGIC_VALUE);
    if (magic != VIRTIO_MMIO_MAGIC) {
        hangar_mmio_close(dev);
        return -1;
    }

    dev->version = hangar_mmio_read32(dev, VIRTIO_MMIO_VERSION);
    dev->device_id = hangar_mmio_read32(dev, VIRTIO_MMIO_DEVICE_ID);
    dev->vendor_id = hangar_mmio_read32(dev, VIRTIO_MMIO_VENDOR_ID);

    if (dev->device_id == 0) {
        hangar_mmio_close(dev);
        return -1;
    }
    return 0;
}

void hangar_mmio_close(struct hangar_mmio_dev *dev) {
#ifdef __QNXNTO__
    if (dev->irq_enabled) {
        InterruptDetach(dev->intr_id);
        ConnectDetach(dev->coid);
        ChannelDestroy(dev->chid);
        dev->irq_enabled = 0;
    }
    if (dev->mmio) {
        uint64_t page_off = dev->phys_base & 0xFFFULL;
        size_t map_len = (size_t)((page_off + dev->size + 0xFFFULL) & ~0xFFFULL);
        munmap_device_memory((void *)(dev->mmio - page_off), map_len);
    }
#endif
    dev->mmio = NULL;
}

#define HANGAR_IRQ_PULSE_CODE (_PULSE_CODE_MINAVAIL + 1)

int hangar_mmio_attach_irq(struct hangar_mmio_dev *dev) {
#ifdef __QNXNTO__
    if (dev->irq == 0) {
        return -1;
    }
    dev->chid = ChannelCreate(_NTO_CHF_DISCONNECT | _NTO_CHF_UNBLOCK);
    if (dev->chid < 0) {
        return -1;
    }
    dev->coid = ConnectAttach(0, 0, dev->chid, _NTO_SIDE_CHANNEL, 0);
    if (dev->coid < 0) {
        ChannelDestroy(dev->chid);
        return -1;
    }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, dev->coid, SIGEV_PULSE_PRIO_INHERIT, HANGAR_IRQ_PULSE_CODE, 0);
    dev->intr_id = InterruptAttachEvent((int)dev->irq, &ev, _NTO_INTR_FLAGS_TRK_MSK);
    if (dev->intr_id < 0) {
        fprintf(stderr, "hangar-mmio: InterruptAttachEvent(irq=%u) failed: %s (errno=%d)\n",
                dev->irq, strerror(errno), errno);
        ConnectDetach(dev->coid);
        ChannelDestroy(dev->chid);
        return -1;
    }
    dev->irq_enabled = 1;
    return 0;
#else
    (void)dev;
    return -1;
#endif
}

int hangar_vring_wait_used(struct hangar_mmio_dev *dev, struct hangar_vring *vq,
                         uint16_t *out_id, uint32_t *out_len, uint64_t timeout_ns) {
    if (hangar_vring_poll_used(vq, out_id, out_len)) {
        return 1;
    }
#ifdef __QNXNTO__
    if (dev->irq_enabled) {
        struct _pulse pulse;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &timeout_ns, NULL);
        int r = MsgReceivePulse(dev->chid, &pulse, sizeof(pulse), NULL);
        if (r == 0) {
            uint32_t istat = hangar_mmio_read32(dev, VIRTIO_MMIO_INTERRUPT_STATUS);
            if (istat) {
                hangar_mmio_write32(dev, VIRTIO_MMIO_INTERRUPT_ACK, istat);
            }
            InterruptUnmask((int)dev->irq, dev->intr_id);
        }
        if (hangar_vring_poll_used(vq, out_id, out_len)) {
            return 1;
        }
    }
#else
    (void)dev;
    (void)timeout_ns;
#endif
    return 0;
}

int hangar_mmio_reset_and_init(struct hangar_mmio_dev *dev, uint64_t requested_features) {
    /* 1. Reset device */
    hangar_mmio_write32(dev, VIRTIO_MMIO_STATUS, 0);

    /* 2. Set ACKNOWLEDGE, then ACKNOWLEDGE | DRIVER (strict VirtIO 1.2 order) */
    hangar_mmio_write32(dev, VIRTIO_MMIO_STATUS, VIRTIO_STATUS_ACKNOWLEDGE);
    uint32_t status = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER;
    hangar_mmio_write32(dev, VIRTIO_MMIO_STATUS, status);

    /* 3. Read & negotiate features */
    hangar_mmio_write32(dev, VIRTIO_MMIO_DEVICE_FEATURES_SEL, 0);
    uint32_t dev_feat_lo = hangar_mmio_read32(dev, VIRTIO_MMIO_DEVICE_FEATURES);
    hangar_mmio_write32(dev, VIRTIO_MMIO_DEVICE_FEATURES_SEL, 1);
    uint32_t dev_feat_hi = hangar_mmio_read32(dev, VIRTIO_MMIO_DEVICE_FEATURES);

    uint64_t dev_features = ((uint64_t)dev_feat_hi << 32) | dev_feat_lo;
    if (dev->version >= 2) {
        requested_features |= VIRTIO_F_VERSION_1;
    }
    uint64_t drv_features = dev_features & requested_features;

    hangar_mmio_write32(dev, VIRTIO_MMIO_DRIVER_FEATURES_SEL, 0);
    hangar_mmio_write32(dev, VIRTIO_MMIO_DRIVER_FEATURES, (uint32_t)(drv_features & 0xFFFFFFFFu));
    hangar_mmio_write32(dev, VIRTIO_MMIO_DRIVER_FEATURES_SEL, 1);
    hangar_mmio_write32(dev, VIRTIO_MMIO_DRIVER_FEATURES, (uint32_t)(drv_features >> 32));

    if (dev->version >= 2) {
        status |= VIRTIO_STATUS_FEATURES_OK;
        hangar_mmio_write32(dev, VIRTIO_MMIO_STATUS, status);
        if ((hangar_mmio_read32(dev, VIRTIO_MMIO_STATUS) & VIRTIO_STATUS_FEATURES_OK) == 0) {
            hangar_mmio_write32(dev, VIRTIO_MMIO_STATUS, VIRTIO_STATUS_FAILED);
            return -1;
        }
    } else {
        hangar_mmio_write32(dev, VIRTIO_MMIO_GUEST_PAGE_SIZE, 4096);
    }

    return 0;
}

void hangar_mmio_driver_ok(struct hangar_mmio_dev *dev) {
    uint32_t status = hangar_mmio_read32(dev, VIRTIO_MMIO_STATUS);
    hangar_mmio_write32(dev, VIRTIO_MMIO_STATUS, status | VIRTIO_STATUS_DRIVER_OK);
}

static size_t align_up(size_t val, size_t align) {
    return (val + align - 1) & ~(align - 1);
}

int hangar_vring_init(struct hangar_mmio_dev *dev, uint32_t queue_idx,
                      struct hangar_vring *vq, uint16_t max_num) {
    memset(vq, 0, sizeof(*vq));

    hangar_mmio_write32(dev, VIRTIO_MMIO_QUEUE_SEL, queue_idx);
    uint32_t qmax = hangar_mmio_read32(dev, VIRTIO_MMIO_QUEUE_NUM_MAX);
    if (qmax == 0) {
        return -1;
    }

    uint16_t num = (max_num < qmax) ? max_num : (uint16_t)qmax;
    vq->num = num;
    vq->num_free = num;
    vq->free_head = 0;
    vq->last_used_idx = 0;

    size_t desc_sz = sizeof(struct vring_desc) * num;
    size_t avail_sz = sizeof(struct vring_avail) + sizeof(uint16_t) * (num + 1);
    size_t used_off = align_up(desc_sz + avail_sz, 4096);
    size_t used_sz = sizeof(struct vring_used) + sizeof(struct vring_used_elem) * num + sizeof(uint16_t);
    vq->mem_size = align_up(used_off + used_sz, 4096);

#ifdef __QNXNTO__
    void *mem = mmap(NULL, vq->mem_size, PROT_READ | PROT_WRITE | PROT_NOCACHE,
                     MAP_PHYS | MAP_ANON | MAP_PRIVATE, NOFD, 0);
    if (mem == MAP_FAILED) {
        return -1;
    }
    off64_t phys = 0;
    if (mem_offset64(mem, NOFD, 1, &phys, NULL) != 0) {
        munmap(mem, vq->mem_size);
        return -1;
    }
    vq->mem_virt = mem;
    vq->mem_phys = (uint64_t)phys;
#else
    void *mem = NULL;
    if (posix_memalign(&mem, 4096, vq->mem_size) != 0) {
        return -1;
    }
    vq->mem_virt = mem;
    vq->mem_phys = (uint64_t)(uintptr_t)mem;
#endif

    memset(vq->mem_virt, 0, vq->mem_size);
    vq->desc = (struct vring_desc *)vq->mem_virt;
    vq->avail = (struct vring_avail *)((uint8_t *)vq->mem_virt + desc_sz);
    vq->used = (struct vring_used *)((uint8_t *)vq->mem_virt + used_off);

    for (uint16_t i = 0; i < num - 1; i++) {
        vq->desc[i].next = i + 1;
    }
    vq->desc[num - 1].next = 0xffff;

    hangar_mmio_write32(dev, VIRTIO_MMIO_QUEUE_NUM, num);

    if (dev->version >= 2) {
        uint64_t desc_p = vq->mem_phys;
        uint64_t avail_p = vq->mem_phys + desc_sz;
        uint64_t used_p = vq->mem_phys + used_off;

        hangar_mmio_write32(dev, VIRTIO_MMIO_QUEUE_DESC_LOW, (uint32_t)(desc_p & 0xFFFFFFFFu));
        hangar_mmio_write32(dev, VIRTIO_MMIO_QUEUE_DESC_HIGH, (uint32_t)(desc_p >> 32));
        hangar_mmio_write32(dev, VIRTIO_MMIO_QUEUE_AVAIL_LOW, (uint32_t)(avail_p & 0xFFFFFFFFu));
        hangar_mmio_write32(dev, VIRTIO_MMIO_QUEUE_AVAIL_HIGH, (uint32_t)(avail_p >> 32));
        hangar_mmio_write32(dev, VIRTIO_MMIO_QUEUE_USED_LOW, (uint32_t)(used_p & 0xFFFFFFFFu));
        hangar_mmio_write32(dev, VIRTIO_MMIO_QUEUE_USED_HIGH, (uint32_t)(used_p >> 32));
        hangar_mmio_write32(dev, VIRTIO_MMIO_QUEUE_READY, 1);
    } else {
        hangar_mmio_write32(dev, VIRTIO_MMIO_QUEUE_ALIGN, 4096);
        hangar_mmio_write32(dev, VIRTIO_MMIO_QUEUE_PFN, (uint32_t)(vq->mem_phys >> 12));
    }

    return 0;
}

void hangar_vring_free(struct hangar_vring *vq) {
    if (!vq->mem_virt) {
        return;
    }
#ifdef __QNXNTO__
    munmap(vq->mem_virt, vq->mem_size);
#else
    free(vq->mem_virt);
#endif
    vq->mem_virt = NULL;
}

int hangar_vring_alloc_desc(struct hangar_vring *vq) {
    if (vq->num_free == 0) {
        return -1;
    }
    uint16_t idx = vq->free_head;
    vq->free_head = vq->desc[idx].next;
    vq->num_free--;
    return (int)idx;
}

void hangar_vring_free_desc(struct hangar_vring *vq, uint16_t head) {
    uint16_t cur = head;
    while (1) {
        uint16_t next = vq->desc[cur].next;
        uint16_t flags = vq->desc[cur].flags;
        vq->desc[cur].flags = 0;
        vq->desc[cur].next = vq->free_head;
        vq->free_head = cur;
        vq->num_free++;
        if ((flags & VRING_DESC_F_NEXT) == 0) {
            break;
        }
        cur = next;
    }
}

void hangar_vring_submit(struct hangar_mmio_dev *dev, uint32_t queue_idx,
                         struct hangar_vring *vq, uint16_t head) {
    uint16_t avail_slot = vq->avail->idx % vq->num;
    vq->avail->ring[avail_slot] = head;
    hangar_mb();
    vq->avail->idx++;
    hangar_mb();
    hangar_mmio_write32(dev, VIRTIO_MMIO_QUEUE_NOTIFY, queue_idx);
}

int hangar_vring_poll_used(struct hangar_vring *vq, uint16_t *out_id, uint32_t *out_len) {
    hangar_mb();
    if (vq->last_used_idx == vq->used->idx) {
        return 0;
    }
    uint16_t slot = vq->last_used_idx % vq->num;
    if (out_id) {
        *out_id = (uint16_t)vq->used->ring[slot].id;
    }
    if (out_len) {
        *out_len = vq->used->ring[slot].len;
    }
    vq->last_used_idx++;
    return 1;
}
