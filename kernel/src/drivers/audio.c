#include "drivers/audio.h"
#include "drivers/hda.h"
#include "drivers/io.h"
#include "drivers/pci.h"
#include "drivers/serial.h"
#include "drivers/timer.h"
#include "lib/kstring.h"
#include "mm/pmm.h"
#include "sched/sched.h"

typedef struct __attribute__((packed)) {
    uint32_t addr;
    uint16_t samples; /* Number of 16-bit samples */
    uint16_t flags;   /* bit 15 = IOC, bit 14 = BUP */
} Ac97BdlEntry;

static int      g_ac97_ok = 0;
static uint16_t g_nambar  = 0;
static uint16_t g_nabmbar = 0;

static uint64_t      g_dma_phys = 0;
static Ac97BdlEntry *g_bdl = 0;
static int16_t      *g_pcm = 0;
static uint64_t      g_pcm_phys = 0;
static uint64_t      g_pcm_end_ms = 0;

static void pcspkr_tone(uint32_t freq_hz, uint32_t duration_ms)
{
    if (freq_hz < 40) freq_hz = 440;
    if (duration_ms < 20) duration_ms = 20;
    if (duration_ms > 2000) duration_ms = 2000;

    uint32_t div = 1193180u / freq_hz;
    outb(0x43, 0xB6);
    outb(0x42, (uint8_t)(div & 0xFFu));
    outb(0x42, (uint8_t)((div >> 8) & 0xFFu));

    uint8_t tmp = inb(0x61);
    outb(0x61, tmp | 0x03u);

    if (sched_is_active())
        sched_sleep_ms(duration_ms);
    else
        timer_sleep_ms(duration_ms);

    outb(0x61, inb(0x61) & ~0x03u);
}

int audio_init(void)
{
    g_ac97_ok = 0;
    const PciDevice *dev = pci_find_class(0x04, 0x01, -1);
    if (!dev) {
        if (hda_init() == 0) {
            return 0;
        }
        serial_puts("[AUDIO] No AC97/HDA PCI codec found (PC-Speaker fallback active)\n");
        return -1;
    }

    pci_enable_bus_master(dev);
    int io0 = 0, io1 = 0;
    g_nambar  = (uint16_t)pci_get_bar(dev, 0, &io0);
    g_nabmbar = (uint16_t)pci_get_bar(dev, 1, &io1);
    if (!io0 || !io1 || !g_nambar || !g_nabmbar) {
        serial_puts("[AUDIO] Invalid AC97 I/O BARs\n");
        return -1;
    }

    /* Cold reset AC97 link + Mixer reset + unmute Master/PCM */
    outl((uint16_t)(g_nabmbar + 0x2Cu), 0x02u);
    for (int i = 0; i < 10000; ++i)
        __asm__ volatile("pause");
    outw((uint16_t)(g_nambar + 0x00u), 0x0000u);
    outw((uint16_t)(g_nambar + 0x02u), 0x0000u); /* Master Vol max (unmuted) */
    outw((uint16_t)(g_nambar + 0x18u), 0x0808u); /* PCM Out Vol */

    /* Allocate 17 pages: Page 0 = BDL, Pages 1..16 = 64 KiB stereo PCM */
    g_dma_phys = pmm_alloc_pages(17);
    if (!g_dma_phys)
        return -1;

    g_bdl      = (Ac97BdlEntry *)(uintptr_t)phys_to_virt(g_dma_phys);
    g_pcm_phys = g_dma_phys + PAGE_SIZE;
    g_pcm      = (int16_t *)(uintptr_t)phys_to_virt(g_pcm_phys);

    g_ac97_ok = 1;
    serial_printf("[AUDIO] AC97 Codec ready (NAMBAR=0x%x, NABMBAR=0x%x)\n",
                  (unsigned)g_nambar, (unsigned)g_nabmbar);
    return 0;
}

int audio_has_ac97(void) { return g_ac97_ok || hda_is_ready(); }

const char *audio_driver_name(void)
{
    if (g_ac97_ok) return "AC97 DMA";
    if (hda_is_ready()) return "Intel HDA DMA";
    return "PC Speaker";
}

