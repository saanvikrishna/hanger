/*
 * HANGAR VirtIO-Blk MMIO Driver & QNX Resource Manager (/dev/vda)
 *
 * Discovers virtio-blk devices over virtio-MMIO (via the PVH boot-info
 * cmdline or the QEMU microvm MMIO slots), drives the request virtqueue with
 * interrupt-driven completion, and exposes a POSIX block device at /dev/vda
 * that QNX's io-blk stack mounts through devb-loopback.
 *
 * Reliability properties:
 *   - every request is validated against the device capacity;
 *   - a request that does not complete is recovered by a full device reset
 *     and virtqueue re-initialisation (the driver stays in service);
 *   - fsync()/sync is durable: VIRTIO_BLK_F_FLUSH is negotiated and a flush
 *     request is issued;
 *   - read-only devices (VIRTIO_BLK_F_RO) reject writes with EROFS.
 */

#include "../common/virtio_mmio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>

#ifdef __QNXNTO__
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#endif

#define VIRTIO_BLK_T_IN     0u
#define VIRTIO_BLK_T_OUT    1u
#define VIRTIO_BLK_T_FLUSH  4u

#define VIRTIO_BLK_F_RO     (1ULL << 5)
#define VIRTIO_BLK_F_FLUSH  (1ULL << 9)

#define VIRTIO_BLK_S_OK     0u
#define VIRTIO_BLK_SECTOR_SIZE 512u

#define BLK_CHUNK_MAX       4096u          /* bytes per virtio request */
#define BLK_MSG_MAX         (1024u * 1024u) /* bytes per read/write message */
#define BLK_WAIT_SLICE_NS   100000000ULL   /* 100 ms per wait */
#define BLK_WAIT_SLICES     300            /* 30 s before recovery */

struct virtio_blk_req_hdr {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
} __attribute__((packed));

struct hangar_blk_device {
    struct hangar_mmio_dev mmio;
    struct hangar_vring vq;
    uint64_t capacity_sectors;
    void *dma_buf;
    uint64_t dma_phys;      /* header + status page */
    uint64_t data_phys;     /* data page (looked up separately: pages need not be contiguous) */
    size_t dma_size;
    unsigned recoveries;
};

static uint64_t blk_read_capacity(struct hangar_blk_device *bdev) {
    /* 64-bit config field: re-read until the config generation is stable. */
    uint32_t gen, lo, hi;
    do {
        gen = hangar_mmio_read32(&bdev->mmio, VIRTIO_MMIO_CONFIG_GENERATION);
        lo = hangar_mmio_read32(&bdev->mmio, VIRTIO_MMIO_CONFIG + 0);
        hi = hangar_mmio_read32(&bdev->mmio, VIRTIO_MMIO_CONFIG + 4);
    } while (bdev->mmio.version >= 2 &&
             gen != hangar_mmio_read32(&bdev->mmio, VIRTIO_MMIO_CONFIG_GENERATION));
    return ((uint64_t)hi << 32) | lo;
}

/* Negotiate features and bring up request queue 0. */
static int blk_setup_queue(struct hangar_blk_device *bdev) {
    if (hangar_mmio_reset_and_init(&bdev->mmio, VIRTIO_BLK_F_FLUSH | VIRTIO_BLK_F_RO) != 0) {
        return -1;
    }
    if (hangar_vring_init(&bdev->mmio, 0, &bdev->vq, 64) != 0) {
        hangar_mmio_write32(&bdev->mmio, VIRTIO_MMIO_STATUS, VIRTIO_STATUS_FAILED);
        return -1;
    }
    return 0;
}

/*
 * Recover from a request that never completed: reset the device (which
 * guarantees it no longer touches the rings or the DMA buffer), rebuild the
 * virtqueue and resume. The IRQ attachment is kept.
 */
static int blk_recover(struct hangar_blk_device *bdev) {
    hangar_mmio_reset(&bdev->mmio);
    hangar_vring_free(&bdev->vq);
    if (blk_setup_queue(bdev) != 0) {
        return -1;
    }
    hangar_mmio_driver_ok(&bdev->mmio);
    bdev->recoveries++;
    fprintf(stderr, "hangar-blk: device reset and virtqueue re-initialised (recovery #%u)\n",
            bdev->recoveries);
    return 0;
}

