#include "drivers/ath9k.h"
#include "drivers/ath9k_regs.h"
#include "drivers/pci.h"
#include "drivers/serial.h"
#include "drivers/timer.h"
#include "mm/vmm.h"
#include "lib/kstring.h"

#define ATH9K_MMIO_BYTES              0x80000u
#define ATH9K_WAIT_TIMEOUT_MS         100u /* ath9k/hw.h: AH_WAIT_TIMEOUT = 100000 us */
#define ATH9K_POWER_UP_TIMEOUT_MS     10u  /* ath9k/hw.h: POWER_UP_TIME = 10000 us */
#define ATH9K_POLL_SPIN_LIMIT         10000000u
#define ATH9K_SHORT_DELAY_SPIN_LIMIT  20000000u
#define ATH9K_EEPROM_MAX_WORD         0x7FFu
#define ATH9K_PIT_HZ                  100u

typedef struct __attribute__((packed)) {
    uint16_t frame_control;
    uint16_t duration;
    uint8_t bssid[6];
    uint8_t sa[6];
    uint8_t da[6];
    uint16_t sequence_control;
} Ieee80211MgmtHeader;

typedef struct __attribute__((packed)) {
    uint64_t timestamp;
    uint16_t beacon_interval;
    uint16_t capability;
} Ieee80211BeaconFixed;

static volatile uint32_t *g_mmio;
static uint8_t g_mac[6];
static int g_ready;
static int g_hw_present;
static uint64_t g_tsc_hz;

static inline uint32_t ath9k_read32(uint32_t offset)
{
    if (!g_mmio)
        return 0;
    return g_mmio[offset / 4u];
}

static inline void ath9k_write32(uint32_t offset, uint32_t value)
{
    if (g_mmio)
        g_mmio[offset / 4u] = value;
}

static inline void ath9k_flush_writes(void)
{
    (void)ath9k_read32(AR_OBS);
}

static int ath9k_wait_reg(uint32_t offset, uint32_t mask, uint32_t expected,
                          uint32_t timeout_ms)
{
    uint64_t start_ms = timer_uptime_ms();
    uint32_t spins;

    for (spins = 0; spins < ATH9K_POLL_SPIN_LIMIT; ++spins) {
        if ((ath9k_read32(offset) & mask) == expected)
            return 0;
        if (timer_uptime_ms() - start_ms >= timeout_ms)
            return -1;
        __asm__ volatile("pause");
    }

    return -1;
}

static uint64_t ath9k_read_tsc(void)
{
    uint32_t low;
    uint32_t high;
    __asm__ volatile("lfence; rdtsc" : "=a"(low), "=d"(high) : : "memory");
    return ((uint64_t)high << 32) | low;
}

/* Calibrate TSC against the kernel's 100 Hz PIT before using ath9k udelay steps. */
static int ath9k_calibrate_tsc(void)
{
    uint64_t ticks;
    uint64_t start_tsc;
    uint64_t end_tsc;
    uint64_t elapsed_ticks;
    uint32_t spins;

    ticks = timer_ticks();
    for (spins = 0; spins < ATH9K_SHORT_DELAY_SPIN_LIMIT; ++spins) {
        if (timer_ticks() != ticks)
            break;
        __asm__ volatile("pause");
    }
    if (spins == ATH9K_SHORT_DELAY_SPIN_LIMIT)
        return -1;

    ticks = timer_ticks();
    start_tsc = ath9k_read_tsc();
    for (spins = 0; spins < ATH9K_SHORT_DELAY_SPIN_LIMIT; ++spins) {
        if (timer_ticks() != ticks)
            break;
        __asm__ volatile("pause");
    }
    if (spins == ATH9K_SHORT_DELAY_SPIN_LIMIT)
        return -1;

    elapsed_ticks = timer_ticks() - ticks;
    end_tsc = ath9k_read_tsc();
    if (!elapsed_ticks || end_tsc <= start_tsc)
        return -1;

    g_tsc_hz = ((end_tsc - start_tsc) * ATH9K_PIT_HZ) / elapsed_ticks;
    return g_tsc_hz ? 0 : -1;
}

