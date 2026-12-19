#pragma once

#include <stdint.h>

int  rtl8139_init(void);
int  rtl8139_is_ready(void);
void rtl8139_get_mac(uint8_t mac_out[6]);

int  rtl8139_send(const void *data, uint16_t len);
int  rtl8139_poll_rx(void *buf_out, uint16_t max_len);

uint64_t rtl8139_tx_packets(void);
uint64_t rtl8139_rx_packets(void);
