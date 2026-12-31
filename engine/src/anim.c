#include "anim.h"

#include <math.h>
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
    int x0, y0, x1, y1;     /* the part that is not transparent */
    unsigned used;
} anim_cache_entry;

static anim_cache_entry g_cache[ANIM_CACHE];
static unsigned g_cache_clock;
static int g_cache_miss;

#define ANIM_WAITING 8
static short g_waiting[ANIM_WAITING];   /* animations still to preload */
static int g_waiting_n;
static int g_waiting_left;              /* images they may still load */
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

static void find_box(anim_cache_entry *e)
{
    const img_t *im = e->img;
    e->x0 = e->y0 = e->x1 = e->y1 = 0;
    if (!im)
        return;
    e->x0 = im->w;
    e->y0 = im->h;
    for (int y = 0; y < im->h; y++)
        for (int x = 0; x < im->w; x++)
            if (im->px[((size_t)y * im->w + x) * 4 + 3]) {
                if (x < e->x0) e->x0 = x;
                if (x >= e->x1) e->x1 = x + 1;
                if (y < e->y0) e->y0 = y;
                e->y1 = y + 1;
            }
}

/* toned: battle animations sit on a scene that already has the screen tone;
 * on the map the tone comes later, over everything. */
static const anim_cache_entry *cell_image(struct game *g, const char *sheet, int cell,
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
            return &g_cache[i];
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
    find_box(&g_cache[slot]);
    snprintf(g_cache[slot].key, sizeof(g_cache[slot].key), "%s", key);
    return &g_cache[slot];
}

void anim_preload(int animation_id)
{
    const anim_def *def = find_def(animation_id);
    if (!def)
        return;
    for (int k = 0; k < 2 * def->timing_count; k++) {   /* frame 0 comes first */
        const anim_timing *t = &g_timings[def->first_timing + k % def->timing_count];
        if (g_strs[t->se] && (t->frame > 0) == (k >= def->timing_count))
            audio_preload_se(g_strs + t->se);
    }
    for (int i = 0; i < g_waiting_n; i++)
        if (g_waiting[i] == animation_id)
            return;
    if (g_waiting_n == 0)
        g_waiting_left = ANIM_CACHE;    /* more would push each other out */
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
                if (g_cache_miss) {
                    if (--g_waiting_left <= 0)
                        g_waiting_n = 0;
                    return 1;
                }
            }
        g_waiting_n--;
        memmove(g_waiting, g_waiting + 1,
                sizeof(g_waiting[0]) * (size_t)g_waiting_n);
    }
    return 0;
}

#define MAX_CELLS 32

static void draw_play(struct game *g, const struct anim_play *p, int playing)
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
    static struct {
        const img_t *im;
        int cx, cy, size, x0, y0, x1, y1;
    } part[MAX_CELLS];
    int n = 0, count = frame[1] < MAX_CELLS ? frame[1] : MAX_CELLS;
    int x0 = g->width, y0 = g->height, x1 = 0, y1 = 0;
    for (int i = 0; i < count; i++) {           /* where each cell is visible */
        const anim_cell *c = &g_cells[frame[0] + i];
        part[i].im = NULL;
        if (c->pattern < 0)
            continue;
        const char *sheet = g_strs + (c->pattern < 100 ? def->sheet1 : def->sheet2);
        if (!sheet[0])
            continue;
        const anim_cache_entry *e =
            cell_image(g, sheet, c->pattern < 100 ? c->pattern : c->pattern - 100,
                       0, c->blend == 1);
        /* MV can draw a 576px cell; at 480x272 that fill cost is not worth
         * it.  Capping keeps the effect readable and the PSP above 20 fps. */
        int size = 192 * c->scale / 100 * num / 48;
        size = size > 288 ? 288 : size;
        if (!e->img || e->x1 <= e->x0 || size < 1)
            continue;
        int cx = bx + c->x * num / 48, cy = by + c->y * num / 48;
        float kx = (float)size / e->img->w, ky = (float)size / e->img->h;
        float u0 = e->x0 * kx - size / 2, u1 = e->x1 * kx - size / 2;
        float v0 = e->y0 * ky - size / 2, v1 = e->y1 * ky - size / 2;
        if (c->mirror) {
            float u = u0;
            u0 = -u1;
            u1 = -u;
        }
        if (c->rotation) {                      /* the box around the turned box */
            float rad = c->rotation * 3.14159265f / 180.0f;
            float co = cosf(rad), si = sinf(rad);
            float mu = (u0 + u1) / 2, mv = (v0 + v1) / 2;
            float hu = (u1 - u0) / 2, hv = (v1 - v0) / 2;
            float mx = mu * co - mv * si, my = mu * si + mv * co;
            float hx = fabsf(hu * co) + fabsf(hv * si);
            float hy = fabsf(hu * si) + fabsf(hv * co);
            u0 = mx - hx;
            u1 = mx + hx;
            v0 = my - hy;
            v1 = my + hy;
        }
        part[i].x0 = cx + (int)floorf(u0) - 2;
        part[i].y0 = cy + (int)floorf(v0) - 2;
        part[i].x1 = cx + (int)ceilf(u1) + 2;
        part[i].y1 = cy + (int)ceilf(v1) + 2;
        part[i].im = e->img;
        part[i].cx = cx;
        part[i].cy = cy;
        part[i].size = size;
        x0 = part[i].x0 < x0 ? part[i].x0 : x0;
        y0 = part[i].y0 < y0 ? part[i].y0 : y0;
        x1 = part[i].x1 > x1 ? part[i].x1 : x1;
        y1 = part[i].y1 > y1 ? part[i].y1 : y1;
        n++;
    }
    /* The scene is lit under the cells before they are drawn: one box each for
     * a pair of coins, else one for all (there is room for a dozen boxes). */
    if (n > 2 || (n > 0 && playing > 1))
        game_lit_rect(g, x0, y0, x1, y1);
    else
        for (int i = 0; i < count; i++)
            if (part[i].im)
                game_lit_rect(g, part[i].x0, part[i].y0, part[i].x1, part[i].y1);
    for (int i = 0; i < count; i++) {
        const anim_cell *c = &g_cells[frame[0] + i];
        const img_t *im = part[i].im;
        int size = part[i].size;
        if (!im)
            continue;
        img_clip(part[i].x0, part[i].y0, part[i].x1, part[i].y1);
        if (c->rotation)
            img_blit_rot_ex(g->view, im, 0, 0, im->w, im->h,
                            part[i].cx, part[i].cy, size, size,
                            c->rotation, c->opacity, c->mirror,
                            c->blend == 1);
        else
            img_blit_scaled_ex(g->view, im, 0, 0, im->w, im->h,
                               part[i].cx - size / 2, part[i].cy - size / 2,
                               size, size, c->opacity, c->mirror,
                               c->blend == 1);
    }
    img_clip_off();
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
        busy += g_play[i].active != 0;
    for (int i = 0; i < ANIM_ACTIVE; i++)
        if (g_play[i].active)
            draw_play(g, &g_play[i], busy);
    if (!busy || g->choice_active)
        anim_preload_step(g);
}
