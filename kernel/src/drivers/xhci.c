#include "drivers/xhci.h"
#include "drivers/pci.h"
#include "drivers/ps2.h"
#include "drivers/serial.h"
#include "drivers/timer.h"
#include "lib/kstring.h"
#include "lib/sync.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#define XHCI_RING_TRBS      64
#define XHCI_MAX_HID        8
#define USB_REPEAT_DELAY_MS 420u
#define USB_REPEAT_RATE_MS  40u

/* TRB Types */
#define TRB_NORMAL          1u
#define TRB_SETUP_STAGE     2u
#define TRB_DATA_STAGE      3u
#define TRB_STATUS_STAGE    4u
#define TRB_LINK            6u
#define TRB_ENABLE_SLOT     9u
#define TRB_DISABLE_SLOT    10u
#define TRB_ADDRESS_DEV     11u
#define TRB_CONFIG_EP       12u
#define TRB_RESET_EP        14u
#define TRB_SET_DEQUEUE     16u
#define TRB_TRANSFER_EVT    32u
#define TRB_CMD_COMPLETE    33u

typedef struct __attribute__((packed)) {
    uint64_t param;
    uint32_t status;
    uint32_t control;
} XhciTrb;

typedef struct __attribute__((packed)) {
    uint64_t base;
    uint32_t size;
    uint32_t rsvd;
} XhciErstEntry;

typedef enum {
    HID_NONE = 0,
    HID_KEYBOARD = 1,
    HID_MOUSE = 2,
    HID_TABLET = 3
} HidKind;

typedef struct {
    int       active;
    HidKind   kind;
    uint8_t   slot_id;
    uint8_t   port_id;
    uint8_t   ep_num;     /* 1..15 */
    uint8_t   ep_dci;     /* ep_num * 2 + 1 for IN */
    uint16_t  max_pkt;
    uint16_t  abs_max_x;
    uint16_t  abs_max_y;
    uint64_t  dev_ctx_phys;
    uint64_t  inp_phys;
    uint8_t  *dev_ctx_virt;
    uint64_t  ring_base_phys;
    XhciTrb  *ep0_ring;
    uint32_t  ep0_idx;
    uint32_t  ep0_pcs;
    XhciTrb  *intr_ring;
    uint32_t  intr_idx;
    uint32_t  intr_pcs;
    uint8_t  *report_buf;
    uint64_t  report_phys;
    uint8_t   prev_keys[6];
    uint8_t   repeat_usage;
    uint8_t   repeat_mod;
    uint64_t  repeat_next_ms;
} XhciHidDev;

static volatile uint8_t *g_cap = 0;
static volatile uint8_t *g_op  = 0;
static volatile uint8_t *g_rt  = 0;
static volatile uint32_t *g_db = 0;

static uint32_t g_ctx_size = 32;
static uint32_t g_max_ports = 0;
static uint32_t g_max_slots = 0;

static uint64_t *g_dcbaa_virt = 0;
static uint64_t  g_dcbaa_phys = 0;

static XhciTrb  *g_cmd_ring = 0;
static uint64_t  g_cmd_phys = 0;
static uint32_t  g_cmd_idx  = 0;
static uint32_t  g_cmd_pcs  = 1;

static XhciTrb  *g_ev_ring  = 0;
static uint64_t  g_ev_phys  = 0;
static uint32_t  g_ev_idx   = 0;
static uint32_t  g_ev_pcs   = 1;

static XhciHidDev g_hids[XHCI_MAX_HID];
static int g_hid_count = 0;
static int g_xhci_ready = 0;
static int g_has_kbd = 0;
static int g_has_mouse = 0;
static uint64_t g_ev_count = 0;

/* USB Mass Storage (Bulk-Only Transport + SCSI SBC-2) */
typedef struct __attribute__((packed)) {
    uint32_t sig;      /* 0x43425355 'USBC' */
    uint32_t tag;
    uint32_t xfer_len;
    uint8_t  flags;    /* 0x80=IN, 0x00=OUT */
    uint8_t  lun;
    uint8_t  cb_len;
    uint8_t  cb[16];
} UsbBotCbw;

typedef struct __attribute__((packed)) {
    uint32_t sig;      /* 0x53425355 'USBS' */
    uint32_t tag;
    uint32_t residue;
    uint8_t  status;
} UsbBotCsw;

typedef struct {
    int       ready;
    XhciHidDev ctl;        /* control endpoint of the stick */
    const char *problem;   /* why it cannot be used, or NULL */
    uint8_t   slot_id;
    uint8_t   in_dci;
    uint8_t   out_dci;
    uint16_t  bulk_mps;
    uint64_t  ring_phys;
    XhciTrb  *in_ring;
    uint32_t  in_idx;
    uint32_t  in_pcs;
    XhciTrb  *out_ring;
    uint32_t  out_idx;
    uint32_t  out_pcs;
    uint64_t  dma_phys;
    uint8_t  *dma_virt;
    uint64_t  data_phys;
    uint8_t  *data_virt;
    uint32_t  next_tag;
    uint64_t  sector_count;
    char      model[40];
} XhciMscDev;

#define MSC_BUF_SECTORS 64u                  /* one transfer: 32 KiB */
#define MSC_BUF_PAGES   (MSC_BUF_SECTORS / 8u)

static XhciMscDev  g_mscs[XHCI_MAX_MSC];
static XhciMscDev *M = &g_mscs[0];           /* the one being worked on */
#define g_msc (*M)
static void msc_probe_after_enum(void);

/* What is plugged into which root port */
typedef struct {
    uint8_t  attached;   /* device set up (or given up on) */
    uint8_t  tries;
    uint64_t due_ms;     /* set up when this time is reached, 0 = nothing to do */
} PortState;
static PortState g_ports[256];
static uint64_t  g_scan_ms = 0;
static uint8_t   g_wait_port = 0;            /* port of the transfer being waited for */
static void dispatch_hid_transfer(uint8_t slot, uint32_t cc);

static inline uint32_t x_read32(volatile uint8_t *base, uint32_t off)
{
    return *(volatile uint32_t *)(base + off);
}

static inline void x_write32(volatile uint8_t *base, uint32_t off, uint32_t val)
{
    *(volatile uint32_t *)(base + off) = val;
}

static inline void x_write64(volatile uint8_t *base, uint32_t off, uint64_t val)
{
    x_write32(base, off, (uint32_t)(val & 0xFFFFFFFFu));
    x_write32(base, off + 4, (uint32_t)(val >> 32));
}

static void spin_delay(uint32_t count)
{
    for (volatile uint32_t i = 0; i < count; ++i)
        __asm__ volatile("pause");
}

static void ring_push(XhciTrb *ring, uint64_t ring_phys, uint32_t *idx, uint32_t *pcs,
                      uint64_t param, uint32_t status, uint32_t ctrl_no_cycle)
{
    uint32_t i = *idx;
    if (i >= XHCI_RING_TRBS - 1) {
        ring[i].param   = ring_phys;
        ring[i].status  = 0;
        ring[i].control = (TRB_LINK << 10) | (1u << 1) | (*pcs & 1u);
        *pcs ^= 1u;
        i = 0;
    }
    ring[i].param   = param;
    ring[i].status  = status;
    __asm__ volatile("" ::: "memory");
    ring[i].control = (ctrl_no_cycle & ~1u) | (*pcs & 1u);
    *idx = i + 1;
}

static void ring_doorbell(uint8_t slot_id, uint32_t target)
{
    __asm__ volatile("" ::: "memory");
    g_db[slot_id] = target;
}