static int ath9k_delay_min_us(uint32_t delay_us)
{
    uint64_t start_tsc = ath9k_read_tsc();
    uint64_t delay_cycles =
        (g_tsc_hz * delay_us + 999999u) / 1000000u;
    uint32_t spins;

    if (!g_tsc_hz)
        return -1;
    if (!delay_cycles)
        delay_cycles = 1;

    for (spins = 0; spins < ATH9K_SHORT_DELAY_SPIN_LIMIT; ++spins) {
        if (ath9k_read_tsc() - start_tsc >= delay_cycles)
            return 0;
        __asm__ volatile("pause");
    }

    return -1;
}

static int ath9k_is_target(const PciDevice *dev)
{
    if (!dev)
        return 0;
    if (dev->vendor_id != 0x168Cu)
        return 0;

    /* AR9285 is the first implementation target; AR9287 may share
       ath9k_hif but is kept separate until register vectors are verified. */
    return dev->device_id == 0x002Bu;
}

static int ar9285_check_srev(void)
{
    uint32_t srev = ath9k_read32(AR_SREV);

    if (srev == 0xFFFFFFFFu ||
        (srev & AR_SREV_VERSION) != AR_SREV_VERSION_9285) {
        serial_printf("[ath9k] unexpected AR_SREV=0x%08x (expected AR9285)\n",
                      (unsigned)srev);
        return -1;
    }

    serial_printf("[ath9k] AR_SREV version=0x%02x revision=0x%02x\n",
                  (unsigned)((srev & AR_SREV_VERSION) >> 4),
                  (unsigned)(srev & AR_SREV_REVISION));
    return 0;
}

static int ar9285_set_reset_warm(void)
{
    uint32_t sync_cause;
    uint32_t sync_timeout_mask =
        AR_INTR_SYNC_LOCAL_TIMEOUT | AR_INTR_SYNC_RADM_CPL_TIMEOUT;

    ath9k_write32(AR_RTC_FORCE_WAKE,
                  AR_RTC_FORCE_WAKE_EN | AR_RTC_FORCE_WAKE_ON_INT);

    sync_cause = ath9k_read32(AR_INTR_SYNC_CAUSE) & sync_timeout_mask;
    if (sync_cause) {
        ath9k_write32(AR_INTR_SYNC_ENABLE, 0);
        ath9k_write32(AR_RC, AR_RC_HOSTIF | AR_RC_AHB);
    } else {
        ath9k_write32(AR_RC, AR_RC_AHB);
    }

    ath9k_write32(AR_RTC_RC, AR_RTC_RC_MAC_WARM);
    ath9k_flush_writes();
    if (ath9k_delay_min_us(100u) != 0) {
        serial_puts("[ath9k] timer did not advance during warm-reset delay\n");
        return -1;
    }

    ath9k_write32(AR_RTC_RC, 0);
    if (ath9k_wait_reg(AR_RTC_RC, AR_RTC_RC_M, 0,
                       ATH9K_WAIT_TIMEOUT_MS) != 0) {
        serial_puts("[ath9k] RTC MAC warm reset timed out\n");
        return -1;
    }

    ath9k_write32(AR_RC, 0);
    return 0;
}

int ar9285_hw_reset(void)
{
    if (!g_mmio)
        return -1;

    ath9k_write32(AR_RTC_FORCE_WAKE,
                  AR_RTC_FORCE_WAKE_EN | AR_RTC_FORCE_WAKE_ON_INT);
    ath9k_write32(AR_RC, AR_RC_AHB);
    ath9k_write32(AR_RTC_RESET, 0);
    ath9k_flush_writes();
    if (ath9k_delay_min_us(2u) != 0) {
        serial_puts("[ath9k] timer did not advance during RTC reset delay\n");
        return -1;
    }

    ath9k_write32(AR_RC, 0);
    ath9k_write32(AR_RTC_RESET, AR_RTC_RESET_EN);
    if (ath9k_wait_reg(AR_RTC_STATUS, AR_RTC_STATUS_M, AR_RTC_STATUS_ON,
                       ATH9K_WAIT_TIMEOUT_MS) != 0) {
        serial_printf("[ath9k] RTC did not reach ON (status=0x%08x)\n",
                      (unsigned)ath9k_read32(AR_RTC_STATUS));
        return -1;
    }

    return ar9285_set_reset_warm();
}

