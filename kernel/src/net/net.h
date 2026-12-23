#pragma once

#include <stddef.h>
#include <stdint.h>

void net_init(void);
void net_poll(void);

int         net_is_ready(void);
const char *net_driver_name(void);
int         net_dhcp_bound(void);
int         net_dhcp_renew(void);

void net_get_info(uint8_t mac_out[6], uint32_t *ip_out, uint32_t *gw_out,
                  uint32_t *dns_out, uint64_t *tx_out, uint64_t *rx_out);

int  net_parse_ipv4(const char *str, uint32_t *ip_out);
void net_format_ipv4(uint32_t ip, char *buf, uint32_t cap);

int  net_ping(uint32_t dst_ip, uint32_t timeout_ms, uint64_t *rtt_ms_out, uint8_t *ttl_out);
int  net_dns_resolve(const char *hostname, uint32_t *ip_out);
int  net_ntp_sync(uint32_t server_ip_or_zero);
int  net_get_utc_time(uint32_t *year, uint32_t *month, uint32_t *day,
                      uint32_t *hour, uint32_t *min, uint32_t *sec);

/* HTTP/1.0 & HTTPS GET/POST: parses http(s)://host[:port][/path], returns HTTP status code (>= 100) or < 0 on error */
int  net_http_get(const char *url, char *body_out, size_t body_cap, size_t *body_len_out);
int  net_http_post(const char *url, const char *content_type,
                   const char *req_body, size_t req_len,
                   char *resp_out, size_t resp_cap, size_t *resp_len_out);

#define NET_HTTP_ERR_CERT (-20) /* server certificate rejected, nothing was sent */
#define NET_HTTP_ERR_DOWNGRADE (-21) /* https:// redirected to something else */
const char *net_http_strerror(int code);

/* Multi-socket TCP API */
int  net_tcp_connect(uint32_t dst_ip, uint16_t dst_port, uint32_t timeout_ms);
int  net_tcp_listen(uint16_t port);
int  net_tcp_accept(int listen_sock, uint32_t timeout_ms);
int  net_tcp_send(int sock, const void *data, size_t len);
int  net_tcp_recv(int sock, void *buf, size_t cap, uint32_t timeout_ms);
void net_tcp_close(int sock);
int  net_tcp_readable(int sock, uint32_t timeout_ms); /* 1: data, EOF or error pending */

/* Inbound packet filter & network diagnostics */
#define NET_FW_MAX_RULES 16
#define NET_FW_ACTION_ALLOW 0
#define NET_FW_ACTION_DROP  1

typedef struct {
    uint64_t tcp_retransmits;
    uint64_t fw_allowed;
    uint64_t fw_dropped;
    uint64_t ip_bad_csum;
    uint64_t dns_queries;
    uint64_t dns_failures;
} NetDiagStats;

int  net_fw_add_rule(uint8_t proto, uint32_t src_ip, uint32_t src_mask, uint16_t dst_port, uint8_t action);
void net_fw_clear(void);
void net_get_diag(NetDiagStats *out);
