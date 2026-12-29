/* Map animations for command 212 (Show Animation).
 *
 * tools/convert_fh.py writes data/anim.bin
 * and img/anim_cells/<sheet>_<cell>.png at 96x96.  This module is the small
 * runtime: it advances MV's 4-ticks-per-frame timing, plays the timing SE /
 * screen flashes and blits the cellules around the target.
 */
#ifndef MVPSP_ANIM_H
#define MVPSP_ANIM_H

struct game;

void anim_init(const char *game_dir);
void anim_free(void);
void anim_stop(void);

/* Starts an animation at a character's bottom-centre map pixel. Returns the
 * MV duration in 60 Hz ticks (0 when the animation is missing). */
int anim_start(struct game *g, int animation_id, int px, int py);

/* Same for a battler: bottom centre and height in screen pixels, drawn at the
 * battle scale (816x624 on 356x272).  quiet skips the timing
 * sounds/flashes, for the 2nd.. target of one action. */
int anim_start_battle(struct game *g, int animation_id, int cx, int feet,
                      int height, int quiet);

/* Battle: loads the images and sounds of an animation before it is needed,
 * one image per idle frame (anim_draw) or per anim_preload_step() call, which
 * returns 0 when nothing is left. */
void anim_preload(int animation_id);
int anim_preload_step(struct game *g);
void anim_update(struct game *g);
int anim_active(void);
void anim_draw(struct game *g);

#endif
