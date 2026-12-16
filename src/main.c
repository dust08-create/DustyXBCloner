#include "boot/handoff.h"
#include "boot/xbox_krnl.h"
#include "ui/fb_ui.h"
#include "net/http_server.h"
#include "net/net_iface.h"
#include "util/mem.h"

#define NV2A_REGS_BASE          0xFD000000u
#define NV2A_PCRTC_START_MMIO   0xFD600800u
#define PAGE_RW_WRITECOMBINE    0x404u

/*
 * Static RAM-resident state (strictly within 64 MB stock Xbox budget).
 */
static oxos_handoff_block_t g_handoff;
static dxb_fb_t             g_fb;
static dxb_http_context_t   g_http_ctx;

/* --- Polled SMC Front-Panel LED Breadcrumbs (SMBus host @ 0xC000) --- */
static inline uint8_t io_in8(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline uint16_t io_in16(uint16_t port) {
    uint16_t v;
    __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline void io_out8(uint16_t port, uint8_t v) {
    __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}
static inline void io_out16(uint16_t port, uint16_t v) {
    __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(port));
}

static void smc_write_reg(uint8_t reg, uint8_t val) {
    for (uint32_t tries = 0; tries < 20u; tries++) {
        for (uint32_t n = 0x20000u; n > 0u; n--) {
            if ((io_in16(0xC000u) & 0x0800u) == 0u) break;
        }
        io_out16(0xC000u, 0xFFFFu);
        io_out8(0xC004u, 0x20u);
        io_out8(0xC008u, reg);
        io_out8(0xC006u, val);
        io_out8(0xC002u, 0x1Au);
        for (uint32_t n = 0x100000u; n > 0u; n--) {
            if ((io_in8(0xC000u) & 0x36u) != 0u) break;
        }
        if ((io_in8(0xC000u) & 0x24u) == 0u) break;
    }
}

/* LED pattern: bit i = green quarter, bit (4+i) = red quarter (0xFF=orange, 0x0F=green, 0x0A=blink green) */
static void dxb_led_set(uint8_t pattern) {
    smc_write_reg(7u, 1u);
    smc_write_reg(8u, pattern);
}

/* --- Hardware-proven 640x480x32bpp NV2A display init + TV encoder unblank --- */
static bool dxb_display_init(void) {
    if (dxb_kernel_thunks.MmAllocateContiguousMemoryEx == NULL ||
        dxb_kernel_thunks.MmGetPhysicalAddress == NULL ||
        dxb_kernel_thunks.AvSendTVEncoderOption == NULL ||
        dxb_kernel_thunks.AvSetDisplayMode == NULL) {
        return false;
    }

    uint32_t w = 640u;
    uint32_t h = 480u;
    uint32_t mode = 0u;
    ULONG res = 0u;

    /* Query current host kernel display mode word (option 0x0D) */
    if (dxb_kernel_thunks.AvSendTVEncoderOption((PVOID)NV2A_REGS_BASE, 0x0Du, 0u, &res) >= 0 && res != 0u) {
        uint32_t hd = (*(volatile uint32_t *)(NV2A_REGS_BASE + 0x680820u)) & 0xFFFu;
        uint32_t vd = (*(volatile uint32_t *)(NV2A_REGS_BASE + 0x680800u)) & 0xFFFu;
        if (hd >= 319u && hd <= 1279u && vd >= 239u && vd <= 719u) {
            w = hd + 1u;
            h = vd + 1u;
            mode = res;
        }
    }
    if (mode == 0u) {
        /* Fallback: request full mode change to 640x480 progressive */
        dxb_kernel_thunks.AvSendTVEncoderOption((PVOID)NV2A_REGS_BASE, 0x0Cu, 0u, &res);
        w = 640u;
        h = 480u;
        mode = 0x88070701u;
    }

    uint32_t pitch = w * 4u;
    uint32_t fb_bytes = pitch * h;
    uint32_t *fb_va = (uint32_t *)dxb_kernel_thunks.MmAllocateContiguousMemoryEx(
        fb_bytes, 0u, 0x03FFFFFFu, 0x1000u, PAGE_RW_WRITECOMBINE);
    if (fb_va == NULL) {
        return false;
    }

    uint32_t fb_phys = dxb_kernel_thunks.MmGetPhysicalAddress(fb_va) & 0x07FFFFFFu;
    dxb_memset(fb_va, 0, fb_bytes);

    /* Set A8R8G8B8 (0x1E) display mode and explicitly UNBLANK the TV encoder (option 9 = 0) */
    if (dxb_kernel_thunks.AvSetDisplayMode(
            (PVOID)NV2A_REGS_BASE, 0u, mode, 0x1Eu, pitch, (ULONG)(uintptr_t)fb_va) < 0) {
        return false;
    }
    *(volatile uint32_t *)NV2A_PCRTC_START_MMIO = fb_phys;
    dxb_kernel_thunks.AvSendTVEncoderOption((PVOID)NV2A_REGS_BASE, 9u, 0u, &res);

    dxb_fb_init(&g_fb, fb_va, w, h, pitch);
    return true;
}

void dxb_main(void) {
    /* Breadcrumb 1: Solid ORANGE LED — proves _start & dxb_main executed */
    dxb_led_set(0xFFu);

    /* Bring up our own 640x480x32bpp framebuffer & unblank the TV encoder immediately */
    bool fb_ok = dxb_display_init();
    if (fb_ok) {
        dxb_fb_clear(&g_fb, 0xFF0E141Bu);
        dxb_fb_rect(&g_fb, 0, 0, g_fb.width, 48, 0xFF107C10u);
        dxb_fb_draw_text(&g_fb, 20, 16, "DustyXBCloner v0.1 - Booting...", 0xFFE6EDF3u, 0xFF107C10u, 2);
        dxb_fb_draw_text(&g_fb, 20, 72, "Probing partitions & EEPROM...", 0xFFE6EDF3u, 0xFF0E141Bu, 1);
    }

    /* Breadcrumb 2: Orange/Green LED — display initialized */
    dxb_led_set(0x5Fu);

    /* Stage 1: Probe host partitions (Partition0..14), EEPROM (SMBus 0xA8), RAM & BIOS */
    dxb_host_probe(&g_handoff);

    if (fb_ok) {
        dxb_ui_render_status(&g_fb, &g_handoff, "INIT NET...", "0.0.0.0");
    }

    /* Breadcrumb 3: Solid GREEN LED — host probe complete */
    dxb_led_set(0x0Fu);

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
    bool ip_led_set = false;
    for (;;) {
        if (dxb_net_poll()) {
            const char *ip = dxb_net_ip_str();
            g_http_ctx.ip_str = ip;
            if (!ip_led_set && dxb_strcmp(ip, "0.0.0.0") != 0) {
                /* Breadcrumb 4: Flashing GREEN LED — DHCP/Static IP ready! */
                dxb_led_set(0x0Au);
                ip_led_set = true;
            }
            if (fb_ok) {
                dxb_ui_render_status(&g_fb, &g_handoff, dxb_net_status_str(), ip);
            }
        }
        if (dxb_kernel_thunks.KeStallExecutionProcessor != NULL) {
            dxb_kernel_thunks.KeStallExecutionProcessor(250u);
        }
    }
}