void audio_play_tone(uint32_t freq_hz, uint32_t duration_ms)
{
    if (freq_hz < 40) freq_hz = 440;
    if (duration_ms < 20) duration_ms = 20;
    if (duration_ms > 500) duration_ms = 500;

    if (!g_ac97_ok && !hda_is_ready()) {
        pcspkr_tone(freq_hz, duration_ms);
        return;
    }

    /* 48000 Hz stereo 16-bit signed PCM; max 16000 frames (~333 ms) fit in 64 KiB */
    uint32_t frames = (48000u * duration_ms) / 1000u;
    if (frames > 16000u) frames = 16000u;

    uint32_t period = 48000u / freq_hz;
    if (period < 4u) period = 4u;
    uint32_t half = period / 2u;

    /* If Intel HDA active without AC97, build PCM in g_pcm-equivalent temp or use hda_play_pcm */
    if (!g_ac97_ok && hda_is_ready()) {
        static int16_t hda_tone_buf[16000 * 2];
        for (uint32_t f = 0; f < frames; ++f) {
            uint32_t ph = f % period;
            int32_t amp = (ph < half) ? 4000 : -4000;
            if (f < 200u) amp = (amp * (int32_t)f) / 200;
            else if (frames - f < 200u) amp = (amp * (int32_t)(frames - f)) / 200;
            hda_tone_buf[f * 2u] = (int16_t)amp;
            hda_tone_buf[f * 2u + 1] = (int16_t)amp;
        }
        (void)hda_play_pcm(hda_tone_buf, frames);
        if (sched_is_active()) sched_sleep_ms(duration_ms);
        else timer_sleep_ms(duration_ms);
        hda_stop();
        return;
    }

    for (uint32_t f = 0; f < frames; ++f) {
        /* Soft triangle/envelope wave at moderate pleasant amplitude */
        uint32_t ph = f % period;
        int32_t amp = (ph < half) ? 4000 : -4000;
        if (f < 200u)
            amp = (amp * (int32_t)f) / 200;
        else if (frames - f < 200u)
            amp = (amp * (int32_t)(frames - f)) / 200;
        g_pcm[f * 2u]     = (int16_t)amp;
        g_pcm[f * 2u + 1] = (int16_t)amp;
    }

    uint16_t po_base = (uint16_t)(g_nabmbar + 0x10u);
    outb((uint16_t)(po_base + 0x0Bu), 0x02u); /* Reset PCM Out */
    for (int i = 0; i < 10000 && (inb((uint16_t)(po_base + 0x0Bu)) & 0x02u); ++i)
        __asm__ volatile("pause");

    g_bdl[0].addr    = (uint32_t)g_pcm_phys;
    g_bdl[0].samples = (uint16_t)(frames * 2u);
    g_bdl[0].flags   = (1u << 15); /* IOC */

    outl(po_base, (uint32_t)g_dma_phys);       /* PO_BDBAR */
    outb((uint16_t)(po_base + 0x05u), 0);     /* PO_LVI = 0 */
    outb((uint16_t)(po_base + 0x0Bu), 0x01u); /* Run DMA */

    if (sched_is_active())
        sched_sleep_ms(duration_ms);
    else
        timer_sleep_ms(duration_ms);

    outb((uint16_t)(po_base + 0x0Bu), 0x00u); /* Stop DMA */
}

void audio_play_chime(void)
{
    audio_play_tone(523, 70); /* C5 */
    audio_play_tone(659, 70); /* E5 */
    audio_play_tone(784, 90); /* G5 */
}

void audio_set_volume(uint32_t vol_0_100)
{
    if (vol_0_100 > 100u) vol_0_100 = 100u;
    if (!g_ac97_ok) {
        if (hda_is_ready()) hda_set_volume(vol_0_100);
        return;
    }
    if (vol_0_100 == 0) {
        outw((uint16_t)(g_nambar + 0x02u), 0x8000u); /* Mute Master */
        outw((uint16_t)(g_nambar + 0x18u), 0x8000u); /* Mute PCM */
        return;
    }
    /* Attenuation: 0 = max volume, 31 = -46.5dB */
    uint16_t att = (uint16_t)(((100u - vol_0_100) * 31u) / 100u);
    uint16_t reg = (uint16_t)((att << 8) | att);
    outw((uint16_t)(g_nambar + 0x02u), 0x0000u);
    outw((uint16_t)(g_nambar + 0x18u), reg);
}

