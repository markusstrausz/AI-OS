#include "net/net.h"
#include "net/tls.h"
#include "drivers/e1000.h"
#include "drivers/rtl8139.h"
#include "drivers/serial.h"
#include "drivers/timer.h"
#include "lib/kstring.h"
#include "lib/sync.h"
#include "mm/heap.h"
#include "sched/sched.h"

#define ETH_TYPE_ARP  0x0806
#define ETH_TYPE_IPV4 0x0800
#define IP_PROTO_ICMP 1
#define IP_PROTO_TCP  6
#define IP_PROTO_UDP  17

typedef struct __attribute__((packed)) {
    uint8_t  dst[6];
    uint8_t  src[6];
    uint16_t ethertype;
} EthHdr;

typedef struct __attribute__((packed)) {
    uint16_t htype;
    uint16_t ptype;
    uint8_t  hlen;
    uint8_t  plen;
    uint16_t oper;
    uint8_t  sha[6];
    uint32_t spa;
    uint8_t  tha[6];
    uint32_t tpa;
} ArpPkt;

typedef struct __attribute__((packed)) {
    uint8_t  ver_ihl;
    uint8_t  tos;
    uint16_t total_len;
    uint16_t id;
    uint16_t frag_off;
    uint8_t  ttl;
    uint8_t  proto;
    uint16_t hdr_csum;
    uint32_t src_ip;
    uint32_t dst_ip;
} Ipv4Hdr;

typedef struct __attribute__((packed)) {
    uint8_t  type;
    uint8_t  code;
    uint16_t csum;
    uint16_t id;
    uint16_t seq;
} IcmpHdr;

typedef struct __attribute__((packed)) {
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t len;
    uint16_t csum;
} UdpHdr;

typedef struct __attribute__((packed)) {
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq;
    uint32_t ack;
    uint8_t  data_off;
    uint8_t  flags;
    uint16_t window;
    uint16_t csum;
    uint16_t urgent;
} TcpHdr;

typedef struct __attribute__((packed)) {
    uint32_t src_ip;
    uint32_t dst_ip;
    uint8_t  zero;
    uint8_t  proto;
    uint16_t length;
} PseudoHdr;

#define TCP_FIN 0x01
#define TCP_SYN 0x02
#define TCP_RST 0x04
#define TCP_PSH 0x08
#define TCP_ACK 0x10

static inline uint16_t bswap16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static inline uint32_t bswap32(uint32_t v)
{
    return ((v & 0x000000FFu) << 24)
         | ((v & 0x0000FF00u) << 8)
         | ((v & 0x00FF0000u) >> 8)
         | ((v & 0xFF000000u) >> 24);
}

static uint16_t inet_csum_add(uint32_t sum, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    while (len > 1) {
        sum += (uint32_t)(p[0] | (p[1] << 8));
        p += 2;
        len -= 2;
    }
    if (len == 1)
        sum += (uint32_t)p[0];
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)(~sum);
}

static uint16_t inet_csum(const void *data, size_t len)
{
    return inet_csum_add(0, data, len);
}

static uint16_t tcp_udp_csum(uint32_t src_ip_be, uint32_t dst_ip_be, uint8_t proto,
                             const void *seg, size_t len)
{
    PseudoHdr ph;
    ph.src_ip = src_ip_be;
    ph.dst_ip = dst_ip_be;
    ph.zero   = 0;
    ph.proto  = proto;
    ph.length = bswap16((uint16_t)len);

    uint32_t sum = 0;
    const uint8_t *p = (const uint8_t *)&ph;
    for (size_t i = 0; i < sizeof(ph); i += 2)
        sum += (uint32_t)(p[i] | (p[i + 1] << 8));

    return inet_csum_add(sum, seg, len);
}

/* --- Unified NIC Dispatch (Intel e1000 or Realtek RTL8139) --- */
typedef enum { NIC_NONE = 0, NIC_E1000 = 1, NIC_RTL8139 = 2 } NicKind;
static NicKind g_nic = NIC_NONE;
static uint8_t g_my_mac[6];

static int nic_send(const void *data, uint16_t len)
{
    if (g_nic == NIC_E1000)   return e1000_send(data, len);
    if (g_nic == NIC_RTL8139) return rtl8139_send(data, len);
    return -1;
}

static int nic_poll_rx(void *buf, uint16_t max_len)
{
    if (g_nic == NIC_E1000)   return e1000_poll_rx(buf, max_len);
    if (g_nic == NIC_RTL8139) return rtl8139_poll_rx(buf, max_len);
    return 0;
}

static uint64_t nic_tx_cnt(void)
{
    if (g_nic == NIC_E1000)   return e1000_tx_packets();
    if (g_nic == NIC_RTL8139) return rtl8139_tx_packets();
    return 0;
}

static uint64_t nic_rx_cnt(void)
{
    if (g_nic == NIC_E1000)   return e1000_rx_packets();
    if (g_nic == NIC_RTL8139) return rtl8139_rx_packets();
    return 0;
}

/* --- Network Config & ARP Cache --- */
typedef struct {
    uint32_t ip;
    uint8_t  mac[6];
    int      valid;
} ArpEntry;

#define ARP_CACHE_SZ 8
static ArpEntry g_arp[ARP_CACHE_SZ];
static uint32_t g_my_ip  = 0x0A00020Fu; /* 10.0.2.15 fallback */
static uint32_t g_gw_ip  = 0x0A000202u; /* 10.0.2.2 */
static uint32_t g_dns_ip = 0x0A000203u; /* 10.0.2.3 */
static uint32_t g_mask   = 0xFFFFFF00u; /* 255.255.255.0 */
static int      g_dhcp_ok = 0;
static uint16_t g_ip_id = 1;

/* ICMP state */
static volatile int      g_ping_got = 0;
static volatile uint16_t g_ping_wait_seq = 0;
static volatile uint8_t  g_ping_ttl = 0;

/* DHCP state */
static volatile int      g_dhcp_stage = 0; /* 0=idle, 1=wait_offer, 2=got_offer, 3=wait_ack, 4=got_ack */
static uint32_t          g_dhcp_offer_ip = 0;
static uint32_t          g_dhcp_srv_ip   = 0;
static uint32_t          g_dhcp_mask     = 0;
static uint32_t          g_dhcp_gw       = 0;
static uint32_t          g_dhcp_dns      = 0;

/* DNS state */
static volatile int      g_dns_got = 0; /* 0=wait, 1=ok, -1=error */
static uint16_t          g_dns_wait_id = 0;
static uint32_t          g_dns_result_ip = 0;

typedef struct {
    int      used;
    uint8_t  proto;    /* 0=any, 1=ICMP, 6=TCP, 17=UDP */
    uint8_t  action;   /* NET_FW_ACTION_ALLOW / NET_FW_ACTION_DROP */
    uint16_t dst_port; /* 0=any */
    uint32_t src_ip;
    uint32_t src_mask; /* 0=any */
} FwRule;

static FwRule       g_fw_rules[NET_FW_MAX_RULES];
static NetDiagStats g_net_diag;
static Spinlock     g_fw_lock = {0};

static int fw_check_inbound(uint8_t proto, uint32_t src_ip, uint16_t dst_port)
{
    uint64_t fl = spinlock_acquire(&g_fw_lock);
    for (int i = 0; i < NET_FW_MAX_RULES; ++i) {
        const FwRule *r = &g_fw_rules[i];
        if (!r->used) continue;
        if (r->proto != 0 && r->proto != proto) continue;
        if (r->src_mask != 0 && (src_ip & r->src_mask) != (r->src_ip & r->src_mask)) continue;
        if (r->dst_port != 0 && r->dst_port != dst_port) continue;
        int action = r->action;
        if (action == NET_FW_ACTION_DROP) ++g_net_diag.fw_dropped;
        else ++g_net_diag.fw_allowed;
        spinlock_release(&g_fw_lock, fl);
        return action;
    }
    ++g_net_diag.fw_allowed;
    spinlock_release(&g_fw_lock, fl);
    return NET_FW_ACTION_ALLOW;
}

int net_fw_add_rule(uint8_t proto, uint32_t src_ip, uint32_t src_mask, uint16_t dst_port, uint8_t action)
{
    uint64_t fl = spinlock_acquire(&g_fw_lock);
    for (int i = 0; i < NET_FW_MAX_RULES; ++i) {
        if (!g_fw_rules[i].used) {
            g_fw_rules[i].used     = 1;
            g_fw_rules[i].proto    = proto;
            g_fw_rules[i].action   = action ? NET_FW_ACTION_DROP : NET_FW_ACTION_ALLOW;
            g_fw_rules[i].dst_port = dst_port;
            g_fw_rules[i].src_ip   = src_ip;
            g_fw_rules[i].src_mask = src_mask;
            spinlock_release(&g_fw_lock, fl);
            return i;
        }
    }
    spinlock_release(&g_fw_lock, fl);
    return -1;
}

void net_fw_clear(void)
{
    uint64_t fl = spinlock_acquire(&g_fw_lock);
    kmemset(g_fw_rules, 0, sizeof(g_fw_rules));
    spinlock_release(&g_fw_lock, fl);
}