static int poll_event(uint32_t want_type, uint8_t want_slot, XhciTrb *out_trb)
{
    uint32_t gone_off = g_wait_port ? 0x400u + (g_wait_port - 1u) * 0x10u : 0;
    for (int t = 0; t < (gone_off ? 60000000 : 2000000); ++t) {
        if (gone_off && (t & 0x3FFF) == 0x3FFF && !(x_read32(g_op, gone_off) & 1u))
            return -1; /* unplugged */
        XhciTrb ev = g_ev_ring[g_ev_idx];
        uint32_t cyc = ev.control & 1u;
        if (cyc == g_ev_pcs) {
            uint32_t typ  = (ev.control >> 10) & 0x3Fu;
            uint8_t  slot = (uint8_t)((ev.control >> 24) & 0xFFu);

            g_ev_idx++;
            if (g_ev_idx >= XHCI_RING_TRBS) {
                g_ev_idx = 0;
                g_ev_pcs ^= 1u;
            }
            uint64_t erdp = g_ev_phys + (uint64_t)g_ev_idx * sizeof(XhciTrb);
            x_write64(g_rt, 0x20 + 0x18, erdp | (1u << 3));

            if (typ == want_type && (want_slot == 0 || slot == want_slot)) {
                if (out_trb) *out_trb = ev;
                return (int)((ev.status >> 24) & 0xFFu);
            }
            if (typ == TRB_TRANSFER_EVT) {
                dispatch_hid_transfer(slot, (ev.status >> 24) & 0xFFu);
            }
        }
        __asm__ volatile("pause");
    }
    return -1;
}

static int xhci_cmd(uint64_t param, uint32_t status, uint32_t ctrl, uint8_t *slot_out)
{
    uint64_t fl = irq_save(); /* no other task may take events from the ring meanwhile */
    ring_push(g_cmd_ring, g_cmd_phys, &g_cmd_idx, &g_cmd_pcs, param, status, ctrl);
    ring_doorbell(0, 0);
    XhciTrb ev = {0, 0, 0};
    int cc = poll_event(TRB_CMD_COMPLETE, 0, &ev);
    irq_restore(fl);
    if (slot_out)
        *slot_out = (uint8_t)((ev.control >> 24) & 0xFFu);
    return (cc == 1) ? 0 : -1;
}

static int xhci_ctrl_xfer(XhciHidDev *dev, uint8_t bmReq, uint8_t bReq, uint16_t wVal,
                          uint16_t wIdx, uint16_t wLen, void *buf_out)
{
    uint64_t fl = irq_save();
    uint64_t ep0_phys = dev->ring_base_phys;
    uint8_t *dma_virt = dev->dev_ctx_virt + 3072;
    uint64_t dma_phys = dev->dev_ctx_phys + 3072;

    uint64_t setup = ((uint64_t)bmReq)
                   | ((uint64_t)bReq << 8)
                   | ((uint64_t)wVal << 16)
                   | ((uint64_t)wIdx << 32)
                   | ((uint64_t)wLen << 48);

    uint32_t trt = (wLen == 0) ? 0u : ((bmReq & 0x80u) ? 3u : 2u);
    /* Setup Stage (IDT = bit 6) */
    ring_push(dev->ep0_ring, ep0_phys, &dev->ep0_idx, &dev->ep0_pcs,
              setup, 8u, (TRB_SETUP_STAGE << 10) | (1u << 6) | (trt << 16));

    if (wLen > 0) {
        uint32_t dir_in = (bmReq & 0x80u) ? (1u << 16) : 0u;
        ring_push(dev->ep0_ring, ep0_phys, &dev->ep0_idx, &dev->ep0_pcs,
                  dma_phys, wLen, (TRB_DATA_STAGE << 10) | dir_in);
    }

    /* Status Stage: DIR opposite to data (if IN data or no data -> OUT=0; if OUT data -> IN=1) */
    uint32_t st_dir = (wLen > 0 && !(bmReq & 0x80u)) ? (1u << 16) : ((wLen == 0) ? (1u << 16) : 0u);
    ring_push(dev->ep0_ring, ep0_phys, &dev->ep0_idx, &dev->ep0_pcs,
              0, 0, (TRB_STATUS_STAGE << 10) | (1u << 5) | st_dir); /* IOC=1 */

    ring_doorbell(dev->slot_id, 1);

    XhciTrb ev;
    int cc = poll_event(TRB_TRANSFER_EVT, dev->slot_id, &ev);
    irq_restore(fl);
    if (cc != 1 && cc != 13)
        return -1;
    if (wLen > 0 && buf_out && (bmReq & 0x80u))
        kmemcpy(buf_out, dma_virt, wLen);
    return 0;
}

static void queue_intr_trb(XhciHidDev *dev)
{
    uint64_t intr_phys = dev->ring_base_phys + 1024;
    ring_push(dev->intr_ring, intr_phys, &dev->intr_idx, &dev->intr_pcs,
              dev->report_phys, dev->max_pkt,
              (TRB_NORMAL << 10) | (1u << 5) | (1u << 2)); /* IOC + ISP */
    ring_doorbell(dev->slot_id, dev->ep_dci);
}

static uint32_t default_ep0_mps(uint32_t speed)
{
    if (speed == 4) return 512;
    if (speed == 3) return 64;
    return 8;
}

static XhciHidDev g_new; /* device being set up */
static int g_hub_seen = 0;

/* 1 once after a USB hub was plugged in */
int xhci_take_hub_notice(void) { int h = g_hub_seen; g_hub_seen = 0; return h; }

/* Give slot and memory of a device back */
static void release_device(XhciHidDev *d)
{
    if (d->slot_id) {
        (void)xhci_cmd(0, 0, (TRB_DISABLE_SLOT << 10) | ((uint32_t)d->slot_id << 24), 0);
        g_dcbaa_virt[d->slot_id] = 0;
    }
    if (d->dev_ctx_phys)   pmm_free_page(d->dev_ctx_phys);
    if (d->inp_phys)       pmm_free_page(d->inp_phys);
    if (d->ring_base_phys) pmm_free_page(d->ring_base_phys);
    kmemset(d, 0, sizeof(*d));
}