int audio_is_busy(void)
{
    if (hda_is_ready() && !g_ac97_ok)
        return hda_is_busy();
    if (g_ac97_ok) {
        uint16_t po_base = (uint16_t)(g_nabmbar + 0x10u);
        uint16_t sr = inw((uint16_t)(po_base + 0x06u));
        uint8_t cr  = inb((uint16_t)(po_base + 0x0Bu));
        if ((cr & 0x01u) && !(sr & 0x01u))
            return 1;
        return 0;
    }
    return timer_uptime_ms() < g_pcm_end_ms;
}

void audio_stop(void)
{
    g_pcm_end_ms = 0;
    if (hda_is_ready())
        hda_stop();
    if (g_ac97_ok) {
        uint16_t po_base = (uint16_t)(g_nabmbar + 0x10u);
        outb((uint16_t)(po_base + 0x0Bu), 0x00u);
        outb((uint16_t)(po_base + 0x0Bu), 0x02u);
    } else {
        outb(0x61, inb(0x61) & ~0x03u);
    }
}

int audio_play_pcm_async(const int16_t *samples, uint32_t frames, uint32_t sample_rate, uint32_t channels)
{
    if (!samples || frames == 0 || sample_rate == 0)
        return -1;
    if (channels != 1 && channels != 2)
        channels = 1;

    /* Resample input frames -> 48000 Hz stereo into 64 KiB DMA buffer (max 16000 stereo frames) */
    uint32_t out_frames = (uint32_t)(((uint64_t)frames * 48000ULL) / sample_rate);
    if (out_frames == 0) out_frames = 1;
    if (out_frames > 16000u) out_frames = 16000u;

    uint32_t dur_ms = (out_frames * 1000u) / 48000u;
    if (dur_ms == 0) dur_ms = 1;

    if (!g_ac97_ok && !hda_is_ready()) {
        /* Fallback timing without AC97/HDA hardware */
        g_pcm_end_ms = timer_uptime_ms() + dur_ms;
        return (int)dur_ms;
    }

    static int16_t hda_resamp[16000 * 2];
    int16_t *dst_pcm = g_ac97_ok ? g_pcm : hda_resamp;

    for (uint32_t i = 0; i < out_frames; ++i) {
        uint64_t src_pos_fp = ((uint64_t)i * (uint64_t)frames << 16) / out_frames;
        uint32_t idx0 = (uint32_t)(src_pos_fp >> 16);
        uint32_t frac = (uint32_t)(src_pos_fp & 0xFFFFu);
        uint32_t idx1 = (idx0 + 1u < frames) ? (idx0 + 1u) : idx0;

        int32_t l0 = samples[idx0 * channels];
        int32_t l1 = samples[idx1 * channels];
        int32_t r0 = (channels == 2) ? samples[idx0 * 2u + 1u] : l0;
        int32_t r1 = (channels == 2) ? samples[idx1 * 2u + 1u] : l1;

        int32_t l = l0 + (((l1 - l0) * (int32_t)frac) >> 16);
        int32_t r = r0 + (((r1 - r0) * (int32_t)frac) >> 16);
        dst_pcm[i * 2u]     = (int16_t)l;
        dst_pcm[i * 2u + 1] = (int16_t)r;
    }

    if (!g_ac97_ok && hda_is_ready()) {
        g_pcm_end_ms = timer_uptime_ms() + dur_ms;
        return hda_play_pcm(hda_resamp, out_frames);
    }

    uint16_t po_base = (uint16_t)(g_nabmbar + 0x10u);
    outb((uint16_t)(po_base + 0x0Bu), 0x02u); /* Reset PCM Out */
    for (int i = 0; i < 10000 && (inb((uint16_t)(po_base + 0x0Bu)) & 0x02u); ++i)
        __asm__ volatile("pause");

    g_bdl[0].addr    = (uint32_t)g_pcm_phys;
    g_bdl[0].samples = (uint16_t)(out_frames * 2u);
    g_bdl[0].flags   = (1u << 15); /* IOC */

    outl(po_base, (uint32_t)g_dma_phys);       /* PO_BDBAR */
    outb((uint16_t)(po_base + 0x05u), 0);     /* PO_LVI = 0 */
    outb((uint16_t)(po_base + 0x0Bu), 0x01u); /* Run DMA */

    g_pcm_end_ms = timer_uptime_ms() + dur_ms;
    return (int)dur_ms;
}
