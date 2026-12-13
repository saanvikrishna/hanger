#ifndef HANGAR_VTNET_MMIO_HW_H
#define HANGAR_VTNET_MMIO_HW_H

#include <stdint.h>

/*
 * Hardware half of the io-sock virtio-net driver. It is compiled with the
 * plain QNX headers; vtnet_iosock.c (compiled against the io-sock FreeBSD
 * headers) talks to it only through this interface.
 */

#define VTNET_HW_FRAME_MAX 1514u

int vtnet_hw_init(uint8_t mac_out[6]);

/*
 * Transmit: vtnet_hw_tx_reserve() reclaims completed TX descriptors, takes
 * the TX lock and returns a DMA buffer for a frame of `len` bytes (NULL if
 * the ring is full or len is invalid; the lock is then not held). The caller
 * copies the frame into it and calls vtnet_hw_tx_commit(), which submits the
 * descriptor and drops the lock. Each descriptor owns its own buffer, so a
 * frame is never overwritten while the device may still be reading it.
 */
uint8_t *vtnet_hw_tx_reserve(uint32_t len, int *slot_out);
void vtnet_hw_tx_commit(int slot, uint32_t len);

/* Returns 1 with a frame, 0 on timeout/no frame, -1 once shut down. */
int vtnet_hw_wait_rx(uint8_t *pkt_out, uint32_t max_len, uint32_t *len_out);

void vtnet_hw_stop(void);      /* stop RX and wake the RX thread */
void vtnet_hw_shutdown(void);  /* reset the device and free all DMA memory */

#endif
