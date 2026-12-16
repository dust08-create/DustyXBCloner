#include "boot/handoff.h"
#include "boot/xbox_krnl.h"
#include "ui/fb_ui.h"
#include "net/http_server.h"
#include "net/net_iface.h"

/*
 * Static RAM-resident state (strictly within 64 MB stock Xbox budget).
 * Stage 1 populates g_handoff under the host BIOS kernel before any
 * H7BOOT -> H7KRNL transition or live HTTP server startup.
 */
static oxos_handoff_block_t g_handoff;
static dxb_fb_t             g_fb;
static dxb_http_context_t   g_http_ctx;

void dxb_main(void) {
    /* Stage 1: Probe host partitions (Partition0..14), EEPROM (SMBus 0xA8), RAM & BIOS */
    dxb_host_probe(&g_handoff);

    /* Initialize HTTP/1.1 context + live OXOS MCPX NVNet / DHCP / mDNS / TCP :8080 stack */
    g_http_ctx.handoff          = &g_handoff;
    g_http_ctx.ip_str           = dxb_net_ip_str();
    g_http_ctx.restore_unlocked = false;
    dxb_net_init(&g_http_ctx);

    /* Attach to active NV2A linear framebuffer (virtual alias at 0x80000000 + phys) */
    bool fb_ok = false;
    if ((g_handoff.flags & OXOS_HANDOFF_FLAG_FB_VALID) != 0u) {
        uint32_t *fb_va = (uint32_t *)(uintptr_t)(0x80000000u | g_handoff.fb_phys_addr);
        dxb_fb_init(&g_fb, fb_va, g_handoff.fb_width, g_handoff.fb_height, g_handoff.fb_pitch);
        dxb_ui_render_status(&g_fb, &g_handoff, dxb_net_status_str(), dxb_net_ip_str());
        fb_ok = true;
    }

    /* Main non-blocking NVNet + HTTP/1.1 service loop */
    for (;;) {
        if (dxb_net_poll() && fb_ok) {
            g_http_ctx.ip_str = dxb_net_ip_str();
            dxb_ui_render_status(&g_fb, &g_handoff, dxb_net_status_str(), dxb_net_ip_str());
        }
        if (dxb_kernel_thunks.KeStallExecutionProcessor != NULL) {
            dxb_kernel_thunks.KeStallExecutionProcessor(250u);
        }
    }
}
