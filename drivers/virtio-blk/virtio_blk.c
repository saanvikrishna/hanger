/*
 * HANGAR VirtIO-Blk MMIO Driver & QNX Resource Manager (/dev/vda)
 *
 * Discovers virtio-blk devices over virtio-MMIO (via kernel cmdline or QEMU
 * microvm MMIO slots) and exposes a QNX POSIX block device at /dev/vda.
 */

#include "../common/virtio_mmio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <unistd.h>

#ifdef __QNXNTO__
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#endif

#define VIRTIO_BLK_T_IN     0u
#define VIRTIO_BLK_T_OUT    1u
#define VIRTIO_BLK_T_FLUSH  4u

#define VIRTIO_BLK_S_OK     0u
#define VIRTIO_BLK_SECTOR_SIZE 512u

struct virtio_blk_req_hdr {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
} __attribute__((packed));

struct hangar_blk_device {
    struct hangar_mmio_dev mmio;
    struct hangar_vring vq;
    uint64_t capacity_sectors;
    uint32_t blk_size;
    void *dma_buf;
    uint64_t dma_phys;
    size_t dma_size;
    int faulted;
};

static int blk_xfer_chunk(struct hangar_blk_device *bdev, uint32_t type,
                          uint64_t sector, void *buf, uint32_t bytes) {
    if (bdev->faulted) {
        return -EIO;
    }
    if (bytes == 0 || bytes > 4096 || (bytes % VIRTIO_BLK_SECTOR_SIZE) != 0) {
        return -EINVAL;
    }

    uint8_t *base_v = (uint8_t *)bdev->dma_buf;
    uint64_t base_p = bdev->dma_phys;

    struct virtio_blk_req_hdr *hdr = (struct virtio_blk_req_hdr *)base_v;
    uint8_t *data_v = base_v + 4096;
    uint64_t data_p = base_p + 4096;
    uint8_t *status_v = base_v + sizeof(struct virtio_blk_req_hdr);
    uint64_t status_p = base_p + sizeof(struct virtio_blk_req_hdr);
#ifdef __QNXNTO__
    off64_t p2 = 0;
    if (mem_offset64(data_v, NOFD, 1, &p2, NULL) == 0) {
        data_p = (uint64_t)p2;
    }
#endif

    hdr->type = type;
    hdr->reserved = 0;
    hdr->sector = sector;
    *status_v = 0xff;

    if (type == VIRTIO_BLK_T_OUT) {
        memcpy(data_v, buf, bytes);
    }

    int d0 = hangar_vring_alloc_desc(&bdev->vq);
    int d1 = hangar_vring_alloc_desc(&bdev->vq);
    int d2 = hangar_vring_alloc_desc(&bdev->vq);
    if (d0 < 0 || d1 < 0 || d2 < 0) {
        if (d0 >= 0) hangar_vring_free_desc(&bdev->vq, (uint16_t)d0);
        if (d1 >= 0) hangar_vring_free_desc(&bdev->vq, (uint16_t)d1);
        if (d2 >= 0) hangar_vring_free_desc(&bdev->vq, (uint16_t)d2);
        return -EBUSY;
    }

    bdev->vq.desc[d0].addr = base_p;
    bdev->vq.desc[d0].len = sizeof(struct virtio_blk_req_hdr);
    bdev->vq.desc[d0].flags = VRING_DESC_F_NEXT;
    bdev->vq.desc[d0].next = (uint16_t)d1;

    bdev->vq.desc[d1].addr = data_p;
    bdev->vq.desc[d1].len = bytes;
    bdev->vq.desc[d1].flags = VRING_DESC_F_NEXT | (type == VIRTIO_BLK_T_IN ? VRING_DESC_F_WRITE : 0);
    bdev->vq.desc[d1].next = (uint16_t)d2;

    bdev->vq.desc[d2].addr = status_p;
    bdev->vq.desc[d2].len = 1;
    bdev->vq.desc[d2].flags = VRING_DESC_F_WRITE;
    bdev->vq.desc[d2].next = 0;

    hangar_vring_submit(&bdev->mmio, 0, &bdev->vq, (uint16_t)d0);

    uint16_t used_id = 0;
    uint32_t used_len = 0;
    int got = 0;
    if (bdev->mmio.irq_enabled) {
        for (int tries = 0; tries < 200; tries++) {
            if (hangar_vring_wait_used(&bdev->mmio, &bdev->vq, &used_id, &used_len, 5000000ULL)) {
                got = 1;
                break;
            }
        }
    }
    if (!got) {
        /* Reset device to immediately halt any in-flight DMA before retiring */
        hangar_mmio_write32(&bdev->mmio, VIRTIO_MMIO_STATUS, 0);
        bdev->faulted = 1;
        fprintf(stderr, "hangar-blk: request timeout sec=%llu bytes=%u (device reset & faulted)\n",
                (unsigned long long)sector, bytes);
        return -ETIMEDOUT;
    }

    uint8_t st = *status_v;
    hangar_vring_free_desc(&bdev->vq, (uint16_t)d0);

    if (st != VIRTIO_BLK_S_OK) {
        fprintf(stderr, "hangar-blk: chunk err st=0x%x got=%d sec=%llu bytes=%u\n",
                st, got, (unsigned long long)sector, bytes);
        return -EIO;
    }
    if (type == VIRTIO_BLK_T_IN) {
        memcpy(buf, data_v, bytes);
    }
    return 0;
}