/* One virtio-blk request: header, optional data, status. */
static int blk_request(struct hangar_blk_device *bdev, uint32_t type,
                       uint64_t sector, void *buf, uint32_t bytes) {
    if (bytes > BLK_CHUNK_MAX || (bytes % VIRTIO_BLK_SECTOR_SIZE) != 0) {
        return -EINVAL;
    }
    if (type != VIRTIO_BLK_T_FLUSH) {
        if (bytes == 0 || sector + bytes / VIRTIO_BLK_SECTOR_SIZE > bdev->capacity_sectors) {
            return -EINVAL;
        }
    }

    /* DMA layout: [0] header, [16] status byte, [4096..8191] data */
    uint8_t *base_v = (uint8_t *)bdev->dma_buf;
    uint64_t base_p = bdev->dma_phys;
    struct virtio_blk_req_hdr *hdr = (struct virtio_blk_req_hdr *)base_v;
    volatile uint8_t *status_v = base_v + sizeof(struct virtio_blk_req_hdr);
    uint64_t status_p = base_p + sizeof(struct virtio_blk_req_hdr);
    uint8_t *data_v = base_v + 4096;
    uint64_t data_p = bdev->data_phys;

    hdr->type = type;
    hdr->reserved = 0;
    hdr->sector = (type == VIRTIO_BLK_T_FLUSH) ? 0 : sector;
    *status_v = 0xff;
    if (type == VIRTIO_BLK_T_OUT) {
        memcpy(data_v, buf, bytes);
    }

    int ndesc = (bytes > 0) ? 3 : 2;
    int d[3] = {-1, -1, -1};
    for (int i = 0; i < ndesc; i++) {
        d[i] = hangar_vring_alloc_desc(&bdev->vq);
        if (d[i] < 0) {
            for (int j = 0; j < i; j++) {
                bdev->vq.desc[d[j]].flags = 0;
                hangar_vring_free_desc(&bdev->vq, (uint16_t)d[j]);
            }
            return -EBUSY;
        }
    }

    int k = 0;
    bdev->vq.desc[d[k]].addr = base_p;
    bdev->vq.desc[d[k]].len = sizeof(struct virtio_blk_req_hdr);
    bdev->vq.desc[d[k]].flags = VRING_DESC_F_NEXT;
    bdev->vq.desc[d[k]].next = (uint16_t)d[k + 1];
    k++;
    if (bytes > 0) {
        bdev->vq.desc[d[k]].addr = data_p;
        bdev->vq.desc[d[k]].len = bytes;
        bdev->vq.desc[d[k]].flags = VRING_DESC_F_NEXT |
                                    (type == VIRTIO_BLK_T_IN ? VRING_DESC_F_WRITE : 0);
        bdev->vq.desc[d[k]].next = (uint16_t)d[k + 1];
        k++;
    }
    bdev->vq.desc[d[k]].addr = status_p;
    bdev->vq.desc[d[k]].len = 1;
    bdev->vq.desc[d[k]].flags = VRING_DESC_F_WRITE;
    bdev->vq.desc[d[k]].next = 0;

    hangar_vring_submit(&bdev->mmio, 0, &bdev->vq, (uint16_t)d[0]);

    uint16_t used_id = 0;
    uint32_t used_len = 0;
    int got = 0;
    for (int slice = 0; slice < BLK_WAIT_SLICES && !got; slice++) {
        got = hangar_vring_wait_used(&bdev->mmio, &bdev->vq, &used_id, &used_len, BLK_WAIT_SLICE_NS);
        if (!got && (hangar_mmio_read32(&bdev->mmio, VIRTIO_MMIO_STATUS) & VIRTIO_STATUS_NEEDS_RESET)) {
            break;
        }
    }
    if (!got || used_id != (uint16_t)d[0]) {
        fprintf(stderr, "hangar-blk: request type=%u sec=%llu bytes=%u %s (head=%d used=%u avail=%u used_idx=%u isr=0x%x); recovering\n",
                type, (unsigned long long)sector, bytes,
                got ? "completed with unexpected id" : "did not complete",
                d[0], used_id, bdev->vq.avail->idx, bdev->vq.used->idx,
                hangar_mmio_read32(&bdev->mmio, VIRTIO_MMIO_INTERRUPT_STATUS));
        blk_recover(bdev); /* rebuilds the ring: in-flight descriptors are discarded */
        return -EIO;
    }

    uint8_t st = *status_v;
    hangar_vring_free_desc(&bdev->vq, (uint16_t)d[0]);
    if (st != VIRTIO_BLK_S_OK) {
        fprintf(stderr, "hangar-blk: request type=%u status=0x%x sec=%llu bytes=%u\n",
                type, st, (unsigned long long)sector, bytes);
        return -EIO;
    }
    if (type == VIRTIO_BLK_T_IN) {
        memcpy(buf, data_v, bytes);
    }
    return 0;
}

