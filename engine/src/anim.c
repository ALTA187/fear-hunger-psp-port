#include "anim.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "game.h"
#include "image.h"
#include "plat.h"
#include "screen.h"

#define ANIM_CACHE 48   /* 36 KB each, freed by anim_stop() */
#define ANIM_ACTIVE 6

typedef struct {
    short pattern, x, y, scale, rotation, mirror, opacity, blend;
} anim_cell;

typedef struct {
    int frame, scope, r, g, b, a, duration;
    int se_volume, se_pitch, se;        /* se: string offset */
} anim_timing;

typedef struct {
    int position, frame_count, first_frame, timing_count, first_timing;
    int sheet1, sheet2, pad;
} anim_def;

/* data/anim.bin, see tools/convert_fh.py */
static void *g_blob;
static const anim_def *g_defs;
static const int (*g_frames)[2];        /* first cell, cells */
static const anim_cell *g_cells;
static const anim_timing *g_timings;
static const char *g_strs;
static int g_def_count;

static struct anim_play {
    int active;
    int battle;     /* px,py are screen pixels, drawn at the battle scale */
    int quiet;
    int def;
    int frame;
    int duration;
    int px, py;
    int screen;
    int y_offset;
} g_play[ANIM_ACTIVE];

typedef struct {
    char key[80];
    img_t *img;
    unsigned used;
} anim_cache_entry;

static anim_cache_entry g_cache[ANIM_CACHE];
static unsigned g_cache_clock;
static int g_cache_miss;

#define ANIM_WAITING 8
static short g_waiting[ANIM_WAITING];   /* animations still to preload */
static int g_waiting_n;
static const char *g_dir;

void anim_init(const char *game_dir)
{
    char path[512];
    int size = 0;
    g_dir = game_dir;
    snprintf(path, sizeof(path), "%s/data/anim.bin", game_dir);
    if (plat_read_file(path, &g_blob, &size) < 0 || size < 20 ||
        memcmp(g_blob, "ANM1", 4) != 0) {
        plat_log("anim: no data/anim.bin");
        return;
    }
    const int *h = g_blob;
    const char *p = (const char *)(h + 5);
    g_def_count = h[1];
    g_defs = (const void *)p;       p += h[1] * (int)sizeof(anim_def);
    g_frames = (const void *)p;     p += h[2] * 8;
    g_cells = (const void *)p;      p += h[3] * (int)sizeof(anim_cell);
    g_timings = (const void *)p;    p += h[4] * (int)sizeof(anim_timing);
    g_strs = p;
    plat_log("anim: %d definition(s)", g_def_count);
}

void anim_free(void)
{
    for (int i = 0; i < ANIM_CACHE; i++) {
        if (g_cache[i].img) {
            img_free(g_cache[i].img);
            g_cache[i].img = NULL;
        }
    }
}

void anim_stop(void)
{
    g_waiting_n = 0;
    for (int i = 0; i < ANIM_ACTIVE; i++)
        g_play[i].active = 0;
    for (int i = 0; i < ANIM_CACHE; i++) {
        if (g_cache[i].img)
            img_free(g_cache[i].img);
        g_cache[i].img = NULL;
        g_cache[i].key[0] = 0;
    }
}

static const anim_def *find_def(int id)
{
    return id > 0 && id < g_def_count && g_defs[id].frame_count > 0
               ? &g_defs[id] : NULL;
}

static void play_timings(struct game *g, const anim_def *def, int frame)
{
    (void)g;
    for (int i = 0; i < def->timing_count; i++) {
        const anim_timing *t = &g_timings[def->first_timing + i];
        if (t->frame != frame)
            continue;
        if (t->scope == 2 && t->a > 0 && t->duration > 0)
            screen_start_flash(t->r, t->g, t->b, t->a, t->duration * 4);
        if (g_strs[t->se])
            audio_play_se_pitch(g_strs + t->se, t->se_volume, t->se_pitch);
    }
}