/* 0 = input device, 1 = mass storage (probe it), -1 = nothing usable */
static int port_connected(uint32_t p);
static int setup_usb_port(uint32_t port_num)
{

    uint32_t p_off = 0x400u + (port_num - 1u) * 0x10u;
    uint32_t portsc = x_read32(g_op, p_off);
    if ((portsc & 1u) == 0)
        return -1;

    /* Reset port if not enabled yet (typical for USB2 ports) */
    if ((portsc & 2u) == 0) {
        uint32_t rw = (portsc & 0x0E01C3E0u) | (1u << 4); /* PR = bit 4 */
        x_write32(g_op, p_off, rw);
        for (int i = 0; i < 100000; ++i) {
            portsc = x_read32(g_op, p_off);
            if ((portsc & (1u << 21)) || (portsc & 2u)) /* PRC or PED */
                break;
            spin_delay(50);
        }
        /* Clear W1C change bits */
        x_write32(g_op, p_off, (portsc & 0x0E01C3E0u) | 0x00FE0000u);
    }

    portsc = x_read32(g_op, p_off);
    if ((portsc & 2u) == 0)
        return -1;
    uint32_t speed = (portsc >> 10) & 0xFu;
    spin_delay(200000); /* reset recovery */

    uint8_t slot_id = 0;
    if (xhci_cmd(0, 0, (TRB_ENABLE_SLOT << 10), &slot_id) != 0 || slot_id == 0)
        return -1;

    /* Allocate 2 pages for this device:
     * Page 0: Device Context (0..2047) + Input Context (2048..3071? No: 2112B max if CSZ=64!)
     * Wait: CSZ=64 -> Input Context is 33 * 64 = 2112 B! So give separate page for Input + Scratch!
     */
    uint64_t dev_phys  = pmm_alloc_page();
    uint64_t inp_phys  = pmm_alloc_page();
    uint64_t ring_phys = pmm_alloc_page();
    if (!dev_phys || !inp_phys || !ring_phys) {
        if (dev_phys)  pmm_free_page(dev_phys);
        if (inp_phys)  pmm_free_page(inp_phys);
        if (ring_phys) pmm_free_page(ring_phys);
        (void)xhci_cmd(0, 0, (TRB_DISABLE_SLOT << 10) | ((uint32_t)slot_id << 24), 0);
        return -1;
    }

    uint8_t *dev_virt  = (uint8_t *)(uintptr_t)phys_to_virt(dev_phys);
    uint8_t *inp_virt  = (uint8_t *)(uintptr_t)phys_to_virt(inp_phys);
    uint8_t *ring_virt = (uint8_t *)(uintptr_t)phys_to_virt(ring_phys);

    kmemset(dev_virt, 0, 4096);
    kmemset(inp_virt, 0, 4096);
    kmemset(ring_virt, 0, 4096);
    g_dcbaa_virt[slot_id] = dev_phys;

    XhciHidDev *hid = &g_new;
    kmemset(hid, 0, sizeof(*hid));
    hid->slot_id        = slot_id;
    hid->port_id        = (uint8_t)port_num;
    hid->dev_ctx_phys   = dev_phys;
    hid->inp_phys       = inp_phys;
    hid->dev_ctx_virt   = dev_virt;
    hid->ring_base_phys = ring_phys;
    hid->ep0_ring       = (XhciTrb *)ring_virt;
    hid->ep0_pcs        = 1;
    hid->intr_ring      = (XhciTrb *)(ring_virt + 1024);
    hid->intr_pcs       = 1;
    hid->report_buf     = ring_virt + 2048;
    hid->report_phys    = ring_phys + 2048;

    /* Build Address Device Input Context */
    uint32_t *icc   = (uint32_t *)inp_virt;
    uint32_t *slotc = (uint32_t *)(inp_virt + g_ctx_size);
    uint32_t *ep0c  = (uint32_t *)(inp_virt + 2 * g_ctx_size);

    icc[1] = 0x3u; /* Add Slot (0) + EP0 (1) */
    slotc[0] = (1u << 27) | (speed << 20); /* Context Entries = 1, Speed */
    slotc[1] = (port_num << 16);           /* Root Hub Port Number */

    uint32_t mps = default_ep0_mps(speed);
    ep0c[1] = (3u << 1) | (4u << 3) | (mps << 16); /* CErr=3, Control=4, MPS */
    *(uint64_t *)(ep0c + 2) = ring_phys | 1u;      /* TR Dequeue Ptr + DCS=1 */
    ep0c[4] = 8u;                                  /* Avg TRB Length */

    if (xhci_cmd(inp_phys, 0, (TRB_ADDRESS_DEV << 10) | ((uint32_t)slot_id << 24), 0) != 0)
        return -1;

    /* Fetch Device Descriptor & Config Descriptor */
    uint8_t dev_desc[18];
    if (xhci_ctrl_xfer(hid, 0x80, 6, 0x0100, 0, 18, dev_desc) != 0)
        return -1;

    if (dev_desc[4] == 9) { /* devices behind a hub cannot be reached */
        g_hub_seen = 1;
        g_ports[port_num].tries = 3;
        return -1;
    }

    uint16_t vid = (uint16_t)(dev_desc[8]  | ((uint16_t)dev_desc[9]  << 8));
    uint16_t pid = (uint16_t)(dev_desc[10] | ((uint16_t)dev_desc[11] << 8));

    uint8_t cfg_buf[256];
    kmemset(cfg_buf, 0, sizeof(cfg_buf));
    if (xhci_ctrl_xfer(hid, 0x80, 6, 0x0200, 0, 9, cfg_buf) != 0)
        return -1;

    uint16_t tot_len = (uint16_t)(cfg_buf[2] | (cfg_buf[3] << 8));
    if (tot_len > sizeof(cfg_buf)) tot_len = sizeof(cfg_buf);
    if (xhci_ctrl_xfer(hid, 0x80, 6, 0x0200, 0, tot_len, cfg_buf) != 0)
        return -1;

    uint8_t cfg_val = cfg_buf[5];
    int cur_if_hid = 0;
    HidKind kind = HID_NONE;
    uint8_t iface_num = 0;
    uint8_t ep_addr = 0;
    uint16_t ep_mps = 8;
    uint8_t ep_ival = 10;
    uint16_t rdesc_len = 0;

    uint16_t off = 0;
    while (off + 2 <= tot_len) {
        uint8_t dlen  = cfg_buf[off];
        uint8_t dtype = cfg_buf[off + 1];
        if (dlen < 2 || off + dlen > tot_len) break;

        if (dtype == 4 && dlen >= 9) { /* Interface */
            uint8_t cls = cfg_buf[off + 5];
            uint8_t sub = cfg_buf[off + 6];
            uint8_t pro = cfg_buf[off + 7];
            cur_if_hid = (cls == 3);
            if (cur_if_hid && kind == HID_NONE) {
                iface_num = cfg_buf[off + 2];
                if (sub == 1 && pro == 1)      kind = HID_KEYBOARD;
                else if (sub == 1 && pro == 2) kind = HID_MOUSE;
                else                           kind = HID_TABLET;
            }
        } else if (dtype == 0x21 && dlen >= 9 && cur_if_hid && rdesc_len == 0) {
            rdesc_len = (uint16_t)(cfg_buf[off + 7] | ((uint16_t)cfg_buf[off + 8] << 8));
        } else if (dtype == 5 && dlen >= 7 && cur_if_hid && kind != HID_NONE && ep_addr == 0) {
            uint8_t addr = cfg_buf[off + 2];
            uint8_t attr = cfg_buf[off + 3];
            if ((addr & 0x80u) && ((attr & 0x03u) == 3u)) { /* Interrupt IN */
                ep_addr = addr;
                ep_mps  = (uint16_t)(cfg_buf[off + 4] | (cfg_buf[off + 5] << 8));
                ep_ival = cfg_buf[off + 6];
            }
        }
        off += dlen;
    }

    if (kind == HID_NONE) {
        /* Re-scan cfg_buf for USB Mass Storage (Class 0x08, SCSI 0x06, BOT 0x50) */
        int cur_if_msc = 0;
        uint8_t msc_in_ep = 0, msc_out_ep = 0;
        uint16_t msc_mps = 512;
        uint16_t moff = 0;
        while (moff + 2 <= tot_len) {
            uint8_t dlen  = cfg_buf[moff];
            uint8_t dtype = cfg_buf[moff + 1];
            if (dlen < 2 || moff + dlen > tot_len) break;
            if (dtype == 4 && dlen >= 9) {
                cur_if_msc = (cfg_buf[moff + 5] == 0x08u &&
                              cfg_buf[moff + 6] == 0x06u &&
                              cfg_buf[moff + 7] == 0x50u);
            } else if (dtype == 5 && dlen >= 7 && cur_if_msc) {
                uint8_t addr = cfg_buf[moff + 2];
                uint8_t attr = cfg_buf[moff + 3];
                if ((attr & 0x03u) == 2u) { /* Bulk */
                    uint16_t mps = (uint16_t)(cfg_buf[moff + 4] | ((uint16_t)cfg_buf[moff + 5] << 8));
                    if (addr & 0x80u) { msc_in_ep = addr & 0x0Fu; if (mps) msc_mps = mps; }
                    else              { msc_out_ep = addr & 0x0Fu; }
                }
            }
            moff += dlen;
        }
        if (msc_in_ep && msc_out_ep) {
            M = 0;
            for (int i = 0; i < XHCI_MAX_MSC && !M; ++i)
                if (!g_mscs[i].slot_id) M = &g_mscs[i];
            if (!M) { M = &g_mscs[0]; return -1; }
            if (xhci_ctrl_xfer(hid, 0x00, 9, cfg_val, 0, 0, 0) != 0) return -1;
            uint8_t in_dci  = (uint8_t)(msc_in_ep * 2u + 1u);
            uint8_t out_dci = (uint8_t)(msc_out_ep * 2u);
            uint8_t max_dci = (in_dci > out_dci) ? in_dci : out_dci;

            kmemset(inp_virt, 0, 4096);
            kmemcpy(inp_virt + g_ctx_size, dev_virt, g_ctx_size);
            icc   = (uint32_t *)inp_virt;
            slotc = (uint32_t *)(inp_virt + g_ctx_size);
            icc[1] = (1u << 0) | (1u << in_dci) | (1u << out_dci);
            slotc[0] = (slotc[0] & ~(0x1Fu << 27)) | ((uint32_t)max_dci << 27);

            uint32_t *ep_in  = (uint32_t *)(inp_virt + (1u + in_dci)  * g_ctx_size);
            uint32_t *ep_out = (uint32_t *)(inp_virt + (1u + out_dci) * g_ctx_size);
            ep_in[1]  = (3u << 1) | (6u << 3) | ((uint32_t)msc_mps << 16); /* Bulk IN = 6 */
            *(uint64_t *)(ep_in + 2)  = (ring_phys + 1024u) | 1u;
            ep_in[4]  = msc_mps;
            ep_out[1] = (3u << 1) | (2u << 3) | ((uint32_t)msc_mps << 16); /* Bulk OUT = 2 */
            *(uint64_t *)(ep_out + 2) = (ring_phys + 2048u) | 1u;
            ep_out[4] = msc_mps;

            if (xhci_cmd(inp_phys, 0, (TRB_CONFIG_EP << 10) | ((uint32_t)slot_id << 24), 0) != 0)
                return -1;

            /* The data buffer must not cross a 64 KiB boundary */
            static uint64_t dma_pages[XHCI_MAX_MSC], data_pages[XHCI_MAX_MSC];
            int mi = (int)(M - g_mscs);
            if (!dma_pages[mi])  dma_pages[mi] = pmm_alloc_page();
            if (!data_pages[mi]) data_pages[mi] = pmm_alloc_pages(2u * MSC_BUF_PAGES);
            uint64_t dma_p = dma_pages[mi], data_p = data_pages[mi];
            if (!dma_p || !data_p) return -1;
            uint64_t cut = (data_p + 0xFFFFu) & ~0xFFFFull;
            if (data_p + MSC_BUF_SECTORS * 512u > cut && cut > data_p) data_p = cut;

            kmemset(&g_msc, 0, sizeof(g_msc));
            g_msc.ctl       = *hid;
            g_msc.slot_id   = slot_id;
            g_msc.in_dci    = in_dci;
            g_msc.out_dci   = out_dci;
            g_msc.bulk_mps  = msc_mps;
            g_msc.ring_phys = ring_phys;
            g_msc.in_ring   = (XhciTrb *)(ring_virt + 1024u);
            g_msc.in_pcs    = 1;
            g_msc.out_ring  = (XhciTrb *)(ring_virt + 2048u);
            g_msc.out_pcs   = 1;
            g_msc.dma_phys  = dma_p;
            g_msc.dma_virt  = (uint8_t *)(uintptr_t)phys_to_virt(dma_p);
            g_msc.data_phys = data_p;
            g_msc.data_virt = (uint8_t *)(uintptr_t)phys_to_virt(data_p);
            g_msc.next_tag  = 1u;
            kstrncpy(g_msc.model, "USB Mass Storage", sizeof(g_msc.model));
            g_msc.ready = 1;
            return 1; /* Deferred SCSI probe after function return helper */
        }
        return -1;
    }

    if (ep_addr == 0)
        return -1;

    int free_hid = -1;
    for (int i = 0; i < XHCI_MAX_HID && free_hid < 0; ++i)
        if (!g_hids[i].active) free_hid = i;
    if (free_hid < 0)
        return -1;

    /* SET_CONFIGURATION */
    if (xhci_ctrl_xfer(hid, 0x00, 9, cfg_val, 0, 0, 0) != 0)
        return -1;

    uint16_t abs_max = 32767u;
    if (kind != HID_KEYBOARD) {
        int found_abs = (vid == 0x0627u && pid == 0x0001u);
        if (rdesc_len > 0) {
            uint8_t rdesc[160];
            uint16_t qlen = (rdesc_len > sizeof(rdesc)) ? (uint16_t)sizeof(rdesc) : rdesc_len;
            if (xhci_ctrl_xfer(hid, 0x81, 6, 0x2200, iface_num, qlen, rdesc) == 0) {
                uint32_t lmax = 0;
                uint16_t ri = 0;
                while (ri < qlen) {
                    uint8_t b = rdesc[ri++];
                    if (b == 0xFEu) {
                        if (ri + 1 < qlen) { uint8_t llen = rdesc[ri]; ri += 2u + llen; }
                        else break;
                        continue;
                    }
                    uint8_t bsize = b & 0x03u;
                    uint16_t dsz = (bsize == 3u) ? 4u : bsize;
                    uint8_t btype = (b >> 2) & 0x03u;
                    uint8_t btag  = (b >> 4) & 0x0Fu;
                    uint32_t val = 0;
                    for (uint16_t k = 0; k < dsz && (ri + k) < qlen; ++k)
                        val |= ((uint32_t)rdesc[ri + k]) << (k * 8u);
                    if (btype == 1u && btag == 2u) { /* Logical Maximum */
                        lmax = val;
                    } else if (btype == 0u && btag == 8u) { /* Input */
                        if ((val & 0x06u) == 0x02u && lmax >= 1024u) {
                            found_abs = 1;
                            abs_max = (lmax <= 65535u) ? (uint16_t)lmax : 32767u;
                        }
                    }
                    ri += dsz;
                }
            }
        }
        if (found_abs) kind = HID_TABLET;
        else if (kind == HID_TABLET) kind = HID_MOUSE;
    }

    /* SET_PROTOCOL: 1 = Report Protocol for Tablet, 0 = Boot Protocol for Kbd/Mouse */
    (void)xhci_ctrl_xfer(hid, 0x21, 0x0B, (kind == HID_TABLET) ? 1u : 0u, iface_num, 0, 0);

    hid->kind      = kind;
    hid->ep_num    = (uint8_t)(ep_addr & 0x0Fu);
    hid->ep_dci    = (uint8_t)(hid->ep_num * 2u + 1u);
    hid->max_pkt   = (ep_mps > 0 && ep_mps <= 64) ? ep_mps : 8;
    hid->abs_max_x = abs_max;
    hid->abs_max_y = abs_max;

    /* Configure Interrupt IN Endpoint */
    kmemset(inp_virt, 0, 4096);
    kmemcpy(inp_virt + g_ctx_size, dev_virt, g_ctx_size); /* Copy Slot Context */
    icc   = (uint32_t *)inp_virt;
    slotc = (uint32_t *)(inp_virt + g_ctx_size);
    uint32_t *epc = (uint32_t *)(inp_virt + (1u + hid->ep_dci) * g_ctx_size);

    icc[1] = (1u << 0) | (1u << hid->ep_dci);
    slotc[0] = (slotc[0] & ~(0x1Fu << 27)) | ((uint32_t)hid->ep_dci << 27);

    uint32_t ival_log = (speed >= 3) ? 6u : (ep_ival ? 3u : 4u);
    epc[0] = (ival_log << 16);
    epc[1] = (3u << 1) | (7u << 3) | ((uint32_t)hid->max_pkt << 16); /* Interrupt IN = 7 */
    *(uint64_t *)(epc + 2) = (ring_phys + 1024) | 1u;
    epc[4] = hid->max_pkt;

    if (xhci_cmd(inp_phys, 0, (TRB_CONFIG_EP << 10) | ((uint32_t)slot_id << 24), 0) != 0)
        return -1;

    g_hids[free_hid] = *hid;
    hid = &g_hids[free_hid];
    hid->active = 1;
    g_hid_count++;
    if (kind == HID_KEYBOARD) g_has_kbd = 1;
    if (kind == HID_MOUSE || kind == HID_TABLET) g_has_mouse = 1;

    queue_intr_trb(hid);
    const char *kstr = (kind == HID_KEYBOARD) ? "Keyboard" : (kind == HID_TABLET ? "Tablet" : "Mouse");
    serial_printf("[xHCI] Configured USB %s on port %u slot %u (EP IN %u, MPS=%u)\n",
                  kstr, (unsigned)port_num, (unsigned)slot_id,
                  (unsigned)hid->ep_num, (unsigned)hid->max_pkt);
    return 0;
}