static int blk_xfer(struct hangar_blk_device *bdev, uint32_t type,
                    uint64_t sector, uint8_t *buf, size_t bytes) {
    while (bytes > 0) {
        uint32_t chunk = (bytes > BLK_CHUNK_MAX) ? BLK_CHUNK_MAX : (uint32_t)bytes;
        int rc = blk_request(bdev, type, sector, buf, chunk);
        if (rc != 0) {
            return rc;
        }
        buf += chunk;
        bytes -= chunk;
        sector += chunk / VIRTIO_BLK_SECTOR_SIZE;
    }
    return 0;
}

static int blk_flush(struct hangar_blk_device *bdev) {
    if ((bdev->mmio.features & VIRTIO_BLK_F_FLUSH) == 0) {
        return 0; /* device has no volatile write cache */
    }
    return blk_request(bdev, VIRTIO_BLK_T_FLUSH, 0, NULL, 0);
}

static void blk_release(struct hangar_blk_device *bdev) {
    hangar_mmio_reset(&bdev->mmio); /* we own it: stop DMA before freeing memory */
    hangar_mmio_close(&bdev->mmio);
    hangar_vring_free(&bdev->vq);
#ifdef __QNXNTO__
    if (bdev->dma_buf && bdev->dma_buf != MAP_FAILED) {
        munmap(bdev->dma_buf, bdev->dma_size);
    }
#else
    free(bdev->dma_buf);
#endif
    bdev->dma_buf = NULL;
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
    if (blk_setup_queue(bdev) != 0) {
        blk_release(bdev);
        return -1;
    }
    bdev->capacity_sectors = blk_read_capacity(bdev);

    bdev->dma_size = 8192;
#ifdef __QNXNTO__
    bdev->dma_buf = mmap(NULL, bdev->dma_size, PROT_READ | PROT_WRITE | PROT_NOCACHE,
                         MAP_PHYS | MAP_ANON | MAP_PRIVATE, NOFD, 0);
    if (bdev->dma_buf == MAP_FAILED) {
        bdev->dma_buf = NULL;
        blk_release(bdev);
        return -1;
    }
    off64_t phys = 0, dphys = 0;
    if (mem_offset64(bdev->dma_buf, NOFD, 4096, &phys, NULL) != 0 ||
        mem_offset64((uint8_t *)bdev->dma_buf + 4096, NOFD, 4096, &dphys, NULL) != 0) {
        blk_release(bdev);
        return -1;
    }
    bdev->dma_phys = (uint64_t)phys;
    bdev->data_phys = (uint64_t)dphys;
#else
    if (posix_memalign(&bdev->dma_buf, 4096, bdev->dma_size) != 0) {
        bdev->dma_buf = NULL;
        blk_release(bdev);
        return -1;
    }
    bdev->dma_phys = (uint64_t)(uintptr_t)bdev->dma_buf;
    bdev->data_phys = bdev->dma_phys + 4096;
#endif

    if (hangar_mmio_attach_irq(&bdev->mmio) != 0) {
        fprintf(stderr, "hangar-blk: error: IRQ attach failed for irq=%u\n", irq);
        hangar_mmio_write32(&bdev->mmio, VIRTIO_MMIO_STATUS, VIRTIO_STATUS_FAILED);
        blk_release(bdev);
        return -1;
    }
    hangar_mmio_driver_ok(&bdev->mmio);
    return 0;
}

#ifdef __QNXNTO__
static struct hangar_blk_device g_bdev;