static struct anim_play *begin(struct game *g, int animation_id, int px,
                               int py, int height, int battle, int quiet)
{
    const anim_def *def = find_def(animation_id);
    if (!def)
        return NULL;
    struct anim_play *p = &g_play[0];
    for (int i = 0; i < ANIM_ACTIVE; i++) {
        if (!g_play[i].active) {
            p = &g_play[i];
            break;
        }
        if (g_play[i].duration < p->duration)
            p = &g_play[i];
    }
    p->active = 1;
    p->battle = battle;
    p->quiet = quiet;
    p->def = (int)(def - g_defs);
    p->frame = 0;
    p->duration = def->frame_count * 4 + 1;
    p->px = px;
    p->py = py;
    p->screen = def->position == 3;
    if (def->position == 0)
        p->y_offset = -height;
    else if (def->position == 1)
        p->y_offset = -height / 2;
    else
        p->y_offset = 0;
    if (!quiet)
        play_timings(g, def, 0);
    /* On the map each animation is logged once: events that repeat one (flies)
     * would write to the memory stick all the time. */
    static unsigned char logged[128];
    unsigned id = (unsigned)animation_id & 1023;
    if (battle || !(logged[id >> 3] >> (id & 7) & 1))
        plat_log("anim: %d at %d,%d pos %d (%d frames)%s", animation_id, px, py,
                 def->position, def->frame_count, battle ? " battle" : "");
    logged[id >> 3] |= (unsigned char)(1u << (id & 7));
    return p;
}

int anim_start(struct game *g, int animation_id, int px, int py)
{
    struct anim_play *p = begin(g, animation_id, px, py, MV_TILE, 0, 0);
    return p ? p->duration : 0;
}

int anim_start_battle(struct game *g, int animation_id, int cx, int feet,
                      int height, int quiet)
{
    struct anim_play *p = begin(g, animation_id, cx, feet, height, 1, quiet);
    return p ? p->duration : 0;
}

void anim_update(struct game *g)
{
    for (int i = 0; i < ANIM_ACTIVE; i++) {
        struct anim_play *p = &g_play[i];
        if (!p->active)
            continue;
        const anim_def *def = &g_defs[p->def];
        if (p->duration > 0)
            p->duration--;
        if (p->duration > 0 && p->duration % 4 == 0) {
            int index = def->frame_count - (p->duration + 3) / 4;
            if (index < 0)
                index = 0;
            if (index >= def->frame_count)
                index = def->frame_count - 1;
            if (index != p->frame) {
                p->frame = index;
                if (!p->quiet)
                    play_timings(g, def, index);
            }
        }
        if (p->duration <= 0)
            p->active = 0;
    }
}

/* toned: battle animations sit on a scene that already has the screen tone;
 * on the map the tone comes later, over everything. */
static const img_t *cell_image(struct game *g, const char *sheet, int cell,
                               int toned, int additive)
{
    static unsigned cache_tone;
    unsigned tone = toned ? screen_tone_key() : 0;
    char key[80], file[72];
    snprintf(file, sizeof(file), "%s_%d", sheet, cell);
    snprintf(key, sizeof(key), "%s%s", tone && additive ? "+" : "", file);
    if (tone != cache_tone) {
        for (int i = 0; i < ANIM_CACHE; i++) {
            if (g_cache[i].img)
                img_free(g_cache[i].img);
            g_cache[i].img = NULL;
            g_cache[i].key[0] = 0;
        }
        cache_tone = tone;
    }
    for (int i = 0; i < ANIM_CACHE; i++)
        if (g_cache[i].key[0] && strcmp(g_cache[i].key, key) == 0) {
            g_cache[i].used = ++g_cache_clock;
            return g_cache[i].img;
        }
    g_cache_miss = 1;
    char path[512];
    snprintf(path, sizeof(path), "%s/img/anim_cells/%s.png", g->game_dir, file);
    img_t *im = NULL;
    if (img_load_png(&im, path) != 0)
        im = NULL;   /* cached too: do not look for it again every frame */
    if (im && tone && additive)
        screen_apply_tone_additive(im->px, im->w * im->h);
    else if (im && tone)
        screen_apply_tone(im->px, im->w * im->h);
    int slot = 0;       /* a free entry, else the least recently used one */
    for (int i = 0; i < ANIM_CACHE; i++) {
        if (!g_cache[i].key[0]) {
            slot = i;
            break;
        }
        if (g_cache[i].used < g_cache[slot].used)
            slot = i;
    }
    g_cache[slot].used = ++g_cache_clock;
    if (g_cache[slot].img)
        img_free(g_cache[slot].img);
    g_cache[slot].img = im;
    snprintf(g_cache[slot].key, sizeof(g_cache[slot].key), "%s", key);
    return im;
}

void anim_preload(int animation_id)
{
    const anim_def *def = find_def(animation_id);
    if (!def)
        return;
    for (int i = 0; i < def->timing_count; i++)
        if (g_strs[g_timings[def->first_timing + i].se])
            audio_preload_se(g_strs + g_timings[def->first_timing + i].se);
    for (int i = 0; i < g_waiting_n; i++)
        if (g_waiting[i] == animation_id)
            return;
    if (g_waiting_n < ANIM_WAITING)
        g_waiting[g_waiting_n++] = (short)animation_id;
}