void net_get_diag(NetDiagStats *out)
{
    if (!out) return;
    uint64_t fl = spinlock_acquire(&g_fw_lock);
    *out = g_net_diag;
    spinlock_release(&g_fw_lock, fl);
}

/* NTP state */
static volatile int      g_ntp_got = 0;
static uint64_t          g_ntp_epoch_sec = 0;
static uint64_t          g_ntp_sync_ms   = 0;
static volatile uint32_t g_ntp_wait_ip = 0;

/* Multi-socket TCP state */
#define MAX_TCP_SOCKETS 16
#define TCP_RX_CAP      65535
#define TCP_MSS         1460

typedef enum {
    TCP_CLOSED = 0,
    TCP_LISTEN,
    TCP_SYN_SENT,
    TCP_SYN_RECV,
    TCP_ESTABLISHED,
    TCP_FIN_WAIT
} TcpState;

typedef struct {
    int               used;
    volatile TcpState state;
    uint32_t          dst_ip;
    uint16_t          src_port;
    uint16_t          dst_port;
    uint32_t          snd_nxt;
    volatile uint32_t snd_una;
    volatile uint16_t snd_wnd;
    uint32_t          rcv_nxt;
    uint8_t          *rx_buf;
    size_t            rx_head;
    size_t            rx_tail;
    volatile size_t   rx_count;
    volatile int      fin_seen;
    volatile int      rst_seen;
    int               listen_parent;
} TcpSocket;

static TcpSocket g_socks[MAX_TCP_SOCKETS];
static uint16_t  g_ephem_port = 49200;
static Spinlock  g_tcp_lock = {0};

static void arp_learn(uint32_t ip_host, const uint8_t mac[6])
{
    if (ip_host == 0) return;
    for (int i = 0; i < ARP_CACHE_SZ; ++i) {
        if (g_arp[i].valid && g_arp[i].ip == ip_host) {
            kmemcpy(g_arp[i].mac, mac, 6);
            return;
        }
    }
    for (int i = 0; i < ARP_CACHE_SZ; ++i) {
        if (!g_arp[i].valid) {
            g_arp[i].valid = 1;
            g_arp[i].ip = ip_host;
            kmemcpy(g_arp[i].mac, mac, 6);
            return;
        }
    }
    g_arp[0].ip = ip_host;
    kmemcpy(g_arp[0].mac, mac, 6);
}

static int arp_lookup(uint32_t ip_host, uint8_t mac_out[6])
{
    for (int i = 0; i < ARP_CACHE_SZ; ++i) {
        if (g_arp[i].valid && g_arp[i].ip == ip_host) {
            kmemcpy(mac_out, g_arp[i].mac, 6);
            return 0;
        }
    }
    return -1;
}

static void send_arp_request(uint32_t target_ip)
{
    uint8_t pkt[sizeof(EthHdr) + sizeof(ArpPkt)];
    EthHdr *eth = (EthHdr *)pkt;
    ArpPkt *arp = (ArpPkt *)(pkt + sizeof(EthHdr));

    kmemset(eth->dst, 0xFF, 6);
    kmemcpy(eth->src, g_my_mac, 6);
    eth->ethertype = bswap16(ETH_TYPE_ARP);

    arp->htype = bswap16(1);
    arp->ptype = bswap16(ETH_TYPE_IPV4);
    arp->hlen  = 6;
    arp->plen  = 4;
    arp->oper  = bswap16(1);
    kmemcpy(arp->sha, g_my_mac, 6);
    arp->spa = bswap32(g_my_ip);
    kmemset(arp->tha, 0, 6);
    arp->tpa = bswap32(target_ip);

    nic_send(pkt, sizeof(pkt));
}

static int is_loopback_ip(uint32_t ip)
{
    return (ip == 0x7F000001u) || (g_my_ip != 0 && ip == g_my_ip);
}

static int resolve_mac(uint32_t dst_ip, uint8_t mac_out[6])
{
    if (is_loopback_ip(dst_ip)) {
        kmemcpy(mac_out, g_my_mac, 6);
        return 0;
    }
    if (dst_ip == 0xFFFFFFFFu) {
        kmemset(mac_out, 0xFF, 6);
        return 0;
    }
    uint32_t hop = ((dst_ip & g_mask) == (g_my_ip & g_mask)) ? dst_ip : g_gw_ip;
    if (arp_lookup(hop, mac_out) == 0)
        return 0;

    send_arp_request(hop);
    uint64_t t0 = timer_uptime_ms();
    while (timer_uptime_ms() - t0 < 800) {
        net_poll();
        if (arp_lookup(hop, mac_out) == 0)
            return 0;
        __asm__ volatile("pause");
    }
    return -1;
}

static int send_udp(uint32_t src_ip, uint32_t dst_ip, const uint8_t *dst_mac_opt,
                    uint16_t src_port, uint16_t dst_port, const void *payload, uint16_t plen)
{
    if (sizeof(EthHdr) + sizeof(Ipv4Hdr) + sizeof(UdpHdr) + plen > 1514)
        return -1;

    uint8_t dst_mac[6];
    if (dst_mac_opt) {
        kmemcpy(dst_mac, dst_mac_opt, 6);
    } else if (resolve_mac(dst_ip, dst_mac) != 0) {
        return -2;
    }

    uint8_t pkt[1520];
    EthHdr  *eth = (EthHdr *)pkt;
    Ipv4Hdr *ip  = (Ipv4Hdr *)(pkt + sizeof(EthHdr));
    UdpHdr  *udp = (UdpHdr *)(pkt + sizeof(EthHdr) + sizeof(Ipv4Hdr));
    uint8_t *pay = (uint8_t *)(udp + 1);

    kmemcpy(eth->dst, dst_mac, 6);
    kmemcpy(eth->src, g_my_mac, 6);
    eth->ethertype = bswap16(ETH_TYPE_IPV4);

    uint16_t udp_len = (uint16_t)(sizeof(UdpHdr) + plen);
    kmemset(ip, 0, sizeof(*ip));
    ip->ver_ihl   = 0x45;
    ip->ttl       = 64;
    ip->proto     = IP_PROTO_UDP;
    ip->id        = bswap16(g_ip_id++);
    ip->total_len = bswap16((uint16_t)(sizeof(Ipv4Hdr) + udp_len));
    ip->src_ip    = bswap32(src_ip);
    ip->dst_ip    = bswap32(dst_ip);
    ip->hdr_csum  = inet_csum(ip, sizeof(Ipv4Hdr));

    udp->src_port = bswap16(src_port);
    udp->dst_port = bswap16(dst_port);
    udp->len      = bswap16(udp_len);
    udp->csum     = 0;
    if (plen > 0 && payload)
        kmemcpy(pay, payload, plen);
    udp->csum = tcp_udp_csum(ip->src_ip, ip->dst_ip, IP_PROTO_UDP, udp, udp_len);
    if (udp->csum == 0) udp->csum = 0xFFFFu;

    return nic_send(pkt, (uint16_t)(sizeof(EthHdr) + sizeof(Ipv4Hdr) + udp_len));
}

static void handle_tcp_rx(uint32_t src_ip, const uint8_t *seg, size_t len);

static uint16_t sock_rcv_wnd(const TcpSocket *s)
{
    if (!s || !s->rx_buf) return 8192;
    size_t avail = (s->rx_count < TCP_RX_CAP) ? (TCP_RX_CAP - s->rx_count) : 0;
    if (avail > 65535u) avail = 65535u;
    return (uint16_t)avail;
}

static int send_tcp_seg_w(uint32_t dst_ip, const uint8_t dst_mac[6], uint16_t src_port,
                          uint16_t dst_port, uint32_t seq, uint32_t ack, uint8_t flags,
                          uint16_t window, const void *payload, uint16_t plen)
{
    if (sizeof(EthHdr) + sizeof(Ipv4Hdr) + sizeof(TcpHdr) + plen > 1514)
        return -1;

    uint8_t pkt[1520];
    EthHdr  *eth = (EthHdr *)pkt;
    Ipv4Hdr *ip  = (Ipv4Hdr *)(pkt + sizeof(EthHdr));
    TcpHdr  *tcp = (TcpHdr *)(pkt + sizeof(EthHdr) + sizeof(Ipv4Hdr));
    uint8_t *pay = (uint8_t *)(tcp + 1);

    kmemcpy(eth->dst, dst_mac, 6);
    kmemcpy(eth->src, g_my_mac, 6);
    eth->ethertype = bswap16(ETH_TYPE_IPV4);

    /* SYN segments carry an MSS option; without it peers fall back to 536 bytes */
    static const uint8_t mss_opt[4] = { 2, 4, TCP_MSS >> 8, TCP_MSS & 0xFF };
    uint16_t hdr_len = sizeof(TcpHdr);
    if (flags & TCP_SYN) {
        kmemcpy(pay, mss_opt, sizeof(mss_opt));
        pay += sizeof(mss_opt);
        hdr_len += sizeof(mss_opt);
        if (plen > 1000) return -1;
    }

    uint16_t tcp_len = (uint16_t)(hdr_len + plen);
    kmemset(ip, 0, sizeof(*ip));
    ip->ver_ihl   = 0x45;
    ip->ttl       = 64;
    ip->proto     = IP_PROTO_TCP;
    ip->id        = bswap16(g_ip_id++);
    ip->total_len = bswap16((uint16_t)(sizeof(Ipv4Hdr) + tcp_len));
    ip->src_ip    = bswap32(is_loopback_ip(dst_ip) ? dst_ip : g_my_ip);
    ip->dst_ip    = bswap32(dst_ip);
    ip->hdr_csum  = inet_csum(ip, sizeof(Ipv4Hdr));

    kmemset(tcp, 0, sizeof(*tcp));
    tcp->src_port = bswap16(src_port);
    tcp->dst_port = bswap16(dst_port);
    tcp->seq      = bswap32(seq);
    tcp->ack      = bswap32(ack);
    tcp->data_off = (uint8_t)((hdr_len / 4u) << 4);
    tcp->flags    = flags;
    tcp->window   = bswap16(window);
    if (plen > 0 && payload)
        kmemcpy(pay, payload, plen);
    tcp->csum = tcp_udp_csum(ip->src_ip, ip->dst_ip, IP_PROTO_TCP, tcp, tcp_len);

    if (is_loopback_ip(dst_ip)) {
        handle_tcp_rx(dst_ip, (const uint8_t *)tcp, tcp_len);
        return 0;
    }

    return nic_send(pkt, (uint16_t)(sizeof(EthHdr) + sizeof(Ipv4Hdr) + tcp_len));
}

