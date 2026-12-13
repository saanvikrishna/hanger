#include "../drivers/common/virtio_mmio.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t regs[4096];

static void write_reg32(uint32_t off, uint32_t val) {
    memcpy(regs + off, &val, sizeof(val));
}

static uint32_t read_reg32(uint32_t off) {
    uint32_t val = 0;
    memcpy(&val, regs + off, sizeof(val));
    return val;
}

static void test_cmdline_discovery(void) {
    const char *cmd =
        "console=ttyS0 hangar.id=ecu-007 "
        "virtio_mmio.device=4K@0xd0000000:5 "
        "virtio_mmio.device=4K@0xd0001000:6";

    struct hangar_mmio_slot slots[4];
    int n = hangar_parse_mmio_cmdline(cmd, slots, 4);
    assert(n == 2);
    assert(slots[0].base == 0xd0000000ULL && slots[0].size == 4096ULL && slots[0].irq == 5);
    assert(slots[1].base == 0xd0001000ULL && slots[1].size == 4096ULL && slots[1].irq == 6);
    printf("PASS: test_cmdline_discovery (2/2 slots parsed)\n");
}

static void test_mmio_and_vring(void) {
    memset(regs, 0, sizeof(regs));
    write_reg32(VIRTIO_MMIO_MAGIC_VALUE, VIRTIO_MMIO_MAGIC);
    write_reg32(VIRTIO_MMIO_VERSION, 2);
    write_reg32(VIRTIO_MMIO_DEVICE_ID, VIRTIO_DEV_BLK);
    write_reg32(VIRTIO_MMIO_VENDOR_ID, 0x554d4551u);
    write_reg32(VIRTIO_MMIO_DEVICE_FEATURES, 0x1);
    write_reg32(VIRTIO_MMIO_QUEUE_NUM_MAX, 64);

    struct hangar_mmio_dev dev;
    assert(hangar_mmio_open(&dev, (uint64_t)(uintptr_t)regs, sizeof(regs), 5) == 0);
    assert(dev.version == 2);
    assert(dev.device_id == VIRTIO_DEV_BLK);

    write_reg32(VIRTIO_MMIO_STATUS, VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_FEATURES_OK);
    hangar_mmio_driver_ok(&dev);
    assert((read_reg32(VIRTIO_MMIO_STATUS) & VIRTIO_STATUS_DRIVER_OK) != 0);

    struct hangar_vring vq;
    assert(hangar_vring_init(&dev, 0, &vq, 16) == 0);
    assert(vq.num == 16);
    assert(vq.num_free == 16);

    int d0 = hangar_vring_alloc_desc(&vq);
    int d1 = hangar_vring_alloc_desc(&vq);
    int d2 = hangar_vring_alloc_desc(&vq);
    assert(d0 >= 0 && d1 >= 0 && d2 >= 0);
    assert(vq.num_free == 13);

    vq.desc[d0].flags = VRING_DESC_F_NEXT;
    vq.desc[d0].next = (uint16_t)d1;
    vq.desc[d1].flags = VRING_DESC_F_NEXT | VRING_DESC_F_WRITE;
    vq.desc[d1].next = (uint16_t)d2;
    vq.desc[d2].flags = VRING_DESC_F_WRITE;

    hangar_vring_submit(&dev, 0, &vq, (uint16_t)d0);
    assert(vq.avail->idx == 1);
    assert(vq.avail->ring[0] == (uint16_t)d0);

    vq.used->ring[0].id = (uint32_t)d0;
    vq.used->ring[0].len = 513;
    vq.used->idx = 1;

    uint16_t out_id = 0;
    uint32_t out_len = 0;
    assert(hangar_vring_poll_used(&vq, &out_id, &out_len) == 1);
    assert(out_id == (uint16_t)d0);
    assert(out_len == 513);

    hangar_vring_free_desc(&vq, out_id);
    assert(vq.num_free == 16);

    hangar_vring_free(&vq);
    hangar_mmio_close(&dev);
    printf("PASS: test_mmio_and_vring (3-desc blk chain + used ring cycle)\n");
}