/* Decodes the next missing image of the waiting (battle) animations: opening
 * a PNG costs 3-5 ms, too much for the frame that has to draw it. */
int anim_preload_step(struct game *g)
{
    while (g_waiting_n > 0) {
        const anim_def *def = find_def(g_waiting[0]);
        g_cache_miss = 0;
        for (int f = 0; f < def->frame_count; f++)
            for (int i = 0; i < g_frames[def->first_frame + f][1]; i++) {
                const anim_cell *c = &g_cells[g_frames[def->first_frame + f][0] + i];
                const char *sheet = g_strs + (c->pattern < 100 ? def->sheet1
                                                               : def->sheet2);
                if (c->pattern < 0 || !sheet[0])
                    continue;
                cell_image(g, sheet, c->pattern < 100 ? c->pattern
                                                      : c->pattern - 100,
                           0, c->blend == 1);
                if (g_cache_miss)
                    return 1;
            }
        g_waiting_n--;
        memmove(g_waiting, g_waiting + 1,
                sizeof(g_waiting[0]) * (size_t)g_waiting_n);
    }
    return 0;
}

static void draw_play(struct game *g, const struct anim_play *p)
{
    const anim_def *def = &g_defs[p->def];
    if (p->frame < 0 || p->frame >= def->frame_count)
        return;
    int bx = p->px, by = p->py + p->y_offset;
    if (p->screen) {
        bx = g->width / 2;
        by = g->height / 2;
    } else if (!p->battle) {
        bx -= g->camx;
        by -= g->camy;
    }
    /* 48 px of the original are 21 here in a battle and 32 on the map. */
    int num = p->battle ? 21 : 32;
    const int *frame = g_frames[def->first_frame + p->frame];
    int x0 = g->width, y0 = g->height, x1 = 0, y1 = 0;
    for (int i = 0; i < frame[1]; i++) {        /* the area it covers */
        const anim_cell *c = &g_cells[frame[0] + i];
        if (c->pattern < 0)
            continue;
        int size = 192 * c->scale / 100 * num / 48;
        int cx = bx + c->x * num / 48, cy = by + c->y * num / 48;
        size = size > 288 ? 288 : size;
        int e = (c->rotation ? size * 3 / 4 : size / 2) + 2;
        x0 = cx - e < x0 ? cx - e : x0;
        y0 = cy - e < y0 ? cy - e : y0;
        x1 = cx + e > x1 ? cx + e : x1;
        y1 = cy + e > y1 ? cy + e : y1;
    }
    if (x1 > x0 && y1 > y0)
        game_lit_rect(g, x0, y0, x1, y1);
    for (int i = 0; i < frame[1]; i++) {
        const anim_cell *c = &g_cells[frame[0] + i];
        if (c->pattern < 0)
            continue;
        const char *sheet = g_strs + (c->pattern < 100 ? def->sheet1 : def->sheet2);
        int cell = c->pattern < 100 ? c->pattern : c->pattern - 100;
        if (!sheet[0])
            continue;
        const img_t *im = cell_image(g, sheet, cell, 0,
                                     c->blend == 1);
        if (!im)
            continue;
        int size = 192 * c->scale / 100 * num / 48;
        int ox = c->x * num / 48, oy = c->y * num / 48;
        if (size < 1)
            continue;
        /* MV can draw a 576px cell; at 480x272 that fill cost is not worth
         * it.  Capping keeps the effect readable and the PSP above 20 fps. */
        if (size > 288)
            size = 288;
        int dx = bx + ox - size / 2;
        int dy = by + oy - size / 2;
        if (c->rotation) {
            img_blit_rot_ex(g->view, im, 0, 0, im->w, im->h,
                            bx + ox, by + oy, size, size,
                            c->rotation, c->opacity, c->mirror,
                            c->blend == 1);
        } else {
            img_blit_scaled_ex(g->view, im, 0, 0, im->w, im->h, dx, dy,
                               size, size, c->opacity, c->mirror,
                               c->blend == 1);
        }
    }
}

int anim_active(void)
{
    for (int i = 0; i < ANIM_ACTIVE; i++)
        if (g_play[i].active)
            return 1;
    return 0;
}

void anim_draw(struct game *g)
{
    int busy = 0;
    for (int i = 0; i < ANIM_ACTIVE; i++)
        if (g_play[i].active) {
            draw_play(g, &g_play[i]);
            busy = 1;
        }
    if (!busy)
        anim_preload_step(g);
}
