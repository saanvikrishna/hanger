#ifndef HANGAR_VIRTIO_MMIO_H
#define HANGAR_VIRTIO_MMIO_H

#include <stdint.h>
#include <stddef.h>

/* VirtIO-MMIO Register Offsets (VirtIO 1.2 Spec Section 4.2.2) */
#define VIRTIO_MMIO_MAGIC_VALUE         0x000
#define VIRTIO_MMIO_VERSION             0x004
#define VIRTIO_MMIO_DEVICE_ID           0x008
#define VIRTIO_MMIO_VENDOR_ID           0x00c
#define VIRTIO_MMIO_DEVICE_FEATURES     0x010
#define VIRTIO_MMIO_DEVICE_FEATURES_SEL 0x014
#define VIRTIO_MMIO_DRIVER_FEATURES     0x020
#define VIRTIO_MMIO_DRIVER_FEATURES_SEL 0x024
#define VIRTIO_MMIO_GUEST_PAGE_SIZE     0x028 /* v1 only */
#define VIRTIO_MMIO_QUEUE_SEL           0x030
#define VIRTIO_MMIO_QUEUE_NUM_MAX       0x034
#define VIRTIO_MMIO_QUEUE_NUM           0x038
#define VIRTIO_MMIO_QUEUE_ALIGN         0x03c /* v1 only */
#define VIRTIO_MMIO_QUEUE_PFN           0x040 /* v1 only */
#define VIRTIO_MMIO_QUEUE_READY         0x044 /* v2 only */
#define VIRTIO_MMIO_QUEUE_NOTIFY        0x050
#define VIRTIO_MMIO_INTERRUPT_STATUS    0x060
#define VIRTIO_MMIO_INTERRUPT_ACK       0x064
#define VIRTIO_MMIO_STATUS              0x070
#define VIRTIO_MMIO_QUEUE_DESC_LOW      0x080 /* v2 only */
#define VIRTIO_MMIO_QUEUE_DESC_HIGH     0x084
#define VIRTIO_MMIO_QUEUE_AVAIL_LOW     0x090
#define VIRTIO_MMIO_QUEUE_AVAIL_HIGH    0x094
#define VIRTIO_MMIO_QUEUE_USED_LOW      0x0a0
#define VIRTIO_MMIO_QUEUE_USED_HIGH     0x0a4
#define VIRTIO_MMIO_CONFIG_GENERATION   0x0fc
#define VIRTIO_MMIO_CONFIG              0x100

#define VIRTIO_MMIO_MAGIC               0x74726976u /* "virt" */

/* VirtIO Device IDs */
#define VIRTIO_DEV_NET                  1u
#define VIRTIO_DEV_BLK                  2u
#define VIRTIO_DEV_CONSOLE              3u
#define VIRTIO_DEV_VSOCK                19u

/* Device Status Bits */
#define VIRTIO_STATUS_ACKNOWLEDGE       1u
#define VIRTIO_STATUS_DRIVER            2u
#define VIRTIO_STATUS_DRIVER_OK         4u
#define VIRTIO_STATUS_FEATURES_OK       8u
#define VIRTIO_STATUS_NEEDS_RESET       64u
#define VIRTIO_STATUS_FAILED            128u
#define VIRTIO_F_VERSION_1              (1ULL << 32)

/* Virtqueue Descriptor Flags */
#define VRING_DESC_F_NEXT               1u
#define VRING_DESC_F_WRITE              2u
#define VRING_DESC_F_INDIRECT           4u

struct vring_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} __attribute__((packed));

struct vring_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[];
} __attribute__((packed));

struct vring_used_elem {
    uint32_t id;
    uint32_t len;
} __attribute__((packed));

struct vring_used {
    uint16_t flags;
    uint16_t idx;
    struct vring_used_elem ring[];
} __attribute__((packed));

