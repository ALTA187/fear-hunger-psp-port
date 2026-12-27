/* FreeType text drawing into an RGBA image (the game's own TTF). */
#ifndef MVPSP_TEXT_H
#define MVPSP_TEXT_H

#include "image.h"

int text_init(const char *ttf_path, int pixel_size);
void text_free(void);

int text_line_height(void);

/* Switches the active pixel size (e.g. 10 for the MV-proportioned battle UI).
 * Returns the previous size so callers can restore it. */
int text_set_size(int pixel_size);
int text_size(void);
/* Rasterises glyphs ahead of time (chars NULL: all of ASCII). */
void text_preload(int pixel_size, const char *chars);

/* Width of a single line (stops at '\n'). */
int text_width(const char *utf8);

/* MV Window_Base.textColor(n): the 32-colour window palette, sampled from the
 * game's img/system/Window.png. Returns 0xRRGGBBAA. */
unsigned text_color(int index);

/* Draws one line with its baseline at y. Returns the advance in pixels. */
int text_draw_line(img_t *dst, int x, int y, const char *utf8, unsigned rgba);

/* Like text_draw_line, but compresses the line horizontally when it is wider
 * than maxw, mirroring Canvas fillText(text, x, y, maxWidth). */
int text_draw_line_fit(img_t *dst, int x, int y, const char *utf8,
                       unsigned rgba, int maxw);

/* Width of a line after the same maxWidth compression. */
int text_width_fit(const char *utf8, int maxw);

#endif
