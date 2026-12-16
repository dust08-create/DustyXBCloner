#include "net_iface.h"

static const dxb_http_context_t *g_http_ctx = NULL;

bool dxb_net_init(const dxb_http_context_t *http_ctx) {
    g_http_ctx = http_ctx;
    return true;
}

bool dxb_net_poll(void) {
    (void)g_http_ctx;
    return false;
}

const char *dxb_net_status_str(void) {
    return "SLICE1B: NVNET/LWIP PENDING";
}

const char *dxb_net_ip_str(void) {
    return "0.0.0.0";
}