static char hid_usage_plain(uint8_t usage, int shift, int ctrl, int altgr)
{
    int is_de = (ps2_get_keymap() == KEYMAP_DE);
    if (usage >= 0x04 && usage <= 0x1D) {
        char base = (char)('a' + (usage - 0x04));
        if (is_de) {
            if (base == 'y') base = 'z';
            else if (base == 'z') base = 'y';
        }
        if (ctrl) return ps2_ctrl_letter(base);
        if (altgr && is_de && base == 'q') return '@';
        return shift ? (char)(base - 'a' + 'A') : base;
    }
    if (altgr && is_de) {
        if (usage == 0x24) return '{';
        if (usage == 0x25) return '[';
        if (usage == 0x26) return ']';
        if (usage == 0x27) return '}';
        if (usage == 0x2D) return '\\';
        if (usage == 0x30) return '~';
        if (usage == 0x64) return '|';
    }
    static const char num_norm[]     = "1234567890";
    static const char num_shift_us[] = "!@#$%^&*()";
    static const char num_shift_de[] = "!\"#$%&/()=";
    if (usage >= 0x1E && usage <= 0x27) {
        if (!shift) return num_norm[usage - 0x1E];
        return is_de ? num_shift_de[usage - 0x1E] : num_shift_us[usage - 0x1E];
    }
    if (is_de) {
        switch (usage) {
            case 0x2D: return shift ? '?' : (char)0xDF; /* Latin-1 */
            case 0x2E: return shift ? '`' : '\'';
            case 0x2F: return (char)(shift ? 0xDC : 0xFC);
            case 0x30: return shift ? '*' : '+';
            case 0x31:
            case 0x32: return shift ? '\'' : '#';
            case 0x33: return (char)(shift ? 0xD6 : 0xF6);
            case 0x34: return (char)(shift ? 0xC4 : 0xE4);
            case 0x35: return shift ? '~' : '^';
            case 0x36: return shift ? ';' : ',';
            case 0x37: return shift ? ':' : '.';
            case 0x38: return shift ? '_' : '-';
            case 0x64: return shift ? '>' : '<';
            default: break;
        }
    }
    switch (usage) {
        case 0x28: return '\n';
        case 0x29: return 27;
        case 0x2A: return '\b';
        case 0x4C: return 127;
        case 0x2B: return '\t';
        case 0x2C: return ' ';
        case 0x2D: return shift ? '_' : '-';
        case 0x2E: return shift ? '+' : '=';
        case 0x2F: return shift ? '{' : '[';
        case 0x30: return shift ? '}' : ']';
        case 0x31:
        case 0x32: return shift ? '|' : '\\';
        case 0x33: return shift ? ':' : ';';
        case 0x34: return shift ? '"' : '\'';
        case 0x35: return shift ? '~' : '`';
        case 0x36: return shift ? '<' : ',';
        case 0x37: return shift ? '>' : '.';
        case 0x38: return shift ? '?' : '/';
        case 0x43: return (char)PS2_KEY_F10;
        case 0x4F: return PS2_KEY_RIGHT;
        case 0x50: return PS2_KEY_LEFT;
        case 0x51: return PS2_KEY_DOWN;
        case 0x52: return PS2_KEY_UP;
        case 0x4A: return PS2_KEY_HOME;
        case 0x4D: return PS2_KEY_END;
        case 0x4B: return PS2_KEY_PGUP;
        case 0x4E: return PS2_KEY_PGDN;
        default:   return 0;
    }
}