static int send_tcp_seg(uint32_t dst_ip, const uint8_t dst_mac[6], uint16_t src_port,
                        uint16_t dst_port, uint32_t seq, uint32_t ack, uint8_t flags,
                        const void *payload, uint16_t plen)
{
    return send_tcp_seg_w(dst_ip, dst_mac, src_port, dst_port, seq, ack, flags, 8192, payload, plen);
}

static void handle_arp(const uint8_t *payload, size_t len)
{
    if (len < sizeof(ArpPkt))
        return;
    const ArpPkt *arp = (const ArpPkt *)payload;
    uint16_t oper = bswap16(arp->oper);
    uint32_t spa  = bswap32(arp->spa);
    uint32_t tpa  = bswap32(arp->tpa);

    arp_learn(spa, arp->sha);

    if (oper == 1 && g_my_ip != 0 && tpa == g_my_ip) {
        uint8_t pkt[sizeof(EthHdr) + sizeof(ArpPkt)];
        EthHdr *eth = (EthHdr *)pkt;
        ArpPkt *rep = (ArpPkt *)(pkt + sizeof(EthHdr));

        kmemcpy(eth->dst, arp->sha, 6);
        kmemcpy(eth->src, g_my_mac, 6);
        eth->ethertype = bswap16(ETH_TYPE_ARP);

        rep->htype = bswap16(1);
        rep->ptype = bswap16(ETH_TYPE_IPV4);
        rep->hlen  = 6;
        rep->plen  = 4;
        rep->oper  = bswap16(2);
        kmemcpy(rep->sha, g_my_mac, 6);
        rep->spa = bswap32(g_my_ip);
        kmemcpy(rep->tha, arp->sha, 6);
        rep->tpa = arp->spa;
        nic_send(pkt, sizeof(pkt));
    }
}

static void handle_dhcp_rx(const uint8_t *msg, size_t len)
{
    if (len < 240) return;
    if (msg[0] != 2) return; /* BOOTREPLY */
    uint32_t xid = ((uint32_t)msg[4] << 24) | ((uint32_t)msg[5] << 16)
                 | ((uint32_t)msg[6] << 8) | msg[7];
    if (xid != 0x41495331u) return;

    uint32_t yiaddr = ((uint32_t)msg[16] << 24) | ((uint32_t)msg[17] << 16)
                    | ((uint32_t)msg[18] << 8) | msg[19];
    if (msg[236] != 99 || msg[237] != 130 || msg[238] != 83 || msg[239] != 99)
        return;

    uint8_t msg_type = 0;
    uint32_t mask = 0, gw = 0, dns = 0, srv = 0;
    size_t i = 240;
    while (i < len) {
        uint8_t opt = msg[i++];
        if (opt == 0) continue;
        if (opt == 255) break;
        if (i >= len) break;
        uint8_t olen = msg[i++];
        if (i + olen > len) break;

        if (opt == 53 && olen >= 1) msg_type = msg[i];
        else if (opt == 1 && olen >= 4)
            mask = ((uint32_t)msg[i] << 24) | ((uint32_t)msg[i+1] << 16) | ((uint32_t)msg[i+2] << 8) | msg[i+3];
        else if (opt == 3 && olen >= 4)
            gw   = ((uint32_t)msg[i] << 24) | ((uint32_t)msg[i+1] << 16) | ((uint32_t)msg[i+2] << 8) | msg[i+3];
        else if (opt == 6 && olen >= 4)
            dns  = ((uint32_t)msg[i] << 24) | ((uint32_t)msg[i+1] << 16) | ((uint32_t)msg[i+2] << 8) | msg[i+3];
        else if (opt == 54 && olen >= 4)
            srv  = ((uint32_t)msg[i] << 24) | ((uint32_t)msg[i+1] << 16) | ((uint32_t)msg[i+2] << 8) | msg[i+3];

        i += olen;
    }

    if (msg_type == 2 && g_dhcp_stage == 1 && yiaddr != 0) {
        g_dhcp_offer_ip = yiaddr;
        g_dhcp_mask = mask ? mask : 0xFFFFFF00u;
        g_dhcp_gw   = gw;
        g_dhcp_dns  = dns;
        g_dhcp_srv_ip = srv;
        g_dhcp_stage = 2;
    } else if (msg_type == 5 && g_dhcp_stage == 3) {
        if (yiaddr) g_dhcp_offer_ip = yiaddr;
        if (mask)   g_dhcp_mask = mask;
        if (gw)     g_dhcp_gw   = gw;
        if (dns)    g_dhcp_dns  = dns;
        g_dhcp_stage = 4;
    }
}

static size_t skip_dns_name(const uint8_t *pkt, size_t len, size_t off)
{
    while (off < len) {
        uint8_t c = pkt[off];
        if (c == 0)
            return off + 1;
        if ((c & 0xC0u) == 0xC0u)
            return (off + 2 <= len) ? off + 2 : len;
        off += 1u + c;
    }
    return len;
}

static void handle_dns_rx(const uint8_t *pkt, size_t len)
{
    if (len < 12) return;
    uint16_t id = (uint16_t)((pkt[0] << 8) | pkt[1]);
    if (id != g_dns_wait_id) return;

    uint8_t rcode = (uint8_t)(pkt[3] & 0x0Fu);
    if (rcode != 0) {
        g_dns_got = -1;
        return;
    }

    uint16_t qdcount = (uint16_t)((pkt[4] << 8) | pkt[5]);
    uint16_t ancount = (uint16_t)((pkt[6] << 8) | pkt[7]);
    size_t off = 12;

    for (uint16_t q = 0; q < qdcount && off < len; ++q) {
        off = skip_dns_name(pkt, len, off);
        if (off + 4 > len) { g_dns_got = -1; return; }
        off += 4;
    }

    for (uint16_t a = 0; a < ancount && off + 10 <= len; ++a) {
        off = skip_dns_name(pkt, len, off);
        if (off + 10 > len) break;
        uint16_t rtype  = (uint16_t)((pkt[off] << 8) | pkt[off + 1]);
        uint16_t rclass = (uint16_t)((pkt[off + 2] << 8) | pkt[off + 3]);
        uint16_t rdlen  = (uint16_t)((pkt[off + 8] << 8) | pkt[off + 9]);
        off += 10;
        if (off + rdlen > len) break;
        if (rtype == 1 && rclass == 1 && rdlen == 4) {
            g_dns_result_ip = ((uint32_t)pkt[off] << 24)
                            | ((uint32_t)pkt[off + 1] << 16)
                            | ((uint32_t)pkt[off + 2] << 8)
                            | (uint32_t)pkt[off + 3];
            g_dns_got = 1;
            return;
        }
        off += rdlen;
    }
    g_dns_got = -1;
}

