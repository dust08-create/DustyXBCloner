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
 * Slice 1 links against net_lwip_stub.c so DustyXBCloner.xbe compiles and boots
 * cleanly to the NV2A status screen with Stage-1 host probe + EEPROM/partition
 * inspection. Slice 1b replaces the stub with the OXOS MCPX NVNet + lwIP
 * TCP/IP stack feeding dxb_http_parse_request / dxb_http_route on :8080.
 */
bool        dxb_net_init(const dxb_http_context_t *http_ctx);
void        dxb_net_poll(void);
const char *dxb_net_status_str(void);
const char *dxb_net_ip_str(void);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_NET_NET_IFACE_H */