static char hid_usage_to_ascii(uint8_t usage, int shift, int ctrl, int altgr)
{
    char c = hid_usage_plain(usage, shift, ctrl, altgr);
    if (usage >= 0x4A && usage <= 0x52 && usage != 0x4C) return ps2_mod_cursor(c, shift, ctrl);
    if (!ctrl || altgr) return c;
    return c == '+' || c == '=' ? (char)0x80 : c == '-' ? (char)0x81 : c == '0' ? (char)0x82 : c; /* zoom keys */
}

static void handle_hid_report(XhciHidDev *dev)
{
    const uint8_t *r = dev->report_buf;
    if (dev->kind == HID_KEYBOARD) {
        uint8_t mod = r[0];
        int ctrl  = ((mod & 0x11u) != 0); /* Left/Right Ctrl */
        int shift = ((mod & 0x22u) != 0); /* Left/Right Shift */
        int altgr = ((mod & 0x40u) != 0); /* Right Alt (AltGr) */

        if (dev->repeat_usage != 0) {
            int kept = 0;
            for (int i = 0; i < 6; ++i) {
                if (r[2 + i] == dev->repeat_usage) {
                    kept = 1;
                    break;
                }
            }
            if (!kept || ctrl) {
                dev->repeat_usage = 0;
            } else {
                dev->repeat_mod = mod;
            }
        }

        for (int i = 0; i < 6; ++i) {
            uint8_t code = r[2 + i];
            if (code == 0) continue;
            int already = 0;
            for (int j = 0; j < 6; ++j) {
                if (dev->prev_keys[j] == code) {
                    already = 1;
                    break;
                }
            }
            if (!already) {
                char ch = hid_usage_to_ascii(code, shift, ctrl, altgr);
                if (ch) {
                    ps2_inject_key(ch);
                    if (!ctrl) {
                        dev->repeat_usage = code;
                        dev->repeat_mod = mod;
                        dev->repeat_next_ms = timer_uptime_ms() + USB_REPEAT_DELAY_MS;
                    }
                }
            }
        }
        kmemcpy(dev->prev_keys, r + 2, 6);
    } else if (dev->kind == HID_MOUSE) {
        uint8_t buttons = (uint8_t)(r[0] & 0x07u);
        int8_t  dx      = (int8_t)r[1];
        int8_t  dy      = (int8_t)r[2];
        ps2_inject_mouse((int32_t)dx, (int32_t)dy, buttons);
        if (dev->max_pkt >= 4) {
            int8_t dz = (int8_t)r[3];
            if (dz != 0)
                ps2_inject_mouse_wheel((dz > 0) ? 1 : -1);
        }
    } else if (dev->kind == HID_TABLET && dev->max_pkt >= 5) {
        uint8_t  buttons = (uint8_t)(r[0] & 0x07u);
        uint16_t ax      = (uint16_t)(r[1] | ((uint16_t)r[2] << 8));
        uint16_t ay      = (uint16_t)(r[3] | ((uint16_t)r[4] << 8));
        ps2_inject_mouse_abs((int32_t)ax, (int32_t)ay,
                             (int32_t)(dev->abs_max_x ? dev->abs_max_x : 32767u),
                             (int32_t)(dev->abs_max_y ? dev->abs_max_y : 32767u),
                             buttons);
        if (dev->max_pkt >= 6) {
            int8_t dz = (int8_t)r[5];
            if (dz != 0)
                ps2_inject_mouse_wheel((dz > 0) ? 1 : -1);
        }
    }
}