static void handle_tcp_rx(uint32_t src_ip, const uint8_t *seg, size_t len)
{
    if (len < sizeof(TcpHdr)) return;
    const TcpHdr *tcp = (const TcpHdr *)seg;
    uint16_t sport = bswap16(tcp->src_port);
    uint16_t dport = bswap16(tcp->dst_port);

    TcpSocket *s = 0;
    for (int i = 0; i < MAX_TCP_SOCKETS; ++i) {
        if (g_socks[i].used && g_socks[i].state != TCP_CLOSED &&
            g_socks[i].state != TCP_LISTEN &&
            g_socks[i].dst_ip == src_ip && g_socks[i].dst_port == sport &&
            g_socks[i].src_port == dport) {
            s = &g_socks[i];
            break;
        }
    }

    uint8_t doff = (uint8_t)((tcp->data_off >> 4) * 4u);
    if (doff < 20 || doff > len) return;

    uint32_t seq = bswap32(tcp->seq);
    uint32_t ack = bswap32(tcp->ack);
    uint8_t flags = tcp->flags;

    if (!s && (flags & TCP_SYN) && !(flags & TCP_ACK)) {
        int lidx = -1;
        for (int i = 0; i < MAX_TCP_SOCKETS; ++i) {
            if (g_socks[i].used && g_socks[i].state == TCP_LISTEN && g_socks[i].src_port == dport) {
                lidx = i;
                break;
            }
        }
        if (lidx < 0) return;

        uint8_t *rx = (uint8_t *)kmalloc(TCP_RX_CAP);
        if (!rx) return;

        uint64_t fl = spinlock_acquire(&g_tcp_lock);
        int cidx = -1;
        for (int i = 0; i < MAX_TCP_SOCKETS; ++i) {
            if (!g_socks[i].used) { cidx = i; break; }
        }
        if (cidx < 0) {
            spinlock_release(&g_tcp_lock, fl);
            kfree(rx);
            return;
        }
        uint32_t sseq = 0x20001000u + ((uint32_t)timer_uptime_ms() << 7) + ((uint32_t)cidx << 16);
        TcpSocket *cs = &g_socks[cidx];
        kmemset(cs, 0, sizeof(*cs));
        cs->used          = 1;
        cs->state         = TCP_SYN_RECV;
        cs->dst_ip        = src_ip;
        cs->src_port      = dport;
        cs->dst_port      = sport;
        cs->snd_una       = sseq;
        cs->snd_nxt       = sseq + 1u;
        cs->rcv_nxt       = seq + 1u;
        cs->rx_buf        = rx;
        cs->listen_parent = lidx;
        spinlock_release(&g_tcp_lock, fl);

        uint8_t dmac[6];
        if (resolve_mac(src_ip, dmac) == 0) {
            (void)send_tcp_seg(src_ip, dmac, dport, sport, sseq, cs->rcv_nxt, TCP_SYN | TCP_ACK, 0, 0);
        }
        return;
    }

    if (!s) return;

    uint16_t peer_win = bswap16(tcp->window);
    if (peer_win > 0)
        s->snd_wnd = peer_win;

    if (flags & TCP_ACK) {
        if ((int32_t)(ack - s->snd_una) > 0 && (int32_t)(s->snd_nxt - ack) >= 0)
            s->snd_una = ack;
    }

    if (flags & TCP_RST) {
        s->rst_seen = 1;
        s->state = TCP_CLOSED;
        return;
    }

    if (s->state == TCP_SYN_RECV && (flags & TCP_ACK)) {
        s->state = TCP_ESTABLISHED;
        /* Intentional fallthrough if payload is piggybacked on final ACK */
    }

    if (s->state == TCP_SYN_SENT && ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK))) {
        s->rcv_nxt = seq + 1u;
        s->snd_una = ack;
        s->state   = TCP_ESTABLISHED;
        return;
    }

    if (s->state == TCP_ESTABLISHED || s->state == TCP_FIN_WAIT) {
        size_t plen = len - doff;
        const uint8_t *pay = seg + doff;
        if (plen > 0 && seq == s->rcv_nxt) {
            uint64_t fl = spinlock_acquire(&g_tcp_lock);
            size_t avail = (s->rx_buf) ? (TCP_RX_CAP - s->rx_count) : 0;
            size_t copy  = (plen > avail) ? avail : plen;
            for (size_t k = 0; k < copy; ++k) {
                s->rx_buf[s->rx_head] = pay[k];
                s->rx_head = (s->rx_head + 1u) % TCP_RX_CAP;
            }
            s->rx_count += copy;
            spinlock_release(&g_tcp_lock, fl);

            s->rcv_nxt += (uint32_t)copy;
            uint8_t dmac[6];
            if (resolve_mac(s->dst_ip, dmac) == 0) {
                send_tcp_seg_w(s->dst_ip, dmac, s->src_port, s->dst_port,
                               s->snd_nxt, s->rcv_nxt, TCP_ACK, sock_rcv_wnd(s), 0, 0);
            }
        } else if (plen > 0) {
            /* Duplicate or out-of-order segment: re-ACK so the peer retransmits quickly */
            uint8_t dmac[6];
            if (resolve_mac(s->dst_ip, dmac) == 0) {
                send_tcp_seg_w(s->dst_ip, dmac, s->src_port, s->dst_port,
                               s->snd_nxt, s->rcv_nxt, TCP_ACK, sock_rcv_wnd(s), 0, 0);
            }
        }
        /* A FIN only counts once every byte before it has arrived */
        if ((flags & TCP_FIN) && !s->fin_seen && seq + (uint32_t)plen == s->rcv_nxt) {
            s->rcv_nxt++;
            s->fin_seen = 1;
            uint8_t dmac[6];
            if (resolve_mac(s->dst_ip, dmac) == 0) {
                send_tcp_seg_w(s->dst_ip, dmac, s->src_port, s->dst_port,
                               s->snd_nxt, s->rcv_nxt, TCP_ACK, sock_rcv_wnd(s), 0, 0);
            }
        }
    }
}

static void handle_ipv4(const uint8_t *frame, const uint8_t *payload, size_t len)
{
    if (len < sizeof(Ipv4Hdr))
        return;
    const Ipv4Hdr *ip = (const Ipv4Hdr *)payload;
    if ((ip->ver_ihl >> 4) != 4u)
        return;
    uint8_t ihl = (uint8_t)((ip->ver_ihl & 0x0Fu) * 4u);
    uint16_t tot = bswap16(ip->total_len);
    if (ihl < 20 || ihl > len)
        return;
    if (ip->hdr_csum != 0 && inet_csum(ip, ihl) != 0) {
        ++g_net_diag.ip_bad_csum;
        return;
    }
    if (tot < len && tot >= ihl)
        len = tot;

    const EthHdr *rx_eth = (const EthHdr *)frame;
    uint32_t src_ip = bswap32(ip->src_ip);
    uint16_t fw_dport = 0;
    if (ip->proto == IP_PROTO_TCP && len >= ihl + sizeof(TcpHdr)) {
        const TcpHdr *ftcp = (const TcpHdr *)(payload + ihl);
        fw_dport = bswap16(ftcp->dst_port);
    } else if (ip->proto == IP_PROTO_UDP && len >= ihl + sizeof(UdpHdr)) {
        const UdpHdr *fudp = (const UdpHdr *)(payload + ihl);
        fw_dport = bswap16(fudp->dst_port);
    }
    if (fw_check_inbound(ip->proto, src_ip, fw_dport) == NET_FW_ACTION_DROP)
        return;
    arp_learn(src_ip, rx_eth->src);

    if (ip->proto == IP_PROTO_ICMP && len >= ihl + sizeof(IcmpHdr)) {
        const IcmpHdr *icmp = (const IcmpHdr *)(payload + ihl);
        if (icmp->type == 0 && icmp->code == 0 && bswap16(icmp->id) == 0x4149u &&
            bswap16(icmp->seq) == g_ping_wait_seq) {
            g_ping_ttl = ip->ttl;
            g_ping_got = 1;
        } else if (icmp->type == 8 && bswap32(ip->dst_ip) == g_my_ip) {
            size_t icmp_len = len - ihl;
            if (icmp_len > 1400) return;
            uint8_t reply[1500];
            EthHdr  *eth = (EthHdr *)reply;
            Ipv4Hdr *rip = (Ipv4Hdr *)(reply + sizeof(EthHdr));
            IcmpHdr *ric = (IcmpHdr *)(reply + sizeof(EthHdr) + sizeof(Ipv4Hdr));

            kmemcpy(eth->dst, rx_eth->src, 6);
            kmemcpy(eth->src, g_my_mac, 6);
            eth->ethertype = bswap16(ETH_TYPE_IPV4);

            kmemset(rip, 0, sizeof(*rip));
            rip->ver_ihl   = 0x45;
            rip->ttl       = 64;
            rip->proto     = IP_PROTO_ICMP;
            rip->id        = bswap16(g_ip_id++);
            rip->total_len = bswap16((uint16_t)(sizeof(Ipv4Hdr) + icmp_len));
            rip->src_ip    = bswap32(g_my_ip);
            rip->dst_ip    = ip->src_ip;
            rip->hdr_csum  = inet_csum(rip, sizeof(Ipv4Hdr));

            kmemcpy(ric, icmp, icmp_len);
            ric->type = 0;
            ric->csum = 0;
            ric->csum = inet_csum(ric, icmp_len);

            nic_send(reply, (uint16_t)(sizeof(EthHdr) + sizeof(Ipv4Hdr) + icmp_len));
        }
    } else if (ip->proto == IP_PROTO_UDP && len >= ihl + sizeof(UdpHdr)) {
        const UdpHdr *udp = (const UdpHdr *)(payload + ihl);
        uint16_t sport = bswap16(udp->src_port);
        uint16_t dport = bswap16(udp->dst_port);
        const uint8_t *upay = payload + ihl + sizeof(UdpHdr);
        size_t ulen = len - ihl - sizeof(UdpHdr);

        if (dport == 68 && sport == 67) {
            handle_dhcp_rx(upay, ulen);
        } else if (sport == 53) {
            handle_dns_rx(upay, ulen);
        } else if (sport == 123 && ulen >= 48) {
            if (g_ntp_wait_ip != 0 &&
                (ip->src_ip == g_ntp_wait_ip || ip->src_ip == g_gw_ip) &&
                (upay[0] & 0x38u) == 0x20u && (upay[0] & 0x07u) == 4u &&
                upay[1] != 0 && upay[1] <= 15) {
                uint32_t ntp_sec = ((uint32_t)upay[40] << 24)
                                 | ((uint32_t)upay[41] << 16)
                                 | ((uint32_t)upay[42] << 8)
                                 | (uint32_t)upay[43];
                if (ntp_sec > 2208988800u && ntp_sec < 4070908800u) {
                    g_ntp_epoch_sec = (uint64_t)ntp_sec - 2208988800ULL;
                    g_ntp_sync_ms   = timer_uptime_ms();
                    g_ntp_got       = 1;
                }
            }
        }
    } else if (ip->proto == IP_PROTO_TCP) {
        handle_tcp_rx(src_ip, payload + ihl, len - ihl);
    }
}

