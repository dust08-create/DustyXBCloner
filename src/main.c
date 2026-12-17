#include "boot/handoff.h"
#include "boot/xbox_krnl.h"
#include "ui/fb_ui.h"
#include "net/http_server.h"
#include "net/net_iface.h"
#include "net/gdrive_service.h"
#include "storage/part_reader.h"
#include "util/dev_log.h"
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
static dxb_gdrive_service_t g_gdrive_svc;
static bool                 g_fb_ok = false;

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
static inline uint32_t io_in32(uint16_t port) {
    uint32_t v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
static inline void io_out8(uint16_t port, uint8_t v) {
    __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}
static inline void io_out16(uint16_t port, uint16_t v) {
    __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(port));
}

static inline uint32_t irq_save_disable(void) {
    uint32_t flags;
    __asm__ volatile("pushfl\n\tpopl %0\n\tcli" : "=r"(flags) : : "memory");
    return flags;
}

static inline void irq_restore(uint32_t flags) {
    __asm__ volatile("pushl %0\n\tpopfl" : : "r"(flags) : "memory", "cc");
}

static void pm_stall_us(uint32_t us) {
    uint32_t ticks = us * 3375u / 1000u + 1u;
    uint32_t start = io_in32(0x8008u);
    uint32_t guard = ticks * 4u + 64u;
    while (guard-- > 0u) {
        if (((io_in32(0x8008u) - start) & 0x00FFFFFFu) >= ticks) {
            break;
        }
    }
}

/*
 * Polled SMC write (SMBus 0x20): must run with interrupts disabled and control
 * 0x0A (INTREN=0) so the host Xbox kernel's SMBus ISR/DPC is never triggered.
 */