/* ---- plugging in and out ---- */
static int port_connected(uint32_t p)
{
    return (int)(x_read32(g_op, 0x400u + (p - 1u) * 0x10u) & 1u);
}

static void port_attach(uint32_t p)
{
    PortState *ps = &g_ports[p];
    ps->due_ms = 0;
    if (!port_connected(p)) return;
    kmemset(&g_new, 0, sizeof(g_new));
    int rc = setup_usb_port(p);
    if (rc == 1) msc_probe_after_enum();
    if (rc < 0) {
        if (g_new.slot_id) release_device(&g_new);
        if (++ps->tries < 3) { ps->due_ms = timer_uptime_ms() + 200u; return; }
        serial_printf("[xHCI] Port %u: device not supported\n", (unsigned)p);
    }
    ps->attached = 1;
}

static void port_detach(uint32_t p)
{
    g_ports[p].attached = 0;
    for (int i = 0; i < XHCI_MAX_HID; ++i) {
        if (!g_hids[i].active || g_hids[i].port_id != p) continue;
        g_hids[i].active = 0;
        release_device(&g_hids[i]);
        g_hid_count--;
        serial_printf("[xHCI] Input device on port %u removed\n", (unsigned)p);
    }
    g_has_kbd = g_has_mouse = 0;
    for (int i = 0; i < XHCI_MAX_HID; ++i) {
        if (!g_hids[i].active) continue;
        if (g_hids[i].kind == HID_KEYBOARD) g_has_kbd = 1; else g_has_mouse = 1;
    }
    for (int i = 0; i < XHCI_MAX_MSC; ++i) {
        if (!g_mscs[i].slot_id || g_mscs[i].ctl.port_id != p) continue;
        uint64_t fl = irq_save();
        XhciHidDev d = g_mscs[i].ctl;
        kmemset(&g_mscs[i], 0, sizeof(g_mscs[i]));
        irq_restore(fl);
        release_device(&d);
        serial_printf("[USB-MSC] Stick %d on port %u removed\n", i + 1, (unsigned)p);
    }
}

/* Called from the desktop loop: looks at the ports four times a second. */
static void ports_scan(void)
{
    uint64_t now = timer_uptime_ms();
    if (now - g_scan_ms < 250u) return;
    g_scan_ms = now;
    for (uint32_t p = 1; p <= g_max_ports && p < 256u; ++p) {
        uint32_t off = 0x400u + (p - 1u) * 0x10u;
        uint32_t sc = x_read32(g_op, off);
        PortState *ps = &g_ports[p];
        if (sc == 0xFFFFFFFFu) return; /* controller gone */
        if (sc & (1u << 17)) {         /* connection changed, maybe twice between two looks */
            x_write32(g_op, off, (sc & 0x0E01C3E0u) | (1u << 17));
            if (ps->attached) port_detach(p);
            ps->tries = 0;
            ps->due_ms = (sc & 1u) ? now + 200u : 0; /* let the contacts settle */
        } else if (!(sc & 1u)) {
            if (ps->attached) port_detach(p);
            ps->due_ms = 0;
        } else if (ps->due_ms && now >= ps->due_ms) {
            port_attach(p);
        }
    }
}

int xhci_init(void)
{
    g_xhci_ready = 0;
    g_hid_count = 0;
    g_has_kbd = 0;
    g_has_mouse = 0;

    const PciDevice *dev = pci_find_class(0x0C, 0x03, 0x30);
    if (!dev) {
        serial_puts("[xHCI] No USB 3.0 xHCI controller found\n");
        return -1;
    }

    pci_enable_bus_master(dev);
    uint64_t bar0 = pci_get_bar(dev, 0, 0);
    if (!bar0)
        return -1;

    uint64_t mmio_virt = vmm_map_mmio(bar0, 0x10000);
    if (!mmio_virt)
        return -1;
    g_cap = (volatile uint8_t *)(uintptr_t)mmio_virt;

    uint8_t cap_len    = *(volatile uint8_t *)(g_cap + 0x00);
    uint32_t hcsparams1 = x_read32(g_cap, 0x04);
    uint32_t hcsparams2 = x_read32(g_cap, 0x08);
    uint32_t hccparams1 = x_read32(g_cap, 0x10);
    uint32_t dboff      = x_read32(g_cap, 0x14) & ~0x3u;
    uint32_t rtsoff     = x_read32(g_cap, 0x18) & ~0x1Fu;

    g_op = g_cap + cap_len;
    g_rt = g_cap + rtsoff;
    g_db = (volatile uint32_t *)(g_cap + dboff);

    g_max_slots = hcsparams1 & 0xFFu;
    g_max_ports = (hcsparams1 >> 24) & 0xFFu;
    g_ctx_size  = (hccparams1 & (1u << 2)) ? 64u : 32u;

    /* Halt & Reset xHCI controller */
    x_write32(g_op, 0x00, x_read32(g_op, 0x00) & ~1u);
    for (int i = 0; i < 100000 && !(x_read32(g_op, 0x04) & 1u); ++i)
        spin_delay(50);

    x_write32(g_op, 0x00, x_read32(g_op, 0x00) | (1u << 1)); /* HCRST */
    for (int i = 0; i < 200000; ++i) {
        if ((x_read32(g_op, 0x00) & (1u << 1)) == 0 && (x_read32(g_op, 0x04) & (1u << 11)) == 0)
            break;
        spin_delay(50);
    }

    uint64_t dma_phys = pmm_alloc_pages(4); /* DCBAA + CmdRing + EvRing/ERST + Scratch */
    if (!dma_phys)
        return -1;
    uint8_t *dma_virt = (uint8_t *)(uintptr_t)phys_to_virt(dma_phys);

    g_dcbaa_phys = dma_phys;
    g_dcbaa_virt = (uint64_t *)dma_virt;
    g_cmd_phys   = dma_phys + 4096;
    g_cmd_ring   = (XhciTrb *)(dma_virt + 4096);
    g_ev_phys    = dma_phys + 8192;
    g_ev_ring    = (XhciTrb *)(dma_virt + 8192);
    g_cmd_idx = 0; g_cmd_pcs = 1;
    g_ev_idx  = 0; g_ev_pcs  = 1;

    uint32_t max_scratch = (((hcsparams2 >> 21) & 0x1Fu) << 5) | ((hcsparams2 >> 27) & 0x1Fu);
    if (max_scratch > 0) {
        if (max_scratch > 32) max_scratch = 32;
        uint64_t sp_arr_phys = dma_phys + 12288;
        uint64_t *sp_arr_virt = (uint64_t *)(dma_virt + 12288);
        for (uint32_t i = 0; i < max_scratch; ++i)
            sp_arr_virt[i] = pmm_alloc_page();
        g_dcbaa_virt[0] = sp_arr_phys;
    }

    uint32_t en_slots = (g_max_slots > 16) ? 16 : g_max_slots;
    x_write32(g_op, 0x38, en_slots);        /* CONFIG */
    x_write64(g_op, 0x30, g_dcbaa_phys);    /* DCBAAP */
    x_write64(g_op, 0x18, g_cmd_phys | 1u); /* CRCR */

    /* Event Ring Segment Table */
    uint64_t erst_phys = dma_phys + 10240;
    XhciErstEntry *erst = (XhciErstEntry *)(dma_virt + 10240);
    erst[0].base = g_ev_phys;
    erst[0].size = XHCI_RING_TRBS;
    erst[0].rsvd = 0;

    x_write32(g_rt, 0x20 + 0x08, 1); /* ERSTSZ = 1 */
    x_write64(g_rt, 0x20 + 0x18, g_ev_phys);
    x_write64(g_rt, 0x20 + 0x10, erst_phys);
    x_write32(g_rt, 0x20 + 0x00, 0); /* Polling mode */

    /* Run controller */
    x_write32(g_op, 0x00, x_read32(g_op, 0x00) | 1u);
    for (int i = 0; i < 100000 && (x_read32(g_op, 0x04) & 1u); ++i)
        spin_delay(50);

    g_xhci_ready = 1;
    spin_delay(2000000); /* give the ports time to report what is plugged in */
    for (uint32_t p = 1; p <= g_max_ports; ++p) {
        uint32_t off = 0x400u + (p - 1u) * 0x10u;
        uint32_t sc = x_read32(g_op, off);
        if (sc & (1u << 17)) x_write32(g_op, off, (sc & 0x0E01C3E0u) | (1u << 17));
        port_attach(p);
    }

    serial_printf("[xHCI] Controller online (%u ports, ctx=%uB, HID devices=%d)\n",
                  (unsigned)g_max_ports, (unsigned)g_ctx_size, g_hid_count);
    return 0;
}