static int blk_xfer_sector(struct hangar_blk_device *bdev, uint32_t type,
                           uint64_t sector, void *buf, uint32_t bytes) {
    if (bytes == 0 || (bytes % VIRTIO_BLK_SECTOR_SIZE) != 0) {
        return -EINVAL;
    }
    uint8_t *p = (uint8_t *)buf;
    uint32_t rem = bytes;
    uint64_t cur_sec = sector;
    while (rem > 0) {
        uint32_t chunk = (rem > 4096u) ? 4096u : rem;
        int rc = blk_xfer_chunk(bdev, type, cur_sec, p, chunk);
        if (rc != 0) {
            return rc;
        }
        p += chunk;
        rem -= chunk;
        cur_sec += chunk / VIRTIO_BLK_SECTOR_SIZE;
    }
    return 0;
}

static int blk_init_device(struct hangar_blk_device *bdev, uint64_t base, uint64_t size, uint32_t irq) {
    memset(bdev, 0, sizeof(*bdev));
    if (hangar_mmio_open(&bdev->mmio, base, size, irq) != 0) {
        return -1;
    }
    if (bdev->mmio.device_id != VIRTIO_DEV_BLK) {
        hangar_mmio_close(&bdev->mmio);
        return -1;
    }
    if (hangar_mmio_reset_and_init(&bdev->mmio, 0) != 0) {
        hangar_mmio_close(&bdev->mmio);
        return -1;
    }
    if (hangar_vring_init(&bdev->mmio, 0, &bdev->vq, 64) != 0) {
        hangar_mmio_close(&bdev->mmio);
        return -1;
    }

    uint32_t cap_lo = hangar_mmio_read32(&bdev->mmio, VIRTIO_MMIO_CONFIG + 0);
    uint32_t cap_hi = hangar_mmio_read32(&bdev->mmio, VIRTIO_MMIO_CONFIG + 4);
    bdev->capacity_sectors = ((uint64_t)cap_hi << 32) | cap_lo;
    bdev->blk_size = VIRTIO_BLK_SECTOR_SIZE;

    bdev->dma_size = 262144;
#ifdef __QNXNTO__
    bdev->dma_buf = mmap(NULL, bdev->dma_size, PROT_READ | PROT_WRITE | PROT_NOCACHE,
                         MAP_PHYS | MAP_ANON | MAP_PRIVATE, NOFD, 0);
    if (bdev->dma_buf == MAP_FAILED) {
        return -1;
    }
    off64_t phys = 0;
    mem_offset64(bdev->dma_buf, NOFD, 1, &phys, NULL);
    bdev->dma_phys = (uint64_t)phys;
#else
    if (posix_memalign(&bdev->dma_buf, 4096, bdev->dma_size) != 0) {
        return -1;
    }
    bdev->dma_phys = (uint64_t)(uintptr_t)bdev->dma_buf;
#endif

    if (hangar_mmio_attach_irq(&bdev->mmio) != 0) {
        fprintf(stderr, "hangar-blk: error: IRQ attach failed for irq=%u; refusing to poll\n", irq);
        hangar_mmio_close(&bdev->mmio);
        return -1;
    }
    hangar_mmio_driver_ok(&bdev->mmio);
    return 0;
}