static off_t msg_offset(void *msg, int xtype, size_t *hdr_sz, off_t ocb_offset, int *explicit_off) {
    *explicit_off = ((xtype & _IO_XTYPE_MASK) == _IO_XTYPE_OFFSET);
    if (*explicit_off) {
        *hdr_sz += sizeof(struct _xtype_offset);
        return (off_t)((struct _xtype_offset *)msg)->offset;
    }
    return ocb_offset;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE &&
        (msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_OFFSET) {
        return ENOSYS;
    }

    size_t hdr_sz = sizeof(msg->i);
    int explicit_off;
    off_t offset = msg_offset(msg + 1, msg->i.xtype, &hdr_sz, ocb->offset, &explicit_off);
    size_t nbytes = msg->i.nbytes;
    uint64_t disk_bytes = g_bdev.capacity_sectors * VIRTIO_BLK_SECTOR_SIZE;
    if (offset < 0) return EINVAL;
    if (nbytes == 0 || (uint64_t)offset >= disk_bytes) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return EOK;
    }
    if (nbytes > BLK_MSG_MAX) nbytes = BLK_MSG_MAX;
    if ((uint64_t)offset + nbytes > disk_bytes) {
        nbytes = (size_t)(disk_bytes - (uint64_t)offset);
    }

    uint64_t start_sec = (uint64_t)offset / VIRTIO_BLK_SECTOR_SIZE;
    size_t sec_off = (size_t)((uint64_t)offset % VIRTIO_BLK_SECTOR_SIZE);
    size_t xfer_bytes = ((sec_off + nbytes + VIRTIO_BLK_SECTOR_SIZE - 1) / VIRTIO_BLK_SECTOR_SIZE) *
                        VIRTIO_BLK_SECTOR_SIZE;

    uint8_t *tmp = malloc(xfer_bytes);
    if (!tmp) return ENOMEM;
    int rc = blk_xfer(&g_bdev, VIRTIO_BLK_T_IN, start_sec, tmp, xfer_bytes);
    if (rc != 0) {
        free(tmp);
        return -rc;
    }
    if (!explicit_off) {
        ocb->offset += (off_t)nbytes;
    }
    MsgReply(ctp->rcvid, (long)nbytes, tmp + sec_off, nbytes);
    free(tmp);
    return _RESMGR_NOREPLY;
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE &&
        (msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_OFFSET) {
        return ENOSYS;
    }
    if (g_bdev.mmio.features & VIRTIO_BLK_F_RO) {
        return EROFS;
    }

    size_t hdr_sz = sizeof(msg->i);
    int explicit_off;
    off_t offset = msg_offset(msg + 1, msg->i.xtype, &hdr_sz, ocb->offset, &explicit_off);
    size_t nbytes = msg->i.nbytes;
    uint64_t disk_bytes = g_bdev.capacity_sectors * VIRTIO_BLK_SECTOR_SIZE;

    if (nbytes == 0) {
        _IO_SET_WRITE_NBYTES(ctp, 0);
        return EOK;
    }
    if (offset < 0 || (offset % VIRTIO_BLK_SECTOR_SIZE) != 0 ||
        (nbytes % VIRTIO_BLK_SECTOR_SIZE) != 0 || nbytes > BLK_MSG_MAX) {
        return EINVAL;
    }
    if ((uint64_t)offset + nbytes > disk_bytes) {
        return ENOSPC;
    }

    uint8_t *tmp = malloc(nbytes);
    if (!tmp) return ENOMEM;
    if (resmgr_msgread(ctp, tmp, nbytes, hdr_sz) != (ssize_t)nbytes) {
        free(tmp);
        return EFAULT;
    }
    int rc = blk_xfer(&g_bdev, VIRTIO_BLK_T_OUT, (uint64_t)offset / VIRTIO_BLK_SECTOR_SIZE, tmp, nbytes);
    free(tmp);
    if (rc == 0 && (ocb->ioflag & (O_SYNC | O_DSYNC))) {
        rc = blk_flush(&g_bdev);
    }
    if (rc != 0) {
        return -rc;
    }
    if (!explicit_off) {
        ocb->offset += (off_t)nbytes;
    }
    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    return EOK;
}

static int io_sync(resmgr_context_t *ctp, io_sync_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_sync_verify(ctp, msg, ocb);
    if (status != EOK) return status;
    int rc = blk_flush(&g_bdev);
    return (rc == 0) ? EOK : EIO;
}

int main(int argc, char **argv) {
    struct hangar_mmio_slot slots[24];
    int nslots = 0;

    for (int i = 1; i < argc && nslots < 24; i++) {
        nslots += hangar_parse_mmio_cmdline(argv[i], slots + nslots, 24 - nslots);
    }
    if (nslots == 0) {
        nslots = hangar_discover_mmio_slots(slots, 24, NULL, 0);
    }

    int found = 0;
    for (int i = 0; i < nslots; i++) {
        if (blk_init_device(&g_bdev, slots[i].base, slots[i].size, slots[i].irq) == 0) {
            printf("hangar-blk: attached virtio-blk @ 0x%llx (%llu sectors, irq=%u, irq_enabled=%d, flush=%d)\n",
                   (unsigned long long)slots[i].base,
                   (unsigned long long)g_bdev.capacity_sectors,
                   slots[i].irq, g_bdev.mmio.irq_enabled,
                   (g_bdev.mmio.features & VIRTIO_BLK_F_FLUSH) ? 1 : 0);
            fflush(stdout);
            found = 1;
            break;
        }
    }
    if (!found) {
        fprintf(stderr, "hangar-blk: no virtio-blk MMIO device found\n");
        return 1;
    }

    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) {
        perror("hangar-blk: dispatch_create");
        blk_release(&g_bdev);
        return 1;
    }
    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    iofunc_attr_t attr;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.write = io_write;
    io_funcs.sync = io_sync;

    /* Raw disk: owner (root) only. */
    iofunc_attr_init(&attr, S_IFREG | 0600, NULL, NULL);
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
        blk_release(&g_bdev);
        return 1;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    while (ctp != NULL) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            break;
        }
        dispatch_handler(ctp);
    }
    blk_release(&g_bdev);
    return 0;
}
#endif