static void dispatch_hid_transfer(uint8_t slot, uint32_t cc)
{
    if (cc != 1u && cc != 13u)
        return;
    for (int i = 0; i < XHCI_MAX_HID; ++i) {
        if (g_hids[i].active && g_hids[i].slot_id == slot) {
            handle_hid_report(&g_hids[i]);
            queue_intr_trb(&g_hids[i]);
            break;
        }
    }
}

static void xhci_kbd_repeat_tick(void)
{
    uint64_t now = timer_uptime_ms();
    for (int i = 0; i < XHCI_MAX_HID; ++i) {
        XhciHidDev *dev = &g_hids[i];
        if (!dev->active || dev->kind != HID_KEYBOARD || dev->repeat_usage == 0)
            continue;

        int still_held = 0;
        for (int k = 0; k < 6; ++k) {
            if (dev->prev_keys[k] == dev->repeat_usage) {
                still_held = 1;
                break;
            }
        }
        if (!still_held) {
            dev->repeat_usage = 0;
            continue;
        }

        uint8_t mod = dev->repeat_mod;
        int ctrl  = ((mod & 0x11u) != 0);
        int shift = ((mod & 0x22u) != 0);
        int altgr = ((mod & 0x40u) != 0);
        if (ctrl) {
            dev->repeat_usage = 0;
            continue;
        }

        if (now >= dev->repeat_next_ms) {
            char ch = hid_usage_to_ascii(dev->repeat_usage, shift, 0, altgr);
            if (ch)
                ps2_inject_key(ch);
            dev->repeat_next_ms = now + USB_REPEAT_RATE_MS;
        }
    }
}

void xhci_poll(void)
{
    if (!g_xhci_ready || !g_ev_ring)
        return;

    uint64_t fl = irq_save();
    int processed = 0;
    while (processed < 32) {
        XhciTrb ev = g_ev_ring[g_ev_idx];
        uint32_t cyc = ev.control & 1u;
        if (cyc != g_ev_pcs)
            break;

        ++processed;
        ++g_ev_count;

        uint32_t typ  = (ev.control >> 10) & 0x3Fu;
        uint8_t  slot = (uint8_t)((ev.control >> 24) & 0xFFu);
        uint32_t cc   = (ev.status >> 24) & 0xFFu;

        g_ev_idx++;
        if (g_ev_idx >= XHCI_RING_TRBS) {
            g_ev_idx = 0;
            g_ev_pcs ^= 1u;
        }
        uint64_t erdp = g_ev_phys + (uint64_t)g_ev_idx * sizeof(XhciTrb);
        x_write64(g_rt, 0x20 + 0x18, erdp | (1u << 3));

        if (typ == TRB_TRANSFER_EVT) {
            dispatch_hid_transfer(slot, cc);
        }
    }

    irq_restore(fl);

    xhci_kbd_repeat_tick();
    ports_scan();
}

int xhci_is_ready(void)        { return g_xhci_ready; }
int xhci_hid_device_count(void){ return g_hid_count; }
int xhci_has_keyboard(void)    { return g_has_kbd; }
int xhci_has_mouse(void)       { return g_has_mouse; }
uint64_t xhci_event_count(void){ return g_ev_count; }

