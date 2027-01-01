/* Screen effects for the PoC: pictures, weather, tint, flash and shake.
 *
 * The maths follows the game's own js/rpg_core.js (Weather, ScreenSprite,
 * ToneSprite) and js/rpg_objects.js (Game_Picture / Game_Screen).  Pictures
 * live in screen space, above the map and below the message window, like
 * Sprite_Picture in Spriteset_Base.
 */
#ifndef MVPSP_SCREEN_H
#define MVPSP_SCREEN_H

#include "image.h"
#include "plat.h"

#define MV_MAX_PICTURES 50

typedef struct {
    int r, g, b;   /* -255..255 */
    int gray;      /* 0..255 */
} mv_tone;

void screen_init(const char *game_dir);
void screen_free(void);
void screen_update(void);

/* --- pictures (commands 231..235) --------------------------------------- */

void screen_show_picture(int id, const char *name, int origin, int x, int y,
                         int scale_x, int scale_y, int opacity, int blend);
void screen_move_picture(int id, int origin, int x, int y, int scale_x,
                         int scale_y, int opacity, int blend, int duration);
void screen_rotate_picture(int id, int speed);
void screen_tint_picture(int id, const mv_tone *tone, int duration);
void screen_erase_picture(int id);

/* 1 while the picture is still interpolating towards its move target. */
int screen_picture_moving(int id);

int screen_has_pictures(void);
void screen_draw_pictures(img_t *dst);
void screen_draw_pictures_in(img_t *dst, int x0, int y0, int x1, int y1);
/* The same for the GE: fills out[] and returns how many, or -1 when it cannot
 * draw them (turned, toned, blended); bars: see plat_scene. */
int screen_gpu_pictures(plat_pic *out, int max, int *bars);
/* 0 without pictures; the same number while none of them changes. */
unsigned screen_pictures_key(void);
/* The box around the pictures of a dst_w x dst_h frame, when all of them are
 * ordinary small ones (a HUD, an icon); else 0. */
int screen_small_pictures(int dst_w, int dst_h, int *x0, int *y0, int *x1, int *y1);

/* --- screen effects (commands 223..225, 236) ---------------------------- */

void screen_start_tint(const mv_tone *tone, int duration);
/* Sets the tone at once, without a log line (day/night clock). */
void screen_set_tone(const mv_tone *tone);
void screen_start_flash(int r, int g, int b, int a, int duration);
void screen_start_shake(int power, int speed, int duration);
void screen_change_weather(const char *type, int power, int duration);

/* 1 while tint/flash/shake still has frames left. */
int screen_effect_busy(void);
/* 1 while the weather power is still interpolating. */
int screen_weather_busy(void);

void screen_draw_weather(img_t *dst);

/* Weather dimmer (power * 6).  The RGBA->BGR565 conversion fuses this pass so
 * the 480x272 blend is not done twice. */
const unsigned char *screen_weather_dim_table(int *dim);

/* Applied to the RGBA view before the 16-bit conversion. */
void screen_apply_tone(unsigned char *rgba, int pixels);
/* For pictures blended additively onto a toned scene: only the desaturation
 * applies to them, the offset is already in the scene. */
void screen_apply_tone_additive(unsigned char *rgba, int pixels);
/* Identifies the current tone (0 = none). */
unsigned screen_tone_key(void);
int screen_tone_plain(int rgb[3]);
int screen_has_weather(void);
/* The current tone as a table over BGR565 pixels, so that the framebuffer
 * conversion can apply it in the same pass.  NULL without a tone.  Small
 * changes (the day/night clock) are rebuilt over a few frames. */
const unsigned short *screen_tone_lut(void);
int screen_tone_is_black(void);
void screen_apply_tone_rect(unsigned char *rgba, int w, int h, int x0, int y0,
                            int x1, int y1);
void screen_flash_rgba(int *r, int *g, int *b, int *a);
int screen_shake_x(void);

#include <stdio.h>
int screen_save(FILE *f);
int screen_load(FILE *f);

#endif
