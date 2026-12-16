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

    /* Attach to active NV2A write-combined framebuffer (0xF0000000 aperture, MmMapIoSpace fallback) */
    bool fb_ok = false;
    if ((g_handoff.flags & OXOS_HANDOFF_FLAG_FB_VALID) != 0u) {
        uint32_t fb_phys = g_handoff.fb_phys_addr & 0x07FFFFFFu;
        uint32_t *fb_va  = NULL;
        if (fb_phys < g_handoff.ram_total_bytes) {
            fb_va = (uint32_t *)(uintptr_t)(0xF0000000u | fb_phys);
        } else if (dxb_kernel_thunks.MmMapIoSpace != NULL) {
            fb_va = (uint32_t *)dxb_kernel_thunks.MmMapIoSpace(
                fb_phys, g_handoff.fb_height * g_handoff.fb_pitch, 0x204u);
        }
        if (fb_va != NULL) {
            dxb_fb_init(&g_fb, fb_va, g_handoff.fb_width, g_handoff.fb_height, g_handoff.fb_pitch);
            /* Light up TV immediately before NIC/PHY init */
            dxb_ui_render_status(&g_fb, &g_handoff, "INIT NET...", "0.0.0.0");
            fb_ok = true;
        }
    }

    /* Initialize HTTP/1.1 context + live OXOS MCPX NVNet / DHCP / mDNS / TCP :8080 stack */
    g_http_ctx.handoff          = &g_handoff;
    g_http_ctx.ip_str           = dxb_net_ip_str();
    g_http_ctx.restore_unlocked = false;
    dxb_net_init(&g_http_ctx);

    if (fb_ok) {
        g_http_ctx.ip_str = dxb_net_ip_str();
        dxb_ui_render_status(&g_fb, &g_handoff, dxb_net_status_str(), dxb_net_ip_str());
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
