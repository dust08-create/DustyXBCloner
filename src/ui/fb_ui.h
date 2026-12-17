#ifndef DUSTYXBCLONER_UI_FB_UI_H
#define DUSTYXBCLONER_UI_FB_UI_H

#include <stdint.h>
#include "../boot/handoff.h"
#include "qr.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    volatile uint32_t *pixels;
    uint32_t width;
    uint32_t height;
    uint32_t pitch_pixels;
} dxb_fb_t;

void dxb_fb_init(dxb_fb_t *fb, uint32_t *pixels, uint32_t width, uint32_t height, uint32_t pitch_bytes);
void dxb_fb_clear(dxb_fb_t *fb, uint32_t argb);
void dxb_fb_rect(dxb_fb_t *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t argb);
void dxb_fb_draw_text(dxb_fb_t *fb, uint32_t x, uint32_t y, const char *text, uint32_t fg, uint32_t bg, uint32_t scale);

/* Draw a QR matrix at (x, y) with a 4-module quiet zone in bg.
 * scale is pixels per module (>= 1; >= 4 recommended at 640x480).
 * Returns false without drawing if it would not fit the framebuffer. */
bool dxb_fb_draw_qr(dxb_fb_t *fb, const dxb_qr_t *qr, uint32_t x, uint32_t y,
                    uint32_t scale, uint32_t fg, uint32_t bg);

/* Google OAuth device-flow screen: QR code for
 * "<verification_url>?user_code=<user_code>" beside the large
 * user_code. verification_url may be NULL (defaults to
 * https://www.google.com/device) or already carry the query.
 * Returns false if the QR payload cannot be encoded. */
bool dxb_ui_render_gdrive_auth(dxb_fb_t *fb, const char *user_code,
                               const char *verification_url);

/* Render live Google Drive backup progress & throughput (MB/s) on TV. */
void dxb_ui_render_gdrive_progress(dxb_fb_t *fb,
                                   const char *state_label,
                                   const char *part_label,
                                   uint64_t bytes_done,
                                   uint64_t bytes_total,
                                   uint32_t mb_per_sec_x100,
                                   uint64_t blocks_uploaded,
                                   uint64_t blocks_deduped,
                                   uint64_t blocks_zero);

/* Render the main DustyXBCloner Slice 1 status dashboard */
void dxb_ui_render_status(dxb_fb_t *fb,
                          const oxos_handoff_block_t *handoff,
                          const char *net_status,
                          const char *ip_str);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_UI_FB_UI_H */