int net_dhcp_renew(void)
{
    if (g_nic == NIC_NONE)
        return -1;

    uint8_t msg[300];
    uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

    /* 1. DHCPDISCOVER */
    kmemset(msg, 0, sizeof(msg));
    msg[0] = 1; msg[1] = 1; msg[2] = 6;
    msg[4] = 0x41; msg[5] = 0x49; msg[6] = 0x53; msg[7] = 0x31;
    msg[10] = 0x80; /* Broadcast flag */
    kmemcpy(msg + 28, g_my_mac, 6);
    msg[236] = 99; msg[237] = 130; msg[238] = 83; msg[239] = 99;

    size_t o = 240;
    msg[o++] = 53; msg[o++] = 1; msg[o++] = 1; /* DHCPDISCOVER */
    msg[o++] = 55; msg[o++] = 3; msg[o++] = 1; msg[o++] = 3; msg[o++] = 6;
    msg[o++] = 255;

    g_dhcp_stage = 1;
    g_dhcp_offer_ip = 0;
    send_udp(0, 0xFFFFFFFFu, bcast, 68, 67, msg, (uint16_t)o);

    uint64_t t0 = timer_uptime_ms();
    while (timer_uptime_ms() - t0 < 1200 && g_dhcp_stage != 2) {
        net_poll();
        __asm__ volatile("pause");
    }
    if (g_dhcp_stage != 2) {
        g_dhcp_stage = 0;
        return -1;
    }

    /* 2. DHCPREQUEST */
    kmemset(msg, 0, sizeof(msg));
    msg[0] = 1; msg[1] = 1; msg[2] = 6;
    msg[4] = 0x41; msg[5] = 0x49; msg[6] = 0x53; msg[7] = 0x31;
    msg[10] = 0x80;
    kmemcpy(msg + 28, g_my_mac, 6);
    msg[236] = 99; msg[237] = 130; msg[238] = 83; msg[239] = 99;

    o = 240;
    msg[o++] = 53; msg[o++] = 1; msg[o++] = 3; /* DHCPREQUEST */
    msg[o++] = 50; msg[o++] = 4;
    msg[o++] = (uint8_t)(g_dhcp_offer_ip >> 24);
    msg[o++] = (uint8_t)(g_dhcp_offer_ip >> 16);
    msg[o++] = (uint8_t)(g_dhcp_offer_ip >> 8);
    msg[o++] = (uint8_t)(g_dhcp_offer_ip);
    if (g_dhcp_srv_ip) {
        msg[o++] = 54; msg[o++] = 4;
        msg[o++] = (uint8_t)(g_dhcp_srv_ip >> 24);
        msg[o++] = (uint8_t)(g_dhcp_srv_ip >> 16);
        msg[o++] = (uint8_t)(g_dhcp_srv_ip >> 8);
        msg[o++] = (uint8_t)(g_dhcp_srv_ip);
    }
    msg[o++] = 255;

    g_dhcp_stage = 3;
    send_udp(0, 0xFFFFFFFFu, bcast, 68, 67, msg, (uint16_t)o);

    t0 = timer_uptime_ms();
    while (timer_uptime_ms() - t0 < 1200 && g_dhcp_stage != 4) {
        net_poll();
        __asm__ volatile("pause");
    }
    if (g_dhcp_stage != 4) {
        g_dhcp_stage = 0;
        return -2;
    }

    g_my_ip   = g_dhcp_offer_ip;
    g_mask    = g_dhcp_mask ? g_dhcp_mask : 0xFFFFFF00u;
    g_gw_ip   = g_dhcp_gw   ? g_dhcp_gw   : ((g_my_ip & g_mask) | 1u);
    g_dns_ip  = g_dhcp_dns  ? g_dhcp_dns  : g_gw_ip;
    g_dhcp_ok = 1;
    g_dhcp_stage = 0;

    char ip_s[24], gw_s[24], dns_s[24];
    net_format_ipv4(g_my_ip, ip_s, sizeof(ip_s));
    net_format_ipv4(g_gw_ip, gw_s, sizeof(gw_s));
    net_format_ipv4(g_dns_ip, dns_s, sizeof(dns_s));
    serial_printf("[DHCP] Lease active: IP=%s GW=%s DNS=%s\n", ip_s, gw_s, dns_s);
    return 0;
}

void net_init(void)
{
    kmemset(g_arp, 0, sizeof(g_arp));
    kmemset(g_socks, 0, sizeof(g_socks));
    g_nic = NIC_NONE;
    g_dhcp_ok = 0;

    if (e1000_init() == 0) {
        g_nic = NIC_E1000;
        e1000_get_mac(g_my_mac);
    } else if (rtl8139_init() == 0) {
        g_nic = NIC_RTL8139;
        rtl8139_get_mac(g_my_mac);
    }

    if (g_nic == NIC_NONE)
        return;

    if (net_dhcp_renew() != 0) {
        g_my_ip  = 0x0A00020Fu;
        g_gw_ip  = 0x0A000202u;
        g_dns_ip = 0x0A000203u;
        g_mask   = 0xFFFFFF00u;
        serial_puts("[NET ] DHCP timed out; using static fallback 10.0.2.15/24\n");
    }
    send_arp_request(g_gw_ip);
}

void net_poll(void)
{
    if (g_nic == NIC_NONE)
        return;

    uint8_t buf[1600];
    for (int i = 0; i < 16; ++i) {
        uint64_t fl = irq_save(); /* several tasks poll the same RX ring */
        int len = nic_poll_rx(buf, sizeof(buf));
        irq_restore(fl);
        if (len <= (int)sizeof(EthHdr))
            break;
        const EthHdr *eth = (const EthHdr *)buf;
        uint16_t etype = bswap16(eth->ethertype);
        if (etype == ETH_TYPE_ARP) {
            handle_arp(buf + sizeof(EthHdr), (size_t)len - sizeof(EthHdr));
        } else if (etype == ETH_TYPE_IPV4) {
            handle_ipv4(buf, buf + sizeof(EthHdr), (size_t)len - sizeof(EthHdr));
        }
    }
}

int         net_is_ready(void)    { return g_nic != NIC_NONE; }
const char *net_driver_name(void) { return (g_nic == NIC_E1000) ? "e1000" : ((g_nic == NIC_RTL8139) ? "rtl8139" : "none"); }
int         net_dhcp_bound(void)  { return g_dhcp_ok; }

void net_get_info(uint8_t mac_out[6], uint32_t *ip_out, uint32_t *gw_out,
                  uint32_t *dns_out, uint64_t *tx_out, uint64_t *rx_out)
{
    if (mac_out) kmemcpy(mac_out, g_my_mac, 6);
    if (ip_out)  *ip_out  = g_my_ip;
    if (gw_out)  *gw_out  = g_gw_ip;
    if (dns_out) *dns_out = g_dns_ip;
    if (tx_out)  *tx_out  = nic_tx_cnt();
    if (rx_out)  *rx_out  = nic_rx_cnt();
}

int net_parse_ipv4(const char *str, uint32_t *ip_out)
{
    if (!str || !ip_out) return -1;
    uint32_t parts[4] = {0, 0, 0, 0};
    int idx = 0;
    uint32_t cur = 0;
    int digits = 0;
    for (const char *p = str; *p; ++p) {
        if (*p >= '0' && *p <= '9') {
            cur = cur * 10u + (uint32_t)(*p - '0');
            if (cur > 255u) return -1;
            digits = 1;
        } else if (*p == '.' && idx < 3 && digits) {
            parts[idx++] = cur;
            cur = 0;
            digits = 0;
        } else {
            return -1;
        }
    }
    if (idx != 3 || !digits)
        return -1;
    parts[3] = cur;
    *ip_out = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    return 0;
}

void net_format_ipv4(uint32_t ip, char *buf, uint32_t cap)
{
    ksnprintf(buf, cap, "%u.%u.%u.%u",
              (unsigned)((ip >> 24) & 0xFFu),
              (unsigned)((ip >> 16) & 0xFFu),
              (unsigned)((ip >> 8) & 0xFFu),
              (unsigned)(ip & 0xFFu));
}

