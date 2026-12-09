#ifndef HANGAR_VTNET_MMIO_HW_H
#define HANGAR_VTNET_MMIO_HW_H

#include <stdint.h>

int vtnet_hw_init(uint8_t mac_out[6]);
int vtnet_hw_tx(const uint8_t *pkt, uint32_t len);
int vtnet_hw_wait_rx(uint8_t *pkt_out, uint32_t max_len, uint32_t *len_out);
void vtnet_hw_shutdown(void);

#endif
