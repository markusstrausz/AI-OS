#include "drivers/hda.h"
#include "drivers/pci.h"
#include "drivers/serial.h"
#include "drivers/timer.h"
#include "lib/kstring.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

/* Intel High Definition Audio (HDA) MMIO Registers */
#define HDA_GCAP      0x00u
#define HDA_GCTL      0x08u
#define HDA_STATESTS  0x0Eu
#define HDA_INTCTL    0x20u
#define HDA_CORBCTL   0x4Cu
#define HDA_RIRBCTL   0x5Cu
#define HDA_ICW       0x60u
#define HDA_IRR       0x64u
#define HDA_IRS       0x68u

/* Stream Descriptor offsets */
#define HDA_SD_CTL    0x00u
#define HDA_SD_STS    0x03u
#define HDA_SD_LPIB   0x04u
#define HDA_SD_CBL    0x08u
#define HDA_SD_LVI    0x0Cu
#define HDA_SD_FMT    0x12u
#define HDA_SD_BDPL   0x18u
#define HDA_SD_BDPU   0x1Cu

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint32_t len;
    uint32_t ioc;
} HdaBdlEntry;

static volatile uint8_t *g_hda = 0;
static uint32_t g_sd_off = 0x100u;
static int      g_hda_ok = 0;
static uint8_t  g_codec = 0;
static uint8_t  g_dac_nid = 2;
static uint8_t  g_pin_nid = 0;

static uint64_t      g_hda_dma_phys = 0;
static HdaBdlEntry  *g_hda_bdl = 0;
static int16_t      *g_hda_pcm = 0;
static uint64_t      g_hda_pcm_phys = 0;
static uint64_t      g_hda_end_ms = 0;

static inline uint32_t hda_r32(uint32_t r) { return *(volatile uint32_t *)(g_hda + r); }
static inline uint16_t hda_r16(uint32_t r) { return *(volatile uint16_t *)(g_hda + r); }
static inline void hda_w32(uint32_t r, uint32_t v) { *(volatile uint32_t *)(g_hda + r) = v; }
static inline void hda_w16(uint32_t r, uint16_t v) { *(volatile uint16_t *)(g_hda + r) = v; }
static inline void hda_w8(uint32_t r, uint8_t v)   { *(volatile uint8_t *)(g_hda + r) = v; }

static uint32_t hda_verb(uint8_t codec, uint8_t nid, uint32_t verb_data)
{
    uint32_t cmd = ((uint32_t)codec << 28) | ((uint32_t)nid << 20) | (verb_data & 0xFFFFFu);
    for (int i = 0; i < 10000 && (hda_r16(HDA_IRS) & 1u); ++i)
        __asm__ volatile("pause");
    hda_w16(HDA_IRS, 0x02u); /* clear IRV */
    hda_w32(HDA_ICW, cmd);
    hda_w16(HDA_IRS, 0x01u); /* ICB = 1 */
    for (int i = 0; i < 50000; ++i) {
        uint16_t st = hda_r16(HDA_IRS);
        if ((st & 0x03u) == 0x02u)
            return hda_r32(HDA_IRR);
        __asm__ volatile("pause");
    }
    return 0;
}