static void test_net_config_and_queues(void) {
    memset(regs, 0, sizeof(regs));
    write_reg32(VIRTIO_MMIO_MAGIC_VALUE, VIRTIO_MMIO_MAGIC);
    write_reg32(VIRTIO_MMIO_VERSION, 2);
    write_reg32(VIRTIO_MMIO_DEVICE_ID, VIRTIO_DEV_NET);
    write_reg32(VIRTIO_MMIO_VENDOR_ID, 0x554d4551u);
    write_reg32(VIRTIO_MMIO_QUEUE_NUM_MAX, 64);

    uint8_t expected_mac[6] = {0x02, 0x48, 0x41, 0x4e, 0x47, 0x01};
    memcpy(regs + VIRTIO_MMIO_CONFIG, expected_mac, 6);

    struct hangar_mmio_dev dev;
    assert(hangar_mmio_open(&dev, (uint64_t)(uintptr_t)regs, sizeof(regs), 6) == 0);
    assert(dev.device_id == VIRTIO_DEV_NET);

    struct hangar_vring rx_vq, tx_vq;
    assert(hangar_vring_init(&dev, 0, &rx_vq, 32) == 0);
    write_reg32(VIRTIO_MMIO_QUEUE_READY, 0); /* register model: QUEUE_READY is per queue on a real device */
    assert(hangar_vring_init(&dev, 1, &tx_vq, 32) == 0);

    uint8_t mac[6];
    for (int i = 0; i < 6; i++) {
        mac[i] = hangar_mmio_read8(&dev, VIRTIO_MMIO_CONFIG + (uint32_t)i);
    }
    assert(memcmp(mac, expected_mac, 6) == 0);

    hangar_vring_free(&rx_vq);
    hangar_vring_free(&tx_vq);
    hangar_mmio_close(&dev);
    printf("PASS: test_net_config_and_queues (MAC + RX/TX queues)\n");
}

static void setup_dev(struct hangar_mmio_dev *dev, uint32_t feat_lo, uint32_t feat_hi) {
    memset(regs, 0, sizeof(regs));
    write_reg32(VIRTIO_MMIO_MAGIC_VALUE, VIRTIO_MMIO_MAGIC);
    write_reg32(VIRTIO_MMIO_VERSION, 2);
    write_reg32(VIRTIO_MMIO_DEVICE_ID, VIRTIO_DEV_BLK);
    write_reg32(VIRTIO_MMIO_QUEUE_NUM_MAX, 8);
    assert(hangar_mmio_open(dev, (uint64_t)(uintptr_t)regs, sizeof(regs), 5) == 0);
    /* Register model: DEVICE_FEATURES shows the last selected word. */
    write_reg32(VIRTIO_MMIO_DEVICE_FEATURES, feat_hi); /* last SEL written is 1 */
    (void)feat_lo;
}

static void test_feature_negotiation(void) {
    struct hangar_mmio_dev dev;

    /* v2 device without VIRTIO_F_VERSION_1 must be rejected and marked FAILED. */
    setup_dev(&dev, 0, 0);
    assert(hangar_mmio_reset_and_init(&dev, 0) == -1);
    assert(read_reg32(VIRTIO_MMIO_STATUS) == VIRTIO_STATUS_FAILED);
    hangar_mmio_close(&dev);

    /* v2 device offering VERSION_1: accepted, FEATURES_OK set, VERSION_1 negotiated,
     * and the driver's feature write is the intersection of offer and request. */
    setup_dev(&dev, 0, 1u); /* hi word bit 0 == feature bit 32 == VERSION_1 */
    assert(hangar_mmio_reset_and_init(&dev, (1ULL << 9)) == 0);
    assert((dev.features & VIRTIO_F_VERSION_1) != 0);
    assert((read_reg32(VIRTIO_MMIO_STATUS) & VIRTIO_STATUS_FEATURES_OK) != 0);
    assert(read_reg32(VIRTIO_MMIO_DRIVER_FEATURES) == 1u); /* hi word written last */
    hangar_mmio_close(&dev);
    printf("PASS: test_feature_negotiation (VERSION_1 required on v2, offer & request intersected)\n");
}