int net_ping(uint32_t dst_ip, uint32_t timeout_ms, uint64_t *rtt_ms_out, uint8_t *ttl_out)
{
    if (g_nic == NIC_NONE)
        return -1;

    uint8_t dst_mac[6];
    if (resolve_mac(dst_ip, dst_mac) != 0)
        return -2;

    uint16_t seq = g_ip_id++;
    uint8_t pkt[sizeof(EthHdr) + sizeof(Ipv4Hdr) + sizeof(IcmpHdr) + 32];
    EthHdr  *eth  = (EthHdr *)pkt;
    Ipv4Hdr *ip   = (Ipv4Hdr *)(pkt + sizeof(EthHdr));
    IcmpHdr *icmp = (IcmpHdr *)(pkt + sizeof(EthHdr) + sizeof(Ipv4Hdr));
    uint8_t *pay  = (uint8_t *)(icmp + 1);

    kmemcpy(eth->dst, dst_mac, 6);
    kmemcpy(eth->src, g_my_mac, 6);
    eth->ethertype = bswap16(ETH_TYPE_IPV4);

    kmemset(ip, 0, sizeof(*ip));
    ip->ver_ihl   = 0x45;
    ip->ttl       = 64;
    ip->proto     = IP_PROTO_ICMP;
    ip->id        = bswap16(seq);
    ip->total_len = bswap16((uint16_t)(sizeof(Ipv4Hdr) + sizeof(IcmpHdr) + 32));
    ip->src_ip    = bswap32(g_my_ip);
    ip->dst_ip    = bswap32(dst_ip);
    ip->hdr_csum  = inet_csum(ip, sizeof(Ipv4Hdr));

    kmemset(icmp, 0, sizeof(*icmp));
    icmp->type = 8;
    icmp->id   = bswap16(0x4149u);
    icmp->seq  = bswap16(seq);
    for (int i = 0; i < 32; ++i)
        pay[i] = (uint8_t)('A' + (i % 26));
    icmp->csum = inet_csum(icmp, sizeof(IcmpHdr) + 32);

    g_ping_wait_seq = seq;
    g_ping_got = 0;
    uint64_t t0 = timer_uptime_ms();
    if (nic_send(pkt, sizeof(pkt)) != 0)
        return -1;

    while (timer_uptime_ms() - t0 < timeout_ms) {
        net_poll();
        if (g_ping_got) {
            if (rtt_ms_out) *rtt_ms_out = timer_uptime_ms() - t0;
            if (ttl_out)    *ttl_out    = g_ping_ttl;
            return 0;
        }
        __asm__ volatile("pause");
    }
    return -3;
}

int net_dns_resolve(const char *hostname, uint32_t *ip_out)
{
    if (!hostname || !ip_out || g_nic == NIC_NONE)
        return -1;
    if (net_parse_ipv4(hostname, ip_out) == 0)
        return 0;

    uint8_t q[256];
    kmemset(q, 0, sizeof(q));
    uint16_t qid = (uint16_t)(0x4400u + (g_ip_id++ & 0xFFu));
    q[0] = (uint8_t)(qid >> 8);
    q[1] = (uint8_t)(qid & 0xFFu);
    q[2] = 0x01; q[3] = 0x00; /* Standard query, RD=1 */
    q[4] = 0x00; q[5] = 0x01; /* QDCOUNT=1 */

    size_t pos = 12;
    const char *p = hostname;
    while (*p && pos + 66 < sizeof(q)) {
        const char *dot = p;
        while (*dot && *dot != '.') dot++;
        size_t l = (size_t)(dot - p);
        if (l == 0 || l > 63) return -1;
        q[pos++] = (uint8_t)l;
        kmemcpy(q + pos, p, l);
        pos += l;
        p = (*dot == '.') ? (dot + 1) : dot;
    }
    q[pos++] = 0;
    q[pos++] = 0; q[pos++] = 1; /* QTYPE A */
    q[pos++] = 0; q[pos++] = 1; /* QCLASS IN */

    g_dns_wait_id   = qid;
    g_dns_got       = 0;
    g_dns_result_ip = 0;
    ++g_net_diag.dns_queries;

    uint16_t sport = (uint16_t)(49000u + (qid & 0xFFu));
    if (send_udp(g_my_ip, g_dns_ip, 0, sport, 53, q, (uint16_t)pos) != 0) {
        ++g_net_diag.dns_failures;
        return -2;
    }

    uint64_t t0 = timer_uptime_ms();
    int retried = 0;
    while (timer_uptime_ms() - t0 < 2200) {
        net_poll();
        if (g_dns_got == 1) {
            *ip_out = g_dns_result_ip;
            return 0;
        }
        if (g_dns_got < 0) {
            ++g_net_diag.dns_failures;
            return -4;
        }
        if (!retried && timer_uptime_ms() - t0 >= 800) {
            (void)send_udp(g_my_ip, g_dns_ip, 0, sport, 53, q, (uint16_t)pos);
            retried = 1;
        }
        __asm__ volatile("pause");
    }
    ++g_net_diag.dns_failures;
    return -3;
}

int net_ntp_sync(uint32_t server_ip_or_zero)
{
    if (g_nic == NIC_NONE)
        return -1;

    uint32_t srv = server_ip_or_zero ? server_ip_or_zero : 0xD8EF2300u; /* 216.239.35.0 time.google.com */
    g_ntp_wait_ip = srv;
    uint8_t ntp[48];
    kmemset(ntp, 0, sizeof(ntp));
    ntp[0] = 0x1B; /* LI=0, VN=3, Mode=3 (Client) */

    g_ntp_got = 0;
    if (send_udp(g_my_ip, srv, 0, 49123, 123, ntp, sizeof(ntp)) != 0)
        return -2;

    uint64_t t0 = timer_uptime_ms();
    while (timer_uptime_ms() - t0 < 2000) {
        net_poll();
        if (g_ntp_got)
            return 0;
        __asm__ volatile("pause");
    }
    return -3;
}

int net_get_utc_time(uint32_t *year, uint32_t *month, uint32_t *day,
                     uint32_t *hour, uint32_t *min, uint32_t *sec)
{
    if (!g_ntp_got)
        return -1;

    uint64_t now = g_ntp_epoch_sec + (timer_uptime_ms() - g_ntp_sync_ms) / 1000ULL;
    uint32_t sod = (uint32_t)(now % 86400ULL);
    if (hour) *hour = sod / 3600u;
    if (min)  *min  = (sod % 3600u) / 60u;
    if (sec)  *sec  = sod % 60u;

    /* Civil date from days since 1970-01-01 (Howard Hinnant algorithm) */
    int64_t z = (int64_t)(now / 86400ULL) + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint64_t doe = (uint64_t)(z - era * 146097);
    uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint64_t mp = (5 * doy + 2) / 153;
    uint64_t d = doy - (153 * mp + 2) / 5 + 1;
    uint64_t m = mp + (mp < 10 ? 3 : -9);
    y += (m <= 2);

    if (year)  *year  = (uint32_t)y;
    if (month) *month = (uint32_t)m;
    if (day)   *day   = (uint32_t)d;
    return 0;
}

int net_tcp_connect(uint32_t dst_ip, uint16_t dst_port, uint32_t timeout_ms)
{
    if ((g_nic == NIC_NONE && !is_loopback_ip(dst_ip)) || dst_ip == 0 || dst_port == 0)
        return -1;
    uint8_t dst_mac[6];
    if (resolve_mac(dst_ip, dst_mac) != 0)
        return -2;

    uint64_t fl = spinlock_acquire(&g_tcp_lock);
    int idx = -1;
    for (int i = 0; i < MAX_TCP_SOCKETS; ++i) {
        if (!g_socks[i].used) { idx = i; break; }
    }
    if (idx < 0) {
        spinlock_release(&g_tcp_lock, fl);
        return -3;
    }
    uint8_t *rx = (uint8_t *)kmalloc(TCP_RX_CAP);
    if (!rx) {
        spinlock_release(&g_tcp_lock, fl);
        return -4;
    }
    uint16_t sport = g_ephem_port++;
    if (g_ephem_port > 60000) g_ephem_port = 49200;
    uint32_t seq = 0x10001000u + ((uint32_t)timer_uptime_ms() << 7) + ((uint32_t)idx << 16);

    TcpSocket *s = &g_socks[idx];
    kmemset(s, 0, sizeof(*s));
    s->used          = 1;
    s->state         = TCP_SYN_SENT;
    s->dst_ip        = dst_ip;
    s->src_port      = sport;
    s->dst_port      = dst_port;
    s->snd_nxt       = seq + 1u;
    s->snd_una       = seq;
    s->snd_wnd       = 8192;
    s->rx_buf        = rx;
    s->listen_parent = -1;
    spinlock_release(&g_tcp_lock, fl);

    if (timeout_ms == 0) timeout_ms = 3000;
    uint64_t t0 = timer_uptime_ms();
    uint64_t last_syn = 0;

    while (timer_uptime_ms() - t0 < timeout_ms && s->state == TCP_SYN_SENT && !s->rst_seen) {
        uint64_t now = timer_uptime_ms();
        if (last_syn == 0 || now - last_syn >= 600) {
            (void)send_tcp_seg(dst_ip, dst_mac, sport, dst_port, seq, 0, TCP_SYN, 0, 0);
            last_syn = now;
        }
        net_poll();
        __asm__ volatile("pause");
    }

    if (s->state != TCP_ESTABLISHED) {
        net_tcp_close(idx);
        return -5;
    }
    (void)send_tcp_seg(dst_ip, dst_mac, sport, dst_port, s->snd_nxt, s->rcv_nxt, TCP_ACK, 0, 0);
    return idx;
}