int ar9285_set_power_awake(void)
{
    if (!g_mmio)
        return -1;

    ath9k_write32(AR_RTC_FORCE_WAKE, AR_RTC_FORCE_WAKE_EN);
    if (ath9k_wait_reg(AR_RTC_STATUS, AR_RTC_STATUS_M, AR_RTC_STATUS_ON,
                       ATH9K_POWER_UP_TIMEOUT_MS) != 0) {
        serial_printf("[ath9k] wakeup timed out (RTC status=0x%08x)\n",
                      (unsigned)ath9k_read32(AR_RTC_STATUS));
        return -1;
    }

    return 0;
}

int ar9285_eeprom_read_word(uint16_t word_offset, uint16_t *value_out)
{
    uint32_t status;
    uint32_t window_offset;

    if (!g_mmio || !value_out || word_offset > ATH9K_EEPROM_MAX_WORD)
        return -1;

    window_offset = AR_EEPROM_OFFSET +
                    ((uint32_t)word_offset << AR_EEPROM_SHIFT);
    if (window_offset > ATH9K_MMIO_BYTES - sizeof(uint32_t))
        return -1;

    /* A read from the EEPROM aperture starts the serial EEPROM transaction. */
    (void)ath9k_read32(window_offset);
    if (ath9k_wait_reg(AR_EEPROM_STATUS_DATA,
                       AR_EEPROM_STATUS_DATA_BUSY |
                       AR_EEPROM_STATUS_DATA_PROT_ACCESS,
                       0, ATH9K_WAIT_TIMEOUT_MS) != 0) {
        serial_printf("[ath9k] EEPROM word %u read timed out\n",
                      (unsigned)word_offset);
        return -1;
    }

    status = ath9k_read32(AR_EEPROM_STATUS_DATA);
    if (status == 0xFFFFFFFFu ||
        (status & (AR_EEPROM_STATUS_DATA_BUSY_ACCESS |
                   AR_EEPROM_STATUS_DATA_PROT_ACCESS |
                   AR_EEPROM_STATUS_DATA_ABSENT_ACCESS)) != 0) {
        serial_printf("[ath9k] EEPROM word %u access error (status=0x%08x)\n",
                      (unsigned)word_offset, (unsigned)status);
        return -1;
    }

    *value_out = (uint16_t)(status & AR_EEPROM_STATUS_DATA_VAL);
    return 0;
}

static int ar9285_read_mac(void)
{
    uint16_t word;
    uint32_t i;
    int all_zero = 1;
    int all_ones = 1;
    int byte_swap;

    if (ar9285_eeprom_read_word(0, &word) != 0)
        return -1;
    if (word == AR5416_EEPROM_MAGIC_LITTLE) {
        byte_swap = 0;
    } else if (word == AR5416_EEPROM_MAGIC_SWAPPED) {
        byte_swap = 1;
    } else {
        serial_printf("[ath9k] invalid EEPROM magic 0x%04x\n", word);
        return -1;
    }

    for (i = 0; i < AR9285_EEPROM_MAC_WORD_COUNT; ++i) {
        uint16_t word_offset = (uint16_t)(AR9285_EEPROM_4K_START_WORD +
                                          AR9285_EEPROM_MAC_WORD_OFFSET + i);
        if (ar9285_eeprom_read_word(word_offset, &word) != 0) {
            kmemset(g_mac, 0, sizeof(g_mac));
            return -1;
        }

        /* Match ath9k's magic-word check and EEPROM byte-swap handling. */
        g_mac[i * 2u] = (uint8_t)(byte_swap ? word >> 8 : word & 0xFFu);
        g_mac[i * 2u + 1u] = (uint8_t)(byte_swap ? word & 0xFFu : word >> 8);
    }

    for (i = 0; i < sizeof(g_mac); ++i) {
        if (g_mac[i] != 0)
            all_zero = 0;
        if (g_mac[i] != 0xFFu)
            all_ones = 0;
    }
    if (all_zero || all_ones || (g_mac[0] & 1u)) {
        serial_puts("[ath9k] AR9285 EEPROM contains an invalid MAC address\n");
        kmemset(g_mac, 0, sizeof(g_mac));
        return -1;
    }

    serial_printf("[ath9k] EEPROM MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
                  (unsigned)g_mac[0], (unsigned)g_mac[1],
                  (unsigned)g_mac[2], (unsigned)g_mac[3],
                  (unsigned)g_mac[4], (unsigned)g_mac[5]);
    return 0;
}

