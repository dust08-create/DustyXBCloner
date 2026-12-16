#ifndef DUSTYXBCLONER_NET_NET_IFACE_H
#define DUSTYXBCLONER_NET_NET_IFACE_H

#include <stdbool.h>
#include "http_server.h"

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

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_NET_NET_IFACE_H */