#ifdef __QNXNTO__
static struct hangar_blk_device g_bdev;

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;

    size_t nbytes = msg->i.nbytes;
    off_t offset = ocb->offset;
    int is_pread = ((msg->i.xtype & _IO_XTYPE_MASK) == _IO_XTYPE_OFFSET);
    if (is_pread) {
        offset = ((struct _xtype_offset *)(msg + 1))->offset;
    }
    uint64_t disk_bytes = g_bdev.capacity_sectors * VIRTIO_BLK_SECTOR_SIZE;
    if ((uint64_t)offset >= disk_bytes) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return EOK;
    }
    if ((uint64_t)offset + nbytes > disk_bytes) {
        nbytes = (size_t)(disk_bytes - (uint64_t)offset);
    }

    uint64_t start_sec = (uint64_t)offset / VIRTIO_BLK_SECTOR_SIZE;
    size_t sec_off = (size_t)((uint64_t)offset % VIRTIO_BLK_SECTOR_SIZE);
    size_t sectors = (sec_off + nbytes + VIRTIO_BLK_SECTOR_SIZE - 1) / VIRTIO_BLK_SECTOR_SIZE;
    size_t xfer_bytes = sectors * VIRTIO_BLK_SECTOR_SIZE;

    uint8_t *tmp = malloc(xfer_bytes);
    if (!tmp) return ENOMEM;

    int rc = blk_xfer_sector(&g_bdev, VIRTIO_BLK_T_IN, start_sec, tmp, (uint32_t)xfer_bytes);
    if (rc != 0) {
        free(tmp);
        return -rc;
    }

    MsgReply(ctp->rcvid, (int)nbytes, tmp + sec_off, nbytes);
    free(tmp);
    if (!is_pread) {
        ocb->offset += (off_t)nbytes;
    }
    return _RESMGR_NOREPLY;
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;

    size_t nbytes = msg->i.nbytes;
    off_t offset = ocb->offset;
    int is_pwrite = ((msg->i.xtype & _IO_XTYPE_MASK) == _IO_XTYPE_OFFSET);
    size_t hdr_sz = sizeof(msg->i);
    if (is_pwrite) {
        offset = ((struct _xtype_offset *)(msg + 1))->offset;
        hdr_sz += sizeof(struct _xtype_offset);
    }
    if ((offset % VIRTIO_BLK_SECTOR_SIZE) != 0 || (nbytes % VIRTIO_BLK_SECTOR_SIZE) != 0) {
        fprintf(stderr, "hangar-blk: write EINVAL off=%lld nbytes=%zu\n", (long long)offset, nbytes);
        return EINVAL;
    }

    uint8_t *tmp = malloc(nbytes);
    if (!tmp) return ENOMEM;
    resmgr_msgread(ctp, tmp, nbytes, hdr_sz);

    int rc = blk_xfer_sector(&g_bdev, VIRTIO_BLK_T_OUT,
                             (uint64_t)offset / VIRTIO_BLK_SECTOR_SIZE,
                             tmp, (uint32_t)nbytes);
    free(tmp);
    if (rc != 0) {
        fprintf(stderr, "hangar-blk: write xfer rc=%d off=%lld nbytes=%zu\n", rc, (long long)offset, nbytes);
        return -rc;
    }

    if (!is_pwrite) {
        ocb->offset += (off_t)nbytes;
    }
    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    return EOK;
}

static int io_sync(resmgr_context_t *ctp, io_sync_t *msg, RESMGR_OCB_T *ocb) {
    (void)ctp;
    (void)msg;
    (void)ocb;
    return EOK;
}

int main(int argc, char **argv) {
    struct hangar_mmio_slot slots[24];
    int nslots = 0;

    for (int i = 1; i < argc; i++) {
        nslots += hangar_parse_mmio_cmdline(argv[i], slots + nslots, 8 - nslots);
    }
    if (nslots == 0) {
        nslots = hangar_discover_mmio_slots(slots, 24, NULL, 0);
    }

    int found = 0;
    for (int i = 0; i < nslots; i++) {
        if (blk_init_device(&g_bdev, slots[i].base, slots[i].size, slots[i].irq) == 0) {
            printf("hangar-blk: attached virtio-blk @ 0x%llx (%llu sectors, irq=%u, irq_enabled=%d)\n",
                   (unsigned long long)slots[i].base,
                   (unsigned long long)g_bdev.capacity_sectors,
                   slots[i].irq, g_bdev.mmio.irq_enabled);
            found = 1;
            break;
        }
    }
    if (!found) {
        fprintf(stderr, "hangar-blk: no virtio-blk MMIO device found\n");
        return 1;
    }

    dispatch_t *dpp = dispatch_create();
    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    iofunc_attr_t attr;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.write = io_write;
    io_funcs.sync = io_sync;

    iofunc_attr_init(&attr, S_IFREG | 0666, NULL, NULL);
    static iofunc_mount_t blk_mount;
    memset(&blk_mount, 0, sizeof(blk_mount));
    blk_mount.blocksize = VIRTIO_BLK_SECTOR_SIZE;
    attr.mount = &blk_mount;
    attr.nbytes = (off_t)(g_bdev.capacity_sectors * VIRTIO_BLK_SECTOR_SIZE);

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 65536;

    if (resmgr_attach(dpp, &rattr, "/dev/vda", _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr) < 0) {
        perror("resmgr_attach /dev/vda");
        return 1;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    while (1) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            break;
        }
        dispatch_handler(ctp);
    }
    return 0;
}
#endif