/* 0 = ok, 1 = the stick refused (stall, endpoint usable again), -1 = failed */
static int msc_bulk_xfer(int is_in, uint64_t buf_phys, uint32_t len)
{
    XhciTrb *ring = is_in ? g_msc.in_ring : g_msc.out_ring;
    uint64_t rphys = g_msc.ring_phys + (is_in ? 1024u : 2048u);
    uint32_t *idx = is_in ? &g_msc.in_idx : &g_msc.out_idx;
    uint32_t *pcs = is_in ? &g_msc.in_pcs : &g_msc.out_pcs;
    uint32_t dci  = is_in ? g_msc.in_dci : g_msc.out_dci;

    ring_push(ring, rphys, idx, pcs, buf_phys, len,
              (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
    ring_doorbell(g_msc.slot_id, dci);
    XhciTrb ev;
    int cc = poll_event(TRB_TRANSFER_EVT, g_msc.slot_id, &ev);
    if (cc == 1 || cc == 13) return 0;
    if (cc < 0) return -1;

    /* Halted: reset the endpoint here and in the stick, continue behind the bad request */
    uint32_t ctl = ((uint32_t)g_msc.slot_id << 24) | (dci << 16);
    if (xhci_cmd(0, 0, (TRB_RESET_EP << 10) | ctl, 0) != 0) return -1;
    if (xhci_cmd((rphys + (uint64_t)*idx * sizeof(XhciTrb)) | (*pcs & 1u), 0, (TRB_SET_DEQUEUE << 10) | ctl, 0) != 0) return -1;
    if (xhci_ctrl_xfer(&g_msc.ctl, 0x02, 1, 0, (uint16_t)((dci >> 1) | (is_in ? 0x80u : 0u)), 0, 0) != 0) return -1;
    return 1;
}

/* 0 = ok, -1 = the stick says no, -2 = no answer */
static int msc_scsi_run(const uint8_t cdb[16], uint8_t cb_len, int dir_in, void *buf, uint32_t xfer_len)
{
    UsbBotCbw *cbw = (UsbBotCbw *)g_msc.dma_virt;
    kmemset(cbw, 0, sizeof(*cbw));
    cbw->sig      = 0x43425355u;
    cbw->tag      = g_msc.next_tag++;
    cbw->xfer_len = xfer_len;
    cbw->flags    = dir_in ? 0x80u : 0x00u;
    cbw->lun      = 0;
    cbw->cb_len   = cb_len;
    kmemcpy(cbw->cb, cdb, cb_len);

    if (msc_bulk_xfer(0, g_msc.dma_phys, 31u) != 0)
        return -2;
    int refused = 0;
    if (xfer_len > 0) {
        if (!dir_in && buf) kmemcpy(g_msc.data_virt, buf, xfer_len);
        int rc = msc_bulk_xfer(dir_in, g_msc.data_phys, xfer_len);
        if (rc < 0) return -2;
        refused = rc;
        if (dir_in && buf && !rc) kmemcpy(buf, g_msc.data_virt, xfer_len);
    }
    UsbBotCsw *csw = (UsbBotCsw *)(g_msc.dma_virt + 64u);
    kmemset(csw, 0, sizeof(*csw));
    int rc = msc_bulk_xfer(1, g_msc.dma_phys + 64u, 13u);
    if (rc == 1) rc = msc_bulk_xfer(1, g_msc.dma_phys + 64u, 13u); /* once more after a stall */
    if (rc != 0)
        return -2;
    if (csw->sig != 0x53425355u || csw->tag != cbw->tag || csw->status != 0 || refused)
        return -1;
    return 0;
}

static int msc_scsi_cmd(const uint8_t cdb[16], uint8_t cb_len, int dir_in, void *buf, uint32_t xfer_len)
{
    if (!g_msc.ready || xfer_len > MSC_BUF_SECTORS * 512u) return -1;
    g_wait_port = g_msc.ctl.port_id;
    int rc = msc_scsi_run(cdb, cb_len, dir_in, buf, xfer_len);
    g_wait_port = 0;
    if (rc == -2) { /* no answer at all: the rings are out of step now, do not use it any more */
        if (port_connected(g_msc.ctl.port_id)) g_msc.problem = "antwortet nicht";
        g_msc.ready = 0;
        rc = -1;
    }
    return rc;
}

static void msc_probe_after_enum(void)
{
    if (!g_msc.ready) return;
    uint8_t cdb[16], buf[64];

    kmemset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x12u; cdb[4] = 36u; /* INQUIRY */
    if (msc_scsi_cmd(cdb, 6u, 1, buf, 36u) == 0) {
        char m[32];
        int p = 0;
        for (int i = 8; i < 32 && p < 30; ++i) {
            char c = (char)buf[i];
            if (c >= 32 && c < 127) m[p++] = c;
        }
        while (p > 0 && m[p - 1] == ' ') p--;
        m[p] = '\0';
        if (m[0]) kstrncpy(g_msc.model, m, sizeof(g_msc.model));
    }

    for (int t = 0; t < 20; ++t) {
        kmemset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x00u; /* TEST UNIT READY */
        if (msc_scsi_cmd(cdb, 6u, 1, 0, 0) == 0) break;
        kmemset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x03u; cdb[4] = 18u; /* REQUEST SENSE */
        (void)msc_scsi_cmd(cdb, 6u, 1, buf, 18u);
        spin_delay(1000000);
    }

    kmemset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x25u; /* READ CAPACITY (10) */
    if (msc_scsi_cmd(cdb, 10u, 1, buf, 8u) == 0) {
        uint32_t last_lba = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) |
                            ((uint32_t)buf[2] << 8)  | (uint32_t)buf[3];
        uint32_t bs = ((uint32_t)buf[4] << 24) | ((uint32_t)buf[5] << 16) | ((uint32_t)buf[6] << 8) | (uint32_t)buf[7];
        if (bs != 512u || last_lba == 0xFFFFFFFFu) {
            g_msc.problem = (bs != 512u) ? "Sektorgröße wird nicht unterstützt" : "größer als 2 TB";
            g_msc.ready = 0;
            serial_printf("[USB-MSC] '%s': unsupported (block size %u)\n", g_msc.model, (unsigned)bs);
            return;
        }
        g_msc.sector_count = (uint64_t)last_lba + 1ULL;
        serial_printf("[USB-MSC] Ready: '%s' (%llu MiB, %llu sectors)\n",
                      g_msc.model,
                      (unsigned long long)((g_msc.sector_count * 512ULL) / (1024ULL * 1024ULL)),
                      (unsigned long long)g_msc.sector_count);
    } else {
        g_msc.problem = "antwortet nicht (kein Medium?)";
        g_msc.ready = 0;
    }
}

int xhci_msc_ready(int i)          { return i >= 0 && i < XHCI_MAX_MSC && g_mscs[i].ready && g_mscs[i].sector_count > 0; }
int xhci_msc_present(int i)        { return i >= 0 && i < XHCI_MAX_MSC && g_mscs[i].slot_id != 0 && (g_mscs[i].sector_count > 0 || g_mscs[i].problem); }
const char *xhci_msc_problem(int i){ return g_mscs[i].problem; }
const char *xhci_msc_name(int i)   { return g_mscs[i].model; }
uint64_t xhci_msc_sectors(int i)   { return xhci_msc_ready(i) ? g_mscs[i].sector_count : 0; }

int xhci_msc_is_ready(void)
{
    for (int i = 0; i < XHCI_MAX_MSC; ++i) if (xhci_msc_ready(i)) return 1;
    return 0;
}

const char *xhci_msc_model(void)
{
    for (int i = 0; i < XHCI_MAX_MSC; ++i) if (xhci_msc_ready(i)) return g_mscs[i].model;
    return "none";
}

static int msc_rw(int i, int wr, uint64_t lba, uint32_t count, uint8_t *p)
{
    if (!xhci_msc_ready(i) || !p || count == 0 || lba + count > g_mscs[i].sector_count) return -1;
    uint64_t fl = irq_save();
    M = &g_mscs[i];
    int rc = 0;
    while (count > 0 && rc == 0) {
        uint32_t n = (count > MSC_BUF_SECTORS) ? MSC_BUF_SECTORS : count;
        uint8_t cdb[16];
        kmemset(cdb, 0, sizeof(cdb));
        cdb[0] = wr ? 0x2Au : 0x28u; /* WRITE(10) / READ(10) */
        cdb[2] = (uint8_t)(lba >> 24);
        cdb[3] = (uint8_t)(lba >> 16);
        cdb[4] = (uint8_t)(lba >> 8);
        cdb[5] = (uint8_t)lba;
        cdb[7] = (uint8_t)(n >> 8);
        cdb[8] = (uint8_t)n;
        rc = msc_scsi_cmd(cdb, 10u, !wr, p, n * 512u);
        if (rc != 0 && port_connected(g_msc.ctl.port_id)) { /* ask why, then once more */
            uint8_t sc[16], sense[18];
            kmemset(sc, 0, sizeof(sc));
            sc[0] = 0x03u; sc[4] = 18u;
            kmemset(sense, 0, sizeof(sense));
            (void)msc_scsi_cmd(sc, 6u, 1, sense, 18u);
            if ((sense[2] & 0x0Fu) != 7u) /* 7 = write protected */
                rc = msc_scsi_cmd(cdb, 10u, !wr, p, n * 512u);
        }
        lba += n;
        count -= n;
        p += n * 512u;
    }
    irq_restore(fl);
    return rc ? -1 : 0;
}

int xhci_msc_read(int i, uint64_t lba, uint32_t count, void *buf)        { return msc_rw(i, 0, lba, count, (uint8_t *)buf); }
int xhci_msc_write(int i, uint64_t lba, uint32_t count, const void *buf) { return msc_rw(i, 1, lba, count, (uint8_t *)(uintptr_t)buf); }

/* Before unplugging: let the stick empty its own buffer */
int xhci_msc_sync(int i)
{
    if (!xhci_msc_ready(i)) return -1;
    uint64_t fl = irq_save();
    uint8_t cdb[16];
    kmemset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x35u; /* SYNCHRONIZE CACHE, optional for sticks */
    M = &g_mscs[i];
    (void)msc_scsi_cmd(cdb, 10u, 0, 0, 0);
    irq_restore(fl);
    return 0;
}