int net_tcp_listen(uint16_t port)
{
    if (port == 0) return -1;
    uint64_t fl = spinlock_acquire(&g_tcp_lock);
    int idx = -1;
    for (int i = 0; i < MAX_TCP_SOCKETS; ++i) {
        if (!g_socks[i].used) { idx = i; break; }
    }
    if (idx < 0) {
        spinlock_release(&g_tcp_lock, fl);
        return -1;
    }
    TcpSocket *s = &g_socks[idx];
    kmemset(s, 0, sizeof(*s));
    s->used          = 1;
    s->state         = TCP_LISTEN;
    s->src_port      = port;
    s->listen_parent = -1;
    spinlock_release(&g_tcp_lock, fl);
    return idx;
}

int net_tcp_accept(int listen_sock, uint32_t timeout_ms)
{
    if (listen_sock < 0 || listen_sock >= MAX_TCP_SOCKETS ||
        !g_socks[listen_sock].used || g_socks[listen_sock].state != TCP_LISTEN) {
        return -1;
    }
    uint64_t t0 = timer_uptime_ms();
    do {
        net_poll();
        uint64_t fl = spinlock_acquire(&g_tcp_lock);
        for (int i = 0; i < MAX_TCP_SOCKETS; ++i) {
            if (g_socks[i].used && g_socks[i].listen_parent == listen_sock &&
                g_socks[i].state == TCP_ESTABLISHED) {
                g_socks[i].listen_parent = -1;
                spinlock_release(&g_tcp_lock, fl);
                return i;
            }
        }
        spinlock_release(&g_tcp_lock, fl);
        if (timeout_ms > 0) sched_sleep_ms(10);
    } while (timer_uptime_ms() - t0 < timeout_ms);
    return -1;
}

int net_tcp_send(int sock, const void *data, size_t len)
{
    if (sock < 0 || sock >= MAX_TCP_SOCKETS || !g_socks[sock].used)
        return -1;
    TcpSocket *s = &g_socks[sock];
    if (s->state != TCP_ESTABLISHED || s->rst_seen)
        return -1;
    if (len == 0) return 0;

    uint8_t dst_mac[6];
    if (resolve_mac(s->dst_ip, dst_mac) != 0)
        return -1;

    const uint8_t *p = (const uint8_t *)data;
    size_t sent = 0;
    while (sent < len) {
        if (s->rst_seen || s->state == TCP_CLOSED)
            return sent ? (int)sent : -1;
        size_t max_seg = 1200u;
        if (s->snd_wnd > 0 && s->snd_wnd < max_seg)
            max_seg = s->snd_wnd;
        uint16_t chunk = (uint16_t)((len - sent > max_seg) ? max_seg : (len - sent));
        uint32_t seg_seq = s->snd_nxt;
        uint32_t target_ack = seg_seq + chunk;
        s->snd_nxt = target_ack;

        uint64_t t0 = timer_uptime_ms();
        uint64_t last_tx = 0;
        uint64_t rto_ms = 250;
        int attempts = 0;
        while ((int32_t)(s->snd_una - target_ack) < 0 && !s->rst_seen && s->state != TCP_CLOSED) {
            uint64_t now = timer_uptime_ms();
            if (last_tx == 0 || now - last_tx >= rto_ms) {
                if (attempts >= 5 || now - t0 >= 5000) {
                    s->snd_nxt = seg_seq; /* Restore sequence number on unacked timeout */
                    return sent ? (int)sent : -1;
                }
                if (attempts > 0) {
                    ++g_net_diag.tcp_retransmits;
                    if (rto_ms < 2000) rto_ms *= 2;
                }
                (void)send_tcp_seg_w(s->dst_ip, dst_mac, s->src_port, s->dst_port,
                                     seg_seq, s->rcv_nxt, TCP_PSH | TCP_ACK,
                                     sock_rcv_wnd(s), p + sent, chunk);
                last_tx = now;
                ++attempts;
            }
            net_poll();
            __asm__ volatile("pause");
        }
        sent += chunk;
    }
    return (int)sent;
}

int net_tcp_recv(int sock, void *buf, size_t cap, uint32_t timeout_ms)
{
    if (sock < 0 || sock >= MAX_TCP_SOCKETS || !g_socks[sock].used || !buf || cap == 0)
        return -1;
    TcpSocket *s = &g_socks[sock];

    uint64_t t0 = timer_uptime_ms();
    while (s->rx_count == 0 && !s->fin_seen && !s->rst_seen && s->state != TCP_CLOSED) {
        net_poll();
        if (timeout_ms == 0 || timer_uptime_ms() - t0 >= timeout_ms)
            break;
        __asm__ volatile("pause");
    }

    if (s->rx_count == 0) {
        if (s->fin_seen || s->state == TCP_CLOSED) return 0;
        if (s->rst_seen) return -1;
        return -2; /* timeout */
    }

    uint64_t fl = spinlock_acquire(&g_tcp_lock);
    size_t n = (cap < s->rx_count) ? cap : s->rx_count;
    uint8_t *out = (uint8_t *)buf;
    for (size_t k = 0; k < n; ++k) {
        out[k] = s->rx_buf[s->rx_tail];
        s->rx_tail = (s->rx_tail + 1u) % TCP_RX_CAP;
    }
    size_t before = TCP_RX_CAP - s->rx_count;
    s->rx_count -= n;
    spinlock_release(&g_tcp_lock, fl);

    /* Window update: tell a stalled sender that there is room again */
    if (before < TCP_RX_CAP / 2 && before + n >= TCP_RX_CAP / 2 && s->state == TCP_ESTABLISHED && !s->fin_seen) {
        uint8_t mac[6];
        if (resolve_mac(s->dst_ip, mac) == 0)
            (void)send_tcp_seg_w(s->dst_ip, mac, s->src_port, s->dst_port, s->snd_nxt, s->rcv_nxt,
                                 TCP_ACK, sock_rcv_wnd(s), 0, 0);
    }
    return (int)n;
}

int net_tcp_readable(int sock, uint32_t timeout_ms)
{
    if (sock < 0 || sock >= MAX_TCP_SOCKETS || !g_socks[sock].used)
        return 1;
    TcpSocket *s = &g_socks[sock];
    uint64_t t0 = timer_uptime_ms();
    for (;;) {
        if (s->rx_count > 0 || s->fin_seen || s->rst_seen || s->state == TCP_CLOSED)
            return 1;
        net_poll();
        if (s->rx_count == 0 && timer_uptime_ms() - t0 >= timeout_ms)
            return 0;
        __asm__ volatile("pause");
    }
}

void net_tcp_close(int sock)
{
    if (sock < 0 || sock >= MAX_TCP_SOCKETS || !g_socks[sock].used)
        return;
    TcpSocket *s = &g_socks[sock];
    if (s->state == TCP_ESTABLISHED) {
        uint8_t dst_mac[6];
        if (resolve_mac(s->dst_ip, dst_mac) == 0) {
            (void)send_tcp_seg(s->dst_ip, dst_mac, s->src_port, s->dst_port,
                               s->snd_nxt, s->rcv_nxt, TCP_FIN | TCP_ACK, 0, 0);
        }
    }
    uint64_t fl = spinlock_acquire(&g_tcp_lock);
    uint8_t *rx = s->rx_buf;
    kmemset(s, 0, sizeof(*s));
    spinlock_release(&g_tcp_lock, fl);
    if (rx) kfree(rx);
}

static int ci_strstr(const char *hay, const char *needle)
{
    size_t nlen = kstrlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i]) {
            char a = p[i], b = needle[i];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) break;
            ++i;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

static size_t decode_chunked(const char *in, size_t in_len, char *out, size_t out_cap)
{
    size_t pos = 0, opos = 0;
    while (pos < in_len) {
        size_t csz = 0;
        int got_hex = 0;
        while (pos < in_len && in[pos] != '\r' && in[pos] != '\n' && in[pos] != ';') {
            char c = in[pos++];
            int d = -1;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            if (d >= 0) { csz = csz * 16 + (size_t)d; got_hex = 1; }
        }
        while (pos < in_len && in[pos] != '\n') ++pos;
        if (pos < in_len && in[pos] == '\n') ++pos;
        if (!got_hex || csz == 0) break;
        size_t cp = (pos + csz <= in_len) ? csz : (in_len - pos);
        for (size_t i = 0; i < cp && opos + 1 < out_cap; ++i)
            out[opos++] = in[pos + i];
        pos += cp;
        if (pos < in_len && in[pos] == '\r') ++pos;
        if (pos < in_len && in[pos] == '\n') ++pos;
    }
    out[opos] = '\0';
    return opos;
}

