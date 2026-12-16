#ifndef DUSTYXBCLONER_UI_FB_UI_H
#define DUSTYXBCLONER_UI_FB_UI_H

#include <stdint.h>
#include "../boot/handoff.h"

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

/* Render the main DustyXBCloner Slice 1 status dashboard */
void dxb_ui_render_status(dxb_fb_t *fb,
                          const oxos_handoff_block_t *handoff,
                          const char *net_status,
                          const char *ip_str);

#ifdef __cplusplus
}
#endif

#endif /* DUSTYXBCLONER_UI_FB_UI_H */
