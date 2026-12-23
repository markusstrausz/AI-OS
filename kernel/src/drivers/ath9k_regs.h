#pragma once

#include <stdint.h>

/* Verified AR9002/AR9285 definitions from Linux ath9k reg.h. */
#define AR_RC                              0x4000u
#define AR_RC_AHB                          0x00000001u
#define AR_RC_HOSTIF                       0x00000100u

#define AR_SREV                            0x4020u
#define AR_SREV_VERSION                    0x000000F0u
#define AR_SREV_REVISION                   0x00000007u
#define AR_SREV_VERSION_9285               0x000000C0u

#define AR_INTR_SYNC_CAUSE                 0x4028u
#define AR_INTR_SYNC_ENABLE                0x402Cu
#define AR_INTR_SYNC_RADM_CPL_TIMEOUT      0x00001000u
#define AR_INTR_SYNC_LOCAL_TIMEOUT         0x00002000u

#define AR_EEPROM_OFFSET                   0x2000u
#define AR_EEPROM_SHIFT                    2u
#define AR_EEPROM_STATUS_DATA              0x407Cu
#define AR_EEPROM_STATUS_DATA_VAL          0x0000FFFFu
#define AR_EEPROM_STATUS_DATA_BUSY         0x00010000u
#define AR_EEPROM_STATUS_DATA_BUSY_ACCESS  0x00020000u
#define AR_EEPROM_STATUS_DATA_PROT_ACCESS  0x00040000u
#define AR_EEPROM_STATUS_DATA_ABSENT_ACCESS 0x00080000u

#define AR_OBS                             0x4080u

/* RTC definitions from Linux ath9k reg.h; AR9285 uses the fixed addresses. */
#define AR_RTC_RC                          0x7000u
#define AR_RTC_RC_M                        0x00000003u
#define AR_RTC_RC_MAC_WARM                 0x00000001u
#define AR_RTC_RC_MAC_COLD                 0x00000002u
#define AR_RTC_RC_COLD_RESET               0x00000004u
#define AR_RTC_RC_WARM_RESET               0x00000008u

#define AR_RTC_RESET                       0x7040u
#define AR_RTC_RESET_EN                    0x00000001u
#define AR_RTC_STATUS                      0x7044u
#define AR_RTC_STATUS_M                    0x0000000Fu
#define AR_RTC_STATUS_SHUTDOWN             0x00000001u
#define AR_RTC_STATUS_ON                   0x00000002u
#define AR_RTC_STATUS_SLEEP                0x00000004u
#define AR_RTC_STATUS_WAKEUP               0x00000008u
#define AR_RTC_FORCE_WAKE                  0x704Cu
#define AR_RTC_FORCE_WAKE_EN               0x00000001u
#define AR_RTC_FORCE_WAKE_ON_INT           0x00000002u

/* EEPROM layout constants from Linux ath9k eeprom.h / eeprom_4k.c. */
#define AR9285_EEPROM_4K_START_WORD        64u
#define AR9285_EEPROM_MAC_WORD_OFFSET      6u
#define AR9285_EEPROM_MAC_WORD_COUNT       3u
#define AR5416_EEPROM_MAGIC_LITTLE         0xA55Au
#define AR5416_EEPROM_MAGIC_SWAPPED        0x5AA5u
