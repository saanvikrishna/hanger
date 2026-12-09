#include "../drivers/common/virtio_mmio.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t fake_mmio[4096];

static void write_reg32(uint32_t off, uint32_t val) {
    memcpy(fake_mmio + off, &val, sizeof(val));
}

static uint32_t read_reg32(uint32_t off) {
    uint32_t val = 0;
    memcpy(&val, fake_mmio + off, sizeof(val));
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
    memset(fake_mmio, 0, sizeof(fake_mmio));
    write_reg32(VIRTIO_MMIO_MAGIC_VALUE, VIRTIO_MMIO_MAGIC);
    write_reg32(VIRTIO_MMIO_VERSION, 2);
    write_reg32(VIRTIO_MMIO_DEVICE_ID, VIRTIO_DEV_BLK);
    write_reg32(VIRTIO_MMIO_VENDOR_ID, 0x554d4551u);
    write_reg32(VIRTIO_MMIO_DEVICE_FEATURES, 0x1);
    write_reg32(VIRTIO_MMIO_QUEUE_NUM_MAX, 64);

    struct hangar_mmio_dev dev;
    assert(hangar_mmio_open(&dev, (uint64_t)(uintptr_t)fake_mmio, sizeof(fake_mmio), 5) == 0);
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
    memset(fake_mmio, 0, sizeof(fake_mmio));
    write_reg32(VIRTIO_MMIO_MAGIC_VALUE, VIRTIO_MMIO_MAGIC);
    write_reg32(VIRTIO_MMIO_VERSION, 2);
    write_reg32(VIRTIO_MMIO_DEVICE_ID, VIRTIO_DEV_NET);
    write_reg32(VIRTIO_MMIO_VENDOR_ID, 0x554d4551u);
    write_reg32(VIRTIO_MMIO_QUEUE_NUM_MAX, 64);

    uint8_t expected_mac[6] = {0x02, 0x48, 0x41, 0x4e, 0x47, 0x01};
    memcpy(fake_mmio + VIRTIO_MMIO_CONFIG, expected_mac, 6);

    struct hangar_mmio_dev dev;
    assert(hangar_mmio_open(&dev, (uint64_t)(uintptr_t)fake_mmio, sizeof(fake_mmio), 6) == 0);
    assert(dev.device_id == VIRTIO_DEV_NET);

    struct hangar_vring rx_vq, tx_vq;
    assert(hangar_vring_init(&dev, 0, &rx_vq, 32) == 0);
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

int main(void) {
    test_cmdline_discovery();
    test_mmio_and_vring();
    test_net_config_and_queues();
    printf("ALL VIRTIO TESTS PASSED (3/3)\n");
    return 0;
}