static void test_queue_live_refused(void) {
    struct hangar_mmio_dev dev;
    setup_dev(&dev, 0, 1u);
    struct hangar_vring vq;
    write_reg32(VIRTIO_MMIO_QUEUE_READY, 1); /* queue already live */
    assert(hangar_vring_init(&dev, 0, &vq, 8) == -1);
    write_reg32(VIRTIO_MMIO_QUEUE_READY, 0);
    assert(hangar_vring_init(&dev, 0, &vq, 64) == 0);
    assert(vq.num == 8); /* clamped to QUEUE_NUM_MAX */
    assert(read_reg32(VIRTIO_MMIO_QUEUE_NUM) == 8);
    hangar_vring_free(&vq);
    hangar_mmio_close(&dev);
    printf("PASS: test_queue_live_refused (live queue not reconfigured, size clamped)\n");
}

static void test_ring_wrap_and_exhaustion(void) {
    struct hangar_mmio_dev dev;
    setup_dev(&dev, 0, 1u);
    struct hangar_vring vq;
    assert(hangar_vring_init(&dev, 0, &vq, 8) == 0);

    /* Exhaust the descriptor table, then confirm allocation fails cleanly. */
    int d[8];
    for (int i = 0; i < 8; i++) {
        d[i] = hangar_vring_alloc_desc(&vq);
        assert(d[i] >= 0);
    }
    assert(hangar_vring_alloc_desc(&vq) == -1);
    for (int i = 0; i < 8; i++) {
        vq.desc[d[i]].flags = 0;
        hangar_vring_free_desc(&vq, (uint16_t)d[i]);
    }
    assert(vq.num_free == 8);

    /* Drive avail/used indices across the 16-bit wrap boundary. */
    vq.avail->idx = 65534;
    vq.used->idx = 65534;
    vq.last_used_idx = 65534;
    for (int i = 0; i < 4; i++) {
        int h = hangar_vring_alloc_desc(&vq);
        assert(h >= 0);
        vq.desc[h].flags = 0;
        hangar_vring_submit(&dev, 0, &vq, (uint16_t)h);
        uint16_t slot = (uint16_t)(vq.used->idx % vq.num);
        vq.used->ring[slot].id = (uint32_t)h;
        vq.used->ring[slot].len = 100u + (uint32_t)i;
        vq.used->idx++;
        uint16_t id; uint32_t len;
        assert(hangar_vring_poll_used(&vq, &id, &len) == 1);
        assert(id == (uint16_t)h && len == 100u + (uint32_t)i);
        assert(hangar_vring_poll_used(&vq, &id, &len) == 0);
        hangar_vring_free_desc(&vq, id);
    }
    assert(vq.avail->idx == 2 && vq.last_used_idx == 2); /* wrapped */
    assert(vq.num_free == 8);

    hangar_vring_free(&vq);
    hangar_mmio_close(&dev);
    printf("PASS: test_ring_wrap_and_exhaustion (16-bit index wrap, full ring)\n");
}

static void test_reject_bad_device(void) {
    struct hangar_mmio_dev dev;
    memset(regs, 0, sizeof(regs));
    write_reg32(VIRTIO_MMIO_MAGIC_VALUE, 0x12345678u);
    assert(hangar_mmio_open(&dev, (uint64_t)(uintptr_t)regs, sizeof(regs), 5) == -1);
    write_reg32(VIRTIO_MMIO_MAGIC_VALUE, VIRTIO_MMIO_MAGIC);
    write_reg32(VIRTIO_MMIO_VERSION, 2);
    write_reg32(VIRTIO_MMIO_DEVICE_ID, 0); /* empty slot */
    assert(hangar_mmio_open(&dev, (uint64_t)(uintptr_t)regs, sizeof(regs), 5) == -1);
    write_reg32(VIRTIO_MMIO_DEVICE_ID, VIRTIO_DEV_NET);
    write_reg32(VIRTIO_MMIO_VERSION, 7); /* unknown transport version */
    assert(hangar_mmio_open(&dev, (uint64_t)(uintptr_t)regs, sizeof(regs), 5) == -1);
    printf("PASS: test_reject_bad_device (bad magic, empty slot, unknown version)\n");
}

int main(void) {
    test_cmdline_discovery();
    test_mmio_and_vring();
    test_net_config_and_queues();
    test_feature_negotiation();
    test_queue_live_refused();
    test_ring_wrap_and_exhaustion();
    test_reject_bad_device();
    printf("ALL VIRTIO TESTS PASSED (7/7)\n");
    return 0;
}