static void smc_write_reg(uint8_t reg, uint8_t val) {
    for (uint32_t tries = 0u; tries < 20u; tries++) {
        uint32_t flags = irq_save_disable();
        io_out8(0xC004u, 0x20u);
        io_out8(0xC008u, reg);
        io_out16(0xC006u, val);
        io_out16(0xC000u, io_in16(0xC000u)); /* clear active status bits */
        io_out8(0xC002u, 0x0Au);              /* start polled byte write */
        uint8_t st = 0u;
        for (uint32_t n = 0u; n < 100000u; n++) {
            st = io_in8(0xC000u);
            if ((st & 0x36u) != 0u) {
                break;
            }
        }
        irq_restore(flags);
        if ((st & 0x10u) != 0u) {
            return;
        }
        pm_stall_us(2000u);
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
    bool need_reset = false;

    /* Read active NV2A display dimensions before modifying mode state */
    uint32_t raw_w = ((*(volatile uint32_t *)(NV2A_REGS_BASE + 0x680820u)) & 0xFFFu) + 1u;
    uint32_t raw_h = ((*(volatile uint32_t *)(NV2A_REGS_BASE + 0x680800u)) & 0xFFFu) + 1u;

    /* Query current host kernel display mode word (option 0x0D; AvSendTVEncoderOption returns void) */
    dxb_kernel_thunks.AvSendTVEncoderOption((PVOID)NV2A_REGS_BASE, 0x0Du, 0u, &res);
    if (res != 0u && raw_w >= 320u && raw_w <= 1920u && raw_h >= 200u && raw_h <= 1080u) {
        w = raw_w;
        h = raw_h;
        mode = res;
    } else {
        /* Fallback: detect HDTV vs SDTV AV pack before choosing a full mode change */
        ULONG av_pack = 0u;
        bool is_hdtv = false;
        if (dxb_kernel_thunks.HalReadSMBusValue != NULL &&
            dxb_kernel_thunks.HalReadSMBusValue(0x20u, 0x04u, 0u, &av_pack) == STATUS_SUCCESS) {
            is_hdtv = ((av_pack & 7u) == 1u);
        }
        w = 640u;
        h = 480u;
        mode = is_hdtv ? 0x88070701u : 0x04010101u;
        need_reset = true;
    }

    uint32_t pitch = w * 4u;
    uint32_t fb_bytes = (pitch * h + 0xFFFu) & ~0xFFFu;
    uint32_t *fb_va = (uint32_t *)dxb_kernel_thunks.MmAllocateContiguousMemoryEx(
        fb_bytes, 0u, 0x03FFFFFFu, 0x1000u, PAGE_RW_WRITECOMBINE);
    if (fb_va == NULL) {
        return false;
    }

    uint32_t fb_phys = dxb_kernel_thunks.MmGetPhysicalAddress(fb_va) & 0x07FFFFFFu;
    dxb_memset(fb_va, 0, fb_bytes);

    if (need_reset) {
        dxb_kernel_thunks.AvSendTVEncoderOption((PVOID)NV2A_REGS_BASE, 0x0Cu, 0u, &res);
    }

    /* Set A8R8G8B8 (0x1E) display mode with PHYSICAL framebuffer address and unblank */
    dxb_kernel_thunks.AvSetDisplayMode(
        (PVOID)NV2A_REGS_BASE, 0u, mode, 0x1Eu, pitch, fb_phys);
    *(volatile uint32_t *)NV2A_PCRTC_START_MMIO = fb_phys;
    dxb_kernel_thunks.AvSendTVEncoderOption((PVOID)NV2A_REGS_BASE, 9u, 0u, &res);

    dxb_fb_init(&g_fb, fb_va, w, h, pitch);
    return true;
}


static bool gdrive_part_read_cb(void *user, uint64_t offset_bytes, uint8_t *dst, uint32_t len) {
    dxb_part_reader_t *r = (dxb_part_reader_t *)user;
    size_t done = 0u;
    while (done < len) {
        size_t got = dxb_part_reader_read(r, offset_bytes + done, dst + done, len - done);
        if (got == 0u) {
            return false;
        }
        done += got;
    }
    return true;
}

static void gdrive_render_active_screen(void) {
    if (!g_fb_ok) {
        return;
    }
    if (g_gdrive_svc.state == DXB_GD_SVC_PENDING &&
        g_gdrive_svc.client.oauth.user_code[0] != '\0') {
        (void)dxb_ui_render_gdrive_auth(&g_fb,
                                        g_gdrive_svc.client.oauth.user_code,
                                        g_gdrive_svc.client.oauth.verification_url);
    } else if (g_gdrive_svc.state == DXB_GD_SVC_BACKING_UP ||
               g_gdrive_svc.state == DXB_GD_SVC_DONE) {
        dxb_ui_render_gdrive_progress(&g_fb,
                                      dxb_gdrive_svc_state_name(g_gdrive_svc.state),
                                      g_gdrive_svc.active_partition_label,
                                      g_gdrive_svc.backup_bytes_done,
                                      g_gdrive_svc.backup_bytes_total,
                                      g_gdrive_svc.mb_per_sec_x100,
                                      g_gdrive_svc.backup_blocks_uploaded,
                                      g_gdrive_svc.backup_blocks_deduped,
                                      g_gdrive_svc.backup_blocks_zero);
    } else {
        dxb_ui_render_status(&g_fb, &g_handoff, dxb_net_status_str(), dxb_net_ip_str());
    }
}

static void gdrive_progress_cb(const dxb_gdrive_service_t *svc, void *user) {
    (void)svc;
    (void)user;
    gdrive_render_active_screen();
    (void)dxb_net_poll();
}

void dxb_main(void) {
    dxb_log_reset();
#if defined(CLONER_DEV) && CLONER_DEV
    dxb_log_line("boot: DustyXBCloner v0.1.4-dev (HTTP :80, mDNS, UDP :7722)");
#else
    dxb_log_line("boot: DustyXBCloner v0.1.4 (HTTP :80, mDNS)");
#endif

    /* Breadcrumb 1: Solid ORANGE LED — proves _start & dxb_main executed */
    dxb_led_set(0xFFu);

    /* Bring up our own 640x480x32bpp framebuffer & unblank the TV encoder immediately */
    bool fb_ok = dxb_display_init();
    g_fb_ok = fb_ok;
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

    /* Initialize Google Drive service (BearSSL TLS 1.2 + launch-dir oauth.json/token.json) */
    dxb_gdrive_svc_init(&g_gdrive_svc, &g_handoff,
                        dxb_net_tls_sock_ops(), NULL,
                        NULL, NULL,
                        NULL, NULL,
                        dxb_net_now_ms);

    /* Initialize HTTP/1.1 context + live OXOS MCPX NVNet / DHCP / mDNS / TCP :80 stack */
    g_http_ctx.handoff          = &g_handoff;
    g_http_ctx.ip_str           = dxb_net_ip_str();
    g_http_ctx.restore_unlocked = false;
    g_http_ctx.gdrive           = &g_gdrive_svc;
    dxb_net_init(&g_http_ctx);

    if (fb_ok) {
        g_http_ctx.ip_str = dxb_net_ip_str();
        dxb_ui_render_status(&g_fb, &g_handoff, dxb_net_status_str(), dxb_net_ip_str());
    }

    /* Main non-blocking NVNet + HTTP/1.1 service loop */
    bool ip_led_set = false;
    for (;;) {
        bool net_changed = dxb_net_poll();
        if (net_changed) {
            const char *ip = dxb_net_ip_str();
            g_http_ctx.ip_str = ip;
            if (!ip_led_set && dxb_strcmp(ip, "0.0.0.0") != 0) {
                /* Breadcrumb 4: Flashing GREEN LED — DHCP/Static IP ready! */
                dxb_led_set(0x0Au);
                ip_led_set = true;
            }
        }
        (void)dxb_gdrive_svc_poll_auth(&g_gdrive_svc);
        if (g_gdrive_svc.backup_requested) {
            dxb_part_reader_t pr;
            if (dxb_part_reader_open(&pr, g_gdrive_svc.requested_part_index)) {
                (void)dxb_gdrive_svc_run_backup(&g_gdrive_svc,
                                                g_gdrive_svc.requested_part_index,
                                                "live-checkpoint",
                                                gdrive_part_read_cb, &pr,
                                                gdrive_progress_cb, NULL);
                dxb_part_reader_close(&pr);
            } else {
                g_gdrive_svc.backup_requested = false;
                g_gdrive_svc.state = DXB_GD_SVC_ERROR;
                g_gdrive_svc.ui_dirty = true;
            }
        }
        if (net_changed || g_gdrive_svc.ui_dirty) {
            g_gdrive_svc.ui_dirty = false;
            gdrive_render_active_screen();
        }
        if (dxb_kernel_thunks.KeStallExecutionProcessor != NULL) {
            dxb_kernel_thunks.KeStallExecutionProcessor(250u);
        }
    }
}
