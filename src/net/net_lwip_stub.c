#include "net_iface.h"

static const dxb_http_context_t *g_http_ctx = NULL;

bool dxb_net_init(const dxb_http_context_t *http_ctx) {
    g_http_ctx = http_ctx;
    return true;
}

void dxb_net_poll(void) {
    /*
     * Slice 1b hook: pump OXOS MCPX NVNet RX ring + lwIP sys_check_timeouts()
     * and dispatch incoming port 8080 HTTP/1.1 requests through:
     *   dxb_http_parse_request() -> dxb_http_route() -> dxb_http_format_headers()
     */
    (void)g_http_ctx;
}

const char *dxb_net_status_str(void) {
    return "SLICE1B: NVNET/LWIP PENDING";
}

const char *dxb_net_ip_str(void) {
    return "0.0.0.0";
}
