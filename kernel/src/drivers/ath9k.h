#pragma once

#include <stddef.h>
#include <stdint.h>

#include "drivers/pci.h"

int ath9k_init(void);
int ath9k_is_ready(void);
int ath9k_poll_rx(uint8_t *buf_out, uint16_t max_len);
void ath9k_get_mac(uint8_t mac_out[6]);
const char *ath9k_name(void);

int ar9285_hw_reset(void);
int ar9285_set_power_awake(void);
int ar9285_eeprom_read_word(uint16_t word_offset, uint16_t *value_out);

int ath9k_parse_beacon(const uint8_t *frame, size_t len,
                       char *ssid_out, size_t ssid_cap,
                       uint8_t *channel_out);
