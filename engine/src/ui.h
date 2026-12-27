/* MV window-skin emulation shared by the menus and the battle screen. */
#ifndef MVPSP_UI_H
#define MVPSP_UI_H

#include "image.h"

/* Draws a System.json windowTone-tinted MV window (translucent backdrop plus
 * light frame) at x,y, pre-blended over whatever is already in `dst`.
 * `base` is the tone-adjusted backdrop colour (game->window_color). */
void ui_window(img_t *dst, int x, int y, int w, int h, unsigned base);

/* The translucent selection block MV draws behind a command/status row. */
void ui_cursor_row(img_t *dst, int x, int y, int w, int h);

/* MV gauge: palette-19 back, vertical gradient fill inset by one pixel. */
void ui_gauge(img_t *dst, int x, int y, int w, int h, int value, int max,
              unsigned c1, unsigned c2);

/* Window cursor chevrons (GALV_CursorImage style) with the point at x. */
void ui_cursor(img_t *dst, int x, int cy, unsigned fill, unsigned edge);

/* The game's Window.png (skin.png); without it windows have no frame. */
void ui_skin_load(const char *path);

/* The frame and the cursor work on opaque and on translucent images. */
void ui_frame(img_t *dst, int x, int y, int w, int h);

#endif
