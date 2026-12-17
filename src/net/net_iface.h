#ifndef DUSTYXBCLONER_NET_NET_IFACE_H
#define DUSTYXBCLONER_NET_NET_IFACE_H

#include <stdbool.h>
#include "http_server.h"
#include "tls_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Network transport abstraction for DustyXBCloner.
 *
 * Implemented by src/net/net_oxos.cpp using the vendored OXOS MCPX NVNet +
 * ARP/IPv4/DHCP/mDNS/TCP stack serving HTTP/1.1 on port 8080.
 */
bool        dxb_net_init(const dxb_http_context_t *http_ctx);
/* Returns true if link/DHCP/IP state changed (caller should redraw UI). */
bool        dxb_net_poll(void);
const char *dxb_net_status_str(void);
const char *dxb_net_ip_str(void);
/*
 * Outbound TCP for dxb_tls_client_t (DNS A lookup + ConnectTcp over the same
 * stack). Blocking in the cooperative sense: each op pumps the network until
 * done or timed out. sock_user may be NULL (one shared client socket).
 */
const dxb_tls_sock_ops_t *dxb_net_tls_sock_ops(void);
/* Monotonic millisecond clock driven by Xbox ACPI PM timer (0x8008). */
uint32_t dxb_net_now_ms(void);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_NET_NET_IFACE_H */