static uint16_t ieee16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

int ath9k_parse_beacon(const uint8_t *frame, size_t len,
                       char *ssid_out, size_t ssid_cap,
                       uint8_t *channel_out)
{
    if (!frame || len < sizeof(Ieee80211MgmtHeader) + sizeof(Ieee80211BeaconFixed) + 12)
        return -1;

    const Ieee80211MgmtHeader *hdr = (const Ieee80211MgmtHeader *)frame;
    uint16_t fc = ieee16((const uint8_t *)&hdr->frame_control);
    uint8_t type = (uint8_t)((fc >> 2) & 0x3u);
    uint8_t subtype = (uint8_t)((fc >> 4) & 0xFu);
    if (type != 0 || subtype != 8)
        return -1;

    size_t off = sizeof(Ieee80211MgmtHeader) + sizeof(Ieee80211BeaconFixed);
    if (channel_out)
        *channel_out = 0;
    if (ssid_out && ssid_cap)
        ssid_out[0] = '\0';

    while (off + 2 <= len) {
        uint8_t element_id = frame[off++];
        uint8_t element_len = frame[off++];
        if (element_len > len - off)
            break;

        if (element_id == 0) {
            if (ssid_out && ssid_cap) {
                size_t copy = element_len < ssid_cap - 1 ? element_len : ssid_cap - 1;
                kmemcpy(ssid_out, frame + off, copy);
                ssid_out[copy] = '\0';
            }
        } else if (element_id == 3 && element_len >= 1) {
            if (channel_out)
                *channel_out = frame[off];
        }

        off += element_len;
    }

    return 0;
}

int ath9k_init(void)
{
    g_ready = 0;
    g_hw_present = 0;
    g_mmio = 0;
    g_tsc_hz = 0;
    kmemset(g_mac, 0, sizeof(g_mac));

    const PciDevice *dev = pci_find_device(0x168C, 0x002B);
    if (!ath9k_is_target(dev))
        return -1;

    g_hw_present = 1;
    pci_disable_bus_master(dev);

    int is_io = 0;
    uint64_t bar0 = pci_get_bar(dev, 0, &is_io);
    if (!bar0 || is_io) {
        serial_puts("[ath9k] AR9285 BAR0 is missing or not MMIO\n");
        return -1;
    }

    pci_enable_memory_space(dev);

    uint64_t mmio_virt = vmm_map_mmio(bar0, ATH9K_MMIO_BYTES);
    if (!mmio_virt) {
        serial_puts("[ath9k] AR9285 BAR0 MMIO mapping failed\n");
        return -1;
    }
    g_mmio = (volatile uint32_t *)(uintptr_t)mmio_virt;

    serial_printf("[ath9k] AR9285 found at %02x:%02x.%u BAR0=0x%llx\n",
                  dev->bus, dev->slot, dev->func,
                  (unsigned long long)bar0);
    if (ar9285_check_srev() != 0)
        return -1;
    if (ath9k_calibrate_tsc() != 0) {
        serial_puts("[ath9k] could not calibrate short-delay clock; reset skipped\n");
        return -1;
    }
    if (ar9285_hw_reset() != 0 || ar9285_set_power_awake() != 0)
        return -1;
    if (ar9285_read_mac() != 0)
        return -1;

    serial_puts("[ath9k] diagnostic/read-only bringup complete; RX/TX and DMA remain disabled\n");
    return -1;
}

int ath9k_is_ready(void)
{
    return g_ready;
}

int ath9k_poll_rx(uint8_t *buf_out, uint16_t max_len)
{
    (void)buf_out;
    (void)max_len;
    return 0;
}

void ath9k_get_mac(uint8_t mac_out[6])
{
    if (mac_out)
        kmemcpy(mac_out, g_mac, 6);
}

const char *ath9k_name(void)
{
    return g_hw_present ? "Atheros AR9285" : "None";
}