struct hangar_vring {
    uint16_t num;
    uint16_t free_head;
    uint16_t num_free;
    uint16_t last_used_idx;
    struct vring_desc *desc;
    struct vring_avail *avail;
    struct vring_used *used;
    void *mem_virt;
    uint64_t mem_phys;
    size_t mem_size;
};

struct hangar_mmio_dev {
    uint64_t phys_base;
    uint64_t size;
    uint32_t irq;
    volatile uint8_t *mmio;
    uint32_t version;
    uint32_t device_id;
    uint32_t vendor_id;
    int chid;
    int coid;
    int intr_id;
    int irq_enabled;
    uint64_t features;      /* negotiated feature bits */
};

struct hangar_mmio_slot {
    uint64_t base;
    uint64_t size;
    uint32_t irq;
};

/* Parse "virtio_mmio.device=<size>@<base>:<irq>" tokens from cmdline */
int hangar_parse_mmio_cmdline(const char *cmdline, struct hangar_mmio_slot *slots, int max_slots);

/* Boot-info block patched into /proc/boot/bootinfo.dat by the PVH shim.
 * The 8-byte signature is never stored contiguously in driver binaries (it is
 * assembled at run time), so the shim's scan can only match bootinfo.dat; the
 * shim additionally requires version == HANGAR_BOOT_INFO_TEMPLATE. */
#define HANGAR_BOOT_INFO_TEMPLATE 0x31494248u /* "HBI1": unpatched template */
#define HANGAR_BOOT_INFO_PATCHED  1u

/* Discover slots from the PVH boot-info cmdline, or QEMU microvm defaults */
int hangar_discover_mmio_slots(struct hangar_mmio_slot *slots, int max_slots,
                               char *out_id, size_t out_id_sz);

/* Map and validate a virtio-MMIO device */
int hangar_mmio_open(struct hangar_mmio_dev *dev, uint64_t phys_base, uint64_t size, uint32_t irq);
void hangar_mmio_close(struct hangar_mmio_dev *dev);   /* unmap only; never touches device state */
void hangar_mmio_reset(struct hangar_mmio_dev *dev);   /* STATUS=0 and wait for it to read back 0 */

/* Register accessors */
uint32_t hangar_mmio_read32(const struct hangar_mmio_dev *dev, uint32_t offset);
void hangar_mmio_write32(const struct hangar_mmio_dev *dev, uint32_t offset, uint32_t val);
uint8_t hangar_mmio_read8(const struct hangar_mmio_dev *dev, uint32_t offset);

/* Device lifecycle & feature negotiation (negotiated bits stored in dev->features) */
int hangar_mmio_reset_and_init(struct hangar_mmio_dev *dev, uint64_t requested_features);
void hangar_mmio_driver_ok(struct hangar_mmio_dev *dev);

/* Split virtqueue setup & descriptor management */
int hangar_vring_init(struct hangar_mmio_dev *dev, uint32_t queue_idx,
                      struct hangar_vring *vq, uint16_t max_num);
void hangar_vring_free(struct hangar_vring *vq);

int hangar_vring_alloc_desc(struct hangar_vring *vq);
void hangar_vring_free_desc(struct hangar_vring *vq, uint16_t head);
void hangar_vring_submit(struct hangar_mmio_dev *dev, uint32_t queue_idx,
                         struct hangar_vring *vq, uint16_t head);
int hangar_vring_poll_used(struct hangar_vring *vq, uint16_t *out_id, uint32_t *out_len);
int hangar_mmio_attach_irq(struct hangar_mmio_dev *dev);
void hangar_mmio_wake(struct hangar_mmio_dev *dev);   /* wake a thread blocked in hangar_vring_wait_used */
int hangar_vring_wait_used(struct hangar_mmio_dev *dev, struct hangar_vring *vq,
                         uint16_t *out_id, uint32_t *out_len, uint64_t timeout_ns);

#endif /* HANGAR_VIRTIO_MMIO_H */