int hda_init(void)
{
    g_hda_ok = 0;
    const PciDevice *dev = pci_find_class(0x04, 0x03, -1);
    if (!dev)
        return -1;

    pci_enable_bus_master(dev);
    int is_io = 0;
    uint64_t bar0 = pci_get_bar(dev, 0, &is_io);
    if (!bar0 || is_io)
        return -1;

    uint64_t mmio = vmm_map_mmio(bar0, 0x4000u);
    if (!mmio)
        return -1;
    g_hda = (volatile uint8_t *)(uintptr_t)mmio;

    /* Disable CORB/RIRB while using Immediate Command Engine */
    hda_w8(HDA_CORBCTL, 0u);
    hda_w8(HDA_RIRBCTL, 0u);
    hda_w32(HDA_INTCTL, 0u);

    /* Reset controller */
    hda_w32(HDA_GCTL, hda_r32(HDA_GCTL) & ~1u);
    for (int i = 0; i < 100000 && (hda_r32(HDA_GCTL) & 1u); ++i)
        __asm__ volatile("pause");
    hda_w32(HDA_GCTL, hda_r32(HDA_GCTL) | 1u);
    for (int i = 0; i < 100000 && !(hda_r32(HDA_GCTL) & 1u); ++i)
        __asm__ volatile("pause");
    for (int i = 0; i < 200000; ++i)
        __asm__ volatile("pause");

    uint16_t ssts = hda_r16(HDA_STATESTS);
    if (!ssts) {
        serial_puts("[HDA ] No active codec found\n");
        return -1;
    }

    g_codec = 0;
    for (uint8_t c = 0; c < 15u; ++c) {
        if (ssts & (1u << c)) { g_codec = c; break; }
    }

    uint16_t gcap = hda_r16(HDA_GCAP);
    uint32_t iss = (gcap >> 8) & 0x0Fu;
    g_sd_off = 0x80u + iss * 0x20u;

    /* Probe root subnodes -> Audio Function Group (AFG) */
    uint32_t root_sub = hda_verb(g_codec, 0u, 0xF0004u);
    uint8_t afg_start = (uint8_t)((root_sub >> 16) & 0xFFu);
    uint8_t afg_cnt   = (uint8_t)(root_sub & 0xFFu);
    uint8_t afg_nid = 1;
    for (uint8_t i = 0; i < afg_cnt; ++i) {
        uint8_t nid = (uint8_t)(afg_start + i);
        uint32_t ft = hda_verb(g_codec, nid, 0xF0005u) & 0xFFu;
        if (ft == 0x01u) { afg_nid = nid; break; }
    }

    /* Power on AFG (D0) */
    (void)hda_verb(g_codec, afg_nid, 0x70500u);

    uint32_t widgets = hda_verb(g_codec, afg_nid, 0xF0004u);
    uint8_t w_start = (uint8_t)((widgets >> 16) & 0xFFu);
    uint8_t w_cnt   = (uint8_t)(widgets & 0xFFu);

    uint8_t found_dac = 0, found_pin = 0;
    for (uint8_t i = 0; i < w_cnt; ++i) {
        uint8_t nid = (uint8_t)(w_start + i);
        uint32_t wc = hda_verb(g_codec, nid, 0xF0009u);
        uint8_t wtype = (uint8_t)((wc >> 20) & 0x0Fu);
        if (wtype == 0x00u && !found_dac) { /* Audio Output Converter */
            found_dac = nid;
            (void)hda_verb(g_codec, nid, 0x70500u); /* D0 */
            (void)hda_verb(g_codec, nid, 0x70610u); /* Stream 1, Chan 0 */
            (void)hda_verb(g_codec, nid, 0x20011u); /* 48 kHz, 16-bit, 2 ch */
            (void)hda_verb(g_codec, nid, 0x3B07Fu); /* Unmute + Gain 0x7F */
        } else if (wtype == 0x04u) { /* Pin Complex */
            uint32_t pc = hda_verb(g_codec, nid, 0xF000Cu);
            if ((pc & (1u << 4)) && !found_pin) { /* Output capable */
                found_pin = nid;
                (void)hda_verb(g_codec, nid, 0x70500u); /* D0 */
                (void)hda_verb(g_codec, nid, 0x70740u); /* Out Enable */
                (void)hda_verb(g_codec, nid, 0x70C02u); /* EAPD on */
                (void)hda_verb(g_codec, nid, 0x3B07Fu); /* Unmute */
            }
        }
    }

    g_dac_nid = found_dac ? found_dac : 2u;
    g_pin_nid = found_pin;

    g_hda_dma_phys = pmm_alloc_pages(17);
    if (!g_hda_dma_phys)
        return -1;
    g_hda_bdl      = (HdaBdlEntry *)(uintptr_t)phys_to_virt(g_hda_dma_phys);
    g_hda_pcm_phys = g_hda_dma_phys + PAGE_SIZE;
    g_hda_pcm      = (int16_t *)(uintptr_t)phys_to_virt(g_hda_pcm_phys);

    g_hda_ok = 1;
    serial_printf("[HDA ] Intel HDA ready (codec=%u, dac=%u, pin=%u, sd=0x%x)\n",
                  (unsigned)g_codec, (unsigned)g_dac_nid, (unsigned)g_pin_nid, (unsigned)g_sd_off);
    return 0;
}

