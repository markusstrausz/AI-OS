#pragma once

#include <stdint.h>

int  e1000_init(void);
int  e1000_is_ready(void);
void e1000_get_mac(uint8_t mac_out[6]);

int  e1000_send(const void *data, uint16_t len);
int  e1000_poll_rx(void *buf_out, uint16_t max_len);

uint64_t e1000_tx_packets(void);
uint64_t e1000_rx_packets(void);
