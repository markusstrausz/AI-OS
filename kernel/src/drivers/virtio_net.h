#pragma once

#include <stddef.h>
#include <stdint.h>

int virtio_net_init(void);
int virtio_net_is_ready(void);
void virtio_net_get_mac(uint8_t mac_out[6]);
int virtio_net_send(const void *data, uint16_t len);
int virtio_net_poll_rx(void *buf_out, uint16_t max_len);
uint64_t virtio_net_tx_packets(void);
uint64_t virtio_net_rx_packets(void);