int hda_is_ready(void) { return g_hda_ok; }

void hda_stop(void)
{
    g_hda_end_ms = 0;
    if (!g_hda_ok) return;
    uint32_t sd = g_sd_off;
    hda_w32(sd + HDA_SD_CTL, 0u);
    hda_w8(sd + HDA_SD_STS, 0x1Cu);
}

int hda_is_busy(void)
{
    if (!g_hda_ok) return 0;
    return timer_uptime_ms() < g_hda_end_ms;
}

void hda_set_volume(uint32_t vol_0_100)
{
    if (!g_hda_ok) return;
    if (vol_0_100 > 100u) vol_0_100 = 100u;
    uint32_t g = (vol_0_100 == 0u) ? 0x80u : ((vol_0_100 * 0x7Fu) / 100u);
    (void)hda_verb(g_codec, g_dac_nid, 0x3B000u | g);
    if (g_pin_nid) (void)hda_verb(g_codec, g_pin_nid, 0x3B000u | g);
}

int hda_play_pcm(const int16_t *stereo_48k, uint32_t frames)
{
    if (!g_hda_ok || !stereo_48k || frames == 0)
        return -1;
    if (frames > 16000u) frames = 16000u;

    uint32_t bytes = frames * 4u;
    kmemcpy(g_hda_pcm, stereo_48k, bytes);

    uint32_t sd = g_sd_off;
    hda_w32(sd + HDA_SD_CTL, 0u);
    hda_w32(sd + HDA_SD_CTL, 1u); /* SRST */
    for (int i = 0; i < 10000 && !(hda_r32(sd + HDA_SD_CTL) & 1u); ++i)
        __asm__ volatile("pause");
    hda_w32(sd + HDA_SD_CTL, 0u);
    for (int i = 0; i < 10000 && (hda_r32(sd + HDA_SD_CTL) & 1u); ++i)
        __asm__ volatile("pause");
    hda_w8(sd + HDA_SD_STS, 0x1Cu);

    uint32_t half = (bytes >= 8u) ? (bytes / 2u) : 4u;
    g_hda_bdl[0].addr = g_hda_pcm_phys;
    g_hda_bdl[0].len  = half;
    g_hda_bdl[0].ioc  = 0u;
    g_hda_bdl[1].addr = g_hda_pcm_phys + half;
    g_hda_bdl[1].len  = bytes - half;
    g_hda_bdl[1].ioc  = 1u;

    hda_w32(sd + HDA_SD_BDPL, (uint32_t)(g_hda_dma_phys & 0xFFFFFFFFu));
    hda_w32(sd + HDA_SD_BDPU, (uint32_t)(g_hda_dma_phys >> 32));
    hda_w32(sd + HDA_SD_CBL,  bytes);
    hda_w16(sd + HDA_SD_LVI,  1u);
    hda_w16(sd + HDA_SD_FMT,  0x0011u); /* 48 kHz 16-bit stereo */
    hda_w32(sd + HDA_SD_CTL,  (1u << 20) | (1u << 1)); /* Stream 1, RUN */

    uint32_t dur_ms = (frames * 1000u) / 48000u;
    if (dur_ms == 0) dur_ms = 1;
    g_hda_end_ms = timer_uptime_ms() + dur_ms;
    return (int)dur_ms;
}