static int http_do_request_once(const char *method, const char *url, const char *content_type,
                                const char *req_body, size_t req_len,
                                char *body_out, size_t body_cap, size_t *body_len_out,
                                char *redir_url_out, size_t redir_cap)
{
    if (!url || !body_out || body_cap < 16)
        return -1;

    int use_tls = 0;
    const char *p = url;
    if (kstrncmp(p, "https://", 8) == 0) {
        use_tls = 1;
        p += 8;
    } else if (kstrncmp(p, "http://", 7) == 0) {
        p += 7;
    }

    char host[128];
    char path[256] = "/";
    uint16_t port = use_tls ? 443 : 80;

    size_t hi = 0;
    while (*p && *p != ':' && *p != '/' && hi + 1 < sizeof(host))
        host[hi++] = *p++;
    host[hi] = '\0';
    if (hi == 0)
        return -1;

    if (*p == ':') {
        p++;
        uint32_t pv = 0;
        while (*p >= '0' && *p <= '9') {
            pv = pv * 10u + (uint32_t)(*p - '0');
            p++;
        }
        if (pv > 0 && pv <= 65535u)
            port = (uint16_t)pv;
    }
    if (*p == '/') {
        kstrncpy(path, p, sizeof(path));
    }

    uint32_t dst_ip = 0;
    if (net_dns_resolve(host, &dst_ip) != 0)
        return -2;

    int sock = net_tcp_connect(dst_ip, port, 4000);
    if (sock < 0)
        return -5;

    TlsConn *tls = 0;
    if (use_tls) {
        int terr = 0;
        tls = tls_connect(sock, host, &terr);
        if (!tls && terr == TLS_ERR_RETRY12) {
            net_tcp_close(sock);
            sock = net_tcp_connect(dst_ip, port, 4000);
            if (sock < 0)
                return -5;
            tls = tls_connect_ex(sock, host, 0, &terr);
        }
        if (!tls) {
            net_tcp_close(sock);
            return terr == TLS_ERR_CERT ? NET_HTTP_ERR_CERT : -6;
        }
    }

    char *tx_buf = (char *)kmalloc(4608);
    char *raw_resp = (char *)kmalloc(65536);
    if (!tx_buf || !raw_resp) {
        if (tx_buf) kfree(tx_buf);
        if (raw_resp) kfree(raw_resp);
        if (tls) tls_close(tls);
        net_tcp_close(sock);
        return -7;
    }

    if (req_body && req_len > 0) {
        ksnprintf(tx_buf, 768,
                  "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: AI-OS/2.0\r\nAccept: */*\r\n"
                  "Content-Type: %s\r\nContent-Length: %llu\r\nConnection: close\r\n\r\n",
                  method, path, host,
                  content_type ? content_type : "application/json",
                  (unsigned long long)req_len);
    } else {
        ksnprintf(tx_buf, 768,
                  "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: AI-OS/2.0\r\nAccept: */*\r\n"
                  "Connection: close\r\n\r\n",
                  method, path, host);
    }

    size_t hdr_len = kstrlen(tx_buf);
    size_t send_tot = hdr_len;
    if (req_body && req_len > 0) {
        size_t max_b = 4608 - hdr_len;
        size_t copy_b = (req_len > max_b) ? max_b : req_len;
        kmemcpy(tx_buf + hdr_len, req_body, copy_b);
        send_tot += copy_b;
    }

    int send_rc = tls ? tls_send(tls, tx_buf, send_tot) : net_tcp_send(sock, tx_buf, send_tot);
    kfree(tx_buf);
    if (send_rc < 0) {
        kfree(raw_resp);
        if (tls) tls_close(tls);
        net_tcp_close(sock);
        return -8;
    }

    size_t rx_len = 0;
    uint64_t t0 = timer_uptime_ms();
    while (rx_len + 1 < 65536 && timer_uptime_ms() - t0 < 8000) {
        int r = tls ? tls_recv(tls, raw_resp + rx_len, 65535 - rx_len)
                    : net_tcp_recv(sock, raw_resp + rx_len, 65535 - rx_len, 500);
        if (r > 0) {
            rx_len += (size_t)r;
            t0 = timer_uptime_ms();
        } else if (r == 0) {
            break;
        } else if (!tls && r == -2) {
            continue;
        } else {
            break;
        }
    }
    raw_resp[rx_len] = '\0';

    if (tls) tls_close(tls);
    net_tcp_close(sock);

    if (rx_len == 0) {
        kfree(raw_resp);
        return -9;
    }

    int status_code = 200;
    const char *sp = raw_resp;
    while (*sp && *sp != ' ') sp++;
    if (*sp == ' ') {
        sp++;
        int sc = 0;
        while (*sp >= '0' && *sp <= '9') {
            sc = sc * 10 + (*sp - '0');
            sp++;
        }
        if (sc >= 100) status_code = sc;
    }

    const char *body = raw_resp;
    size_t hdr_end = 0;
    for (size_t i = 0; i + 3 < rx_len; ++i) {
        if (raw_resp[i] == '\r' && raw_resp[i+1] == '\n' &&
            raw_resp[i+2] == '\r' && raw_resp[i+3] == '\n') {
            hdr_end = i;
            body = raw_resp + i + 4;
            break;
        }
    }

    /* Check redirect Location header */
    if (redir_url_out && (status_code == 301 || status_code == 302 || status_code == 307 || status_code == 308)) {
        raw_resp[hdr_end] = '\0';
        for (const char *hp = raw_resp; *hp; ++hp) {
            if ((hp == raw_resp || hp[-1] == '\n') &&
                (kstrncmp(hp, "Location:", 9) == 0 || kstrncmp(hp, "location:", 9) == 0)) {
                const char *v = hp + 9;
                while (*v == ' ' || *v == '\t') ++v;
                size_t ri = 0;
                while (v[ri] && v[ri] != '\r' && v[ri] != '\n' && ri + 1 < redir_cap) {
                    redir_url_out[ri] = v[ri];
                    ++ri;
                }
                redir_url_out[ri] = '\0';
                break;
            }
        }
    }

    int is_chunked = 0;
    if (hdr_end > 0) {
        char saved = raw_resp[hdr_end];
        raw_resp[hdr_end] = '\0';
        is_chunked = ci_strstr(raw_resp, "transfer-encoding: chunked");
        raw_resp[hdr_end] = saved;
    }

    size_t raw_blen = rx_len - (size_t)(body - raw_resp);
    size_t blen = 0;
    if (is_chunked) {
        blen = decode_chunked(body, raw_blen, body_out, body_cap);
    } else {
        blen = (raw_blen >= body_cap) ? (body_cap - 1) : raw_blen;
        kmemcpy(body_out, body, blen);
        body_out[blen] = '\0';
    }
    if (body_len_out) *body_len_out = blen;
    kfree(raw_resp);
    return status_code;
}

static int http_do_request(const char *method, const char *url, const char *content_type,
                           const char *req_body, size_t req_len,
                           char *body_out, size_t body_cap, size_t *body_len_out)
{
    char cur_url[256];
    kstrncpy(cur_url, url ? url : "", sizeof(cur_url));
    for (int hop = 0; hop < 3; ++hop) {
        char redir[256];
        redir[0] = '\0';
        int st = http_do_request_once(method, cur_url, content_type, req_body, req_len,
                                      body_out, body_cap, body_len_out, redir, sizeof(redir));
        if ((st == 301 || st == 302 || st == 307 || st == 308) && redir[0]) {
            int secure = (kstrncmp(cur_url, "https://", 8) == 0);
            if (redir[0] == '/') {
                /* "//host/path" keeps the scheme, "/path" keeps scheme and host */
                char next[256];
                size_t keep = secure ? 8 : (kstrncmp(cur_url, "http://", 7) == 0) ? 7 : 0;
                if (redir[1] == '/') {
                    ksnprintf(next, sizeof(next), "%s%s", secure ? "https:" : "http:", redir);
                } else {
                    while (cur_url[keep] && cur_url[keep] != '/') ++keep;
                    cur_url[keep] = '\0';
                    ksnprintf(next, sizeof(next), "%s%s", cur_url, redir);
                }
                kstrncpy(redir, next, sizeof(redir));
            }
            /* Never leave TLS: the parser treats every URL without "https://" as plain HTTP */
            if (secure && kstrncmp(redir, "https://", 8) != 0) {
                serial_printf("[HTTP] BLOCKED redirect from https to '%s'\n", redir);
                if (body_len_out) *body_len_out = 0;
                return NET_HTTP_ERR_DOWNGRADE;
            }
            kstrncpy(cur_url, redir, sizeof(cur_url));
            continue;
        }
        return st;
    }
    return -10;
}

const char *net_http_strerror(int code)
{
    switch (code) {
        case -1:  return "invalid request";
        case -2:  return "host name could not be resolved";
        case -5:  return "connection failed";
        case -6:
        case NET_HTTP_ERR_CERT: return tls_last_error();
        case NET_HTTP_ERR_DOWNGRADE: return "redirect to an unencrypted address blocked";
        case -7:  return "out of memory";
        case -8:  return "sending the request failed";
        case -9:  return "empty response";
        case -10: return "too many redirects";
        default:  return "network error";
    }
}

int net_http_get(const char *url, char *body_out, size_t body_cap, size_t *body_len_out)
{
    return http_do_request("GET", url, 0, 0, 0, body_out, body_cap, body_len_out);
}

int net_http_post(const char *url, const char *content_type,
                  const char *req_body, size_t req_len,
                  char *resp_out, size_t resp_cap, size_t *resp_len_out)
{
    return http_do_request("POST", url, content_type, req_body, req_len,
                           resp_out, resp_cap, resp_len_out);
}
