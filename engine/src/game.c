#include "game.h"
#include "terms.h"

#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "plat.h"
#include "script.h"
#include "text.h"
#include "ui.h"
#include "battle.h"
#include "audio.h"
#include "screen.h"
#include "anim.h"

#define VIEW_W 480
#define VIEW_H 272
/* MV move speed 4 is 1/16 tile per tick, dashing (speed 5) twice that. */
#define WALK_SPEED 2
#define DASH_SPEED 4
/* Walk animation: MV's counter grows 1.5 per tick and steps the pattern at
 * (9 - speed) * 3, i.e. every 10 ticks walking and 8 dashing. */
#define WALK_ANIM_TICKS 10
#define DASH_ANIM_TICKS 8

/* MV's message window is 180/720 of the screen tall: 68px at 272, four lines
 * of ~13.5px with the 28px font (11px here). */
#define MSG_LINES 4
#define MSG_WIN_H 78
#define MSG_FONT 12
#define MSG_PAD 8
#define MSG_FACE 54

/* One 480x272 scratch frame shared by the encounter zoom and the menu/shop
 * background snapshot (they are never active at the same time).  Static so the
 * tight PSP heap is not touched, and shared so the BSS does not cost another
 * 500 KB of the module's RAM. */
static unsigned char g_scene_px[VIEW_W * VIEW_H * 4]
    __attribute__((aligned(64)));

/* Tile-layer cache: the lower map layer is rendered at a tile-aligned camera
 * origin with a 32px margin, then blitted at the camera's sub-tile offset.
 * The costly tile blits only run when the camera crosses a 32px boundary or
 * the tile animation phase changes; walking between those points reuses the
 * cache.  The upper layer (tree tops etc.) stays live because it must draw
 * over the characters. */
#define TILE_CACHE_W (VIEW_W + 64)
#define TILE_CACHE_H (VIEW_H + 64)
static unsigned g_tile_rev;             /* counts changes of the tile cache */
static unsigned char g_tile_px[TILE_CACHE_W * TILE_CACHE_H * 4]
    __attribute__((aligned(64)));
static img_t g_tile_img = {TILE_CACHE_W, TILE_CACHE_H, 0, g_tile_px};
static int g_tile_valid;
static int g_tile_map = -1, g_tile_camx, g_tile_camy, g_tile_phase;

/* Scratch for the one-tile strip rendered when the lower cache scrolls by a
 * tile (largest strip: TILE_CACHE_W x MV_TILE). */
static unsigned char g_strip_px[TILE_CACHE_W * MV_TILE * 4]
    __attribute__((aligned(64)));

/* Transparent where a parallax shows through, else black. */
static void tile_clear(img_t *im, int x, int y, int w, int h)
{
    if (!mv_tile_holes) {
        img_fill(im, x, y, w, h, 0x000000FF);
        return;
    }
    for (int i = 0; i < h; i++)
        memset(im->px + ((size_t)(y + i) * im->w + x) * 4, 0, (size_t)w * 4);
}

static void cache_clear_rect(int x, int y, int w, int h)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > TILE_CACHE_W) w = TILE_CACHE_W - x;
    if (y + h > TILE_CACHE_H) h = TILE_CACHE_H - y;
    if (w > 0 && h > 0)
        tile_clear(&g_tile_img, x, y, w, h);
}

/* Overlapping 32-bit shift: dir > 0 copies toward lower addresses (dst < src),
 * dir < 0 toward higher addresses (dst > src).  Newlib's memmove on the PSP
 * ran ~10 ms for the 650 KB cache shift; this word loop is several times
 * faster. */
static void shift_words(uint32_t *dst, const uint32_t *src, size_t n, int dir)
{
    if (dir > 0) {
        size_t i = 0;
        for (; i + 4 <= n; i += 4) {
            dst[i] = src[i];
            dst[i + 1] = src[i + 1];
            dst[i + 2] = src[i + 2];
            dst[i + 3] = src[i + 3];
        }
        for (; i < n; i++)
            dst[i] = src[i];
    } else {
        size_t i = n;
        for (; i >= 4; i -= 4) {
            dst[i - 1] = src[i - 1];
            dst[i - 2] = src[i - 2];
            dst[i - 3] = src[i - 3];
            dst[i - 4] = src[i - 4];
        }
        while (i > 0) {
            i--;
            dst[i] = src[i];
        }
    }
}

/* Scrolls the lower cache by one tile in direction dir (+1 right/down,
 * -1 left/up) and renders only the newly exposed strip. */
static void cache_scroll_h(game *g, int dir, int camx0, int camy0, int phase)
{
    size_t row = (size_t)TILE_CACHE_W * 4;
    img_t strip = {MV_TILE, TILE_CACHE_H, 0, g_strip_px};
    uint32_t *px32 = (uint32_t *)(void *)g_tile_px;
    for (int y = 0; y < TILE_CACHE_H; y++) {
        uint32_t *rp = px32 + (size_t)y * TILE_CACHE_W;
        if (dir > 0)
            shift_words(rp, rp + MV_TILE, TILE_CACHE_W - MV_TILE, 1);
        else
            shift_words(rp + MV_TILE, rp, TILE_CACHE_W - MV_TILE, -1);
    }
    tile_clear(&strip, 0, 0, strip.w, strip.h);
    int strip_x = dir > 0 ? camx0 + (TILE_CACHE_W - MV_TILE) : camx0;
    mv_render_view_lower(&strip, &g->map, &g->ts, strip_x, camy0, phase);
    int dst_x = dir > 0 ? (TILE_CACHE_W - MV_TILE) : 0;
    for (int y = 0; y < TILE_CACHE_H; y++)
        memcpy(g_tile_px + (size_t)y * row + (size_t)dst_x * 4,
               g_strip_px + (size_t)y * MV_TILE * 4,
               (size_t)MV_TILE * 4);
}

static void cache_scroll_v(game *g, int dir, int camx0, int camy0, int phase)
{
    size_t row = (size_t)TILE_CACHE_W * 4;
    size_t band = row * MV_TILE;
    img_t strip = {TILE_CACHE_W, MV_TILE, 0, g_strip_px};
    uint32_t *px32 = (uint32_t *)(void *)g_tile_px;
    if (dir > 0)
        shift_words(px32, px32 + TILE_CACHE_W * MV_TILE,
                    (size_t)TILE_CACHE_W * (TILE_CACHE_H - MV_TILE), 1);
    else
        shift_words(px32 + TILE_CACHE_W * MV_TILE, px32,
                    (size_t)TILE_CACHE_W * (TILE_CACHE_H - MV_TILE), -1);
    tile_clear(&strip, 0, 0, strip.w, strip.h);
    int strip_y = dir > 0 ? camy0 + (TILE_CACHE_H - MV_TILE) : camy0;
    mv_render_view_lower(&strip, &g->map, &g->ts, camx0, strip_y, phase);
    int dst_y = dir > 0 ? (TILE_CACHE_H - MV_TILE) : 0;
    memcpy(g_tile_px + row * (size_t)dst_y, g_strip_px, band);
}

/* Animates water/waterfall tiles without re-rendering the whole cache: only
 * cells containing an A1 tile are cleared and redrawn. */
static void cache_redraw_anim(game *g, int camx0, int camy0, int phase)
{
    int tx0 = camx0 / MV_TILE, ty0 = camy0 / MV_TILE;
    int tx1 = (camx0 + TILE_CACHE_W - 1) / MV_TILE;
    int ty1 = (camy0 + TILE_CACHE_H - 1) / MV_TILE;
    for (int ty = ty0; ty <= ty1; ty++) {
        for (int tx = tx0; tx <= tx1; tx++) {
            if (!mv_map_cell_has_anim(&g->map, tx, ty))
                continue;
            int dx = tx * MV_TILE - camx0;
            int dy = ty * MV_TILE - camy0;
            g_tile_rev++;
            cache_clear_rect(dx, dy, MV_TILE, MV_TILE);
            mv_render_cell_lower(&g_tile_img, &g->map, &g->ts, tx, ty, dx, dy,
                                 phase);
        }
    }
}

static void present(game *g);
static void toned_rect(game *g, int x, int y, int w, int h, int opaque);
static void window_clear(img_t *m);
static void window_plate(img_t *m, int x, int y, int w, int h, unsigned base);
static void blit_window(game *g, img_t *dst, img_t *src, int sw, int sh,
                        int dx, int dy);
static void map_name_build(game *g);
static void followers_gather(game *g);
static void title_open(game *g);
static void choice_rect(game *g, int *x, int *y, int *w, int *h);
#define PRETITLE_MAP 72
#define CE_TORCH 289
#define CE_PHASE 257
#define CHOICE_ROWS 8            /* more choices scroll */
static void menu_text(img_t *v, int x, int y, const char *s, unsigned col);
static void menu_open(game *g);
static void menu_update(game *g, int buttons);
static void menu_draw(game *g);
static void shop_update(game *g, int buttons);
static void shop_draw(game *g);
static void title_update(game *g, int buttons);
static void title_draw(game *g);

static int dir_from_buttons(int b)
{
    if (b & PB_UP)
        return 8;
    if (b & PB_DOWN)
        return 2;
    if (b & PB_LEFT)
        return 4;
    if (b & PB_RIGHT)
        return 6;
    return 0;
}

static int reverse_dir(int d)
{
    switch (d) {
    case 2: return 8;
    case 8: return 2;
    case 4: return 6;
    case 6: return 4;
    default: return d;
    }
}

static int can_walk(game *g, int d)
{
    int cx = g->px / MV_TILE;
    int cy = g->py / MV_TILE;
    int nx = cx, ny = cy;
    switch (d) {
    case 2: ny++; break;
    case 8: ny--; break;
    case 4: nx--; break;
    case 6: nx++; break;
    default: return 0;
    }
    if (nx < 0 || ny < 0 || nx >= g->map.width || ny >= g->map.height)
        return 0;
    if (!mv_is_passable(&g->map, &g->ts, cx, cy, d))
        return 0;
    if (!mv_is_passable(&g->map, &g->ts, nx, ny, reverse_dir(d)))
        return 0;
    /* events block the tile unless they are through/above/below priority 1 */
    for (int i = 0; i < g->map.event_count; i++) {
        const mv_event *ev = &g->map.events[i];
        if (ev->erased)
            continue;
        if (ev->x != nx || ev->y != ny)
            continue;
        if (ev->priority == 1 && !ev->through && ev->page_index >= 0)
            return 0;
    }
    return 1;
}

/* --- followers ---------------------------------------------------------- */

static void followers_gather(game *g)
{
    for (int i = 0; i < 3; i++) {
        g->fol[i].fx = g->fol[i].tx = g->px;
        g->fol[i].fy = g->fol[i].ty = g->py;
        g->fol[i].dir = g->dir;
    }
}

/* The player leaves (px,py): everybody takes the place of the one in front. */
static void followers_step(game *g)
{
    for (int i = 2; i >= 0; i--) {
        g->fol[i].fx = g->fol[i].tx;
        g->fol[i].fy = g->fol[i].ty;
        g->fol[i].tx = i ? g->fol[i - 1].tx : g->px;
        g->fol[i].ty = i ? g->fol[i - 1].ty : g->py;
        int dx = g->fol[i].tx - g->fol[i].fx, dy = g->fol[i].ty - g->fol[i].fy;
        if (dx || dy)
            g->fol[i].dir = abs(dx) > abs(dy) ? (dx > 0 ? 6 : 4)
                                              : (dy > 0 ? 2 : 8);
    }
}

static void follower_pos(game *g, int i, int *x, int *y)
{
    if (g->jump_count > 0) {
        *x = g->fol[i].tx - (g->fol[i].tx - g->fol[i].fx) * g->jump_count /
                                g->jump_total;
        *y = g->fol[i].ty - (g->fol[i].ty - g->fol[i].fy) * g->jump_count /
                                g->jump_total;
        return;
    }
    int left = 0;       /* they arrive together with the player */
    if (g->moving)
        left = abs(g->tx * MV_TILE - g->px) + abs(g->ty * MV_TILE - g->py);
    *x = g->fol[i].tx - (g->fol[i].tx - g->fol[i].fx) * left / MV_TILE;
    *y = g->fol[i].ty - (g->fol[i].ty - g->fol[i].fy) * left / MV_TILE;
}

/* GALV_JumpAbility: up to two tiles ahead over anything, onto a passable tile
 * without a blocking event; on the spot when there is none.  (The game uses
 * neither blocking regions nor <blockJump>.) */
static void jump_start(game *g)
{
    int x = g->moving ? g->tx : g->px / MV_TILE;
    int y = g->moving ? g->ty : g->py / MV_TILE;
    int dx = g->dir == 6 ? 1 : g->dir == 4 ? -1 : 0;
    int dy = g->dir == 2 ? 1 : g->dir == 8 ? -1 : 0;
    int dist = 2;
    for (; dist > 0; dist--) {
        int nx = x + dx * dist, ny = y + dy * dist, blocked = 0;
        if (nx < 0 || ny < 0 || nx >= g->map.width || ny >= g->map.height ||
            !mv_is_passable(&g->map, &g->ts, nx, ny, g->dir))
            continue;
        for (int i = 0; i < g->map.event_count && !blocked; i++) {
            const mv_event *ev = &g->map.events[i];
            blocked = !ev->erased && ev->x == nx && ev->y == ny &&
                      ev->priority == 1 && !ev->through && ev->page_index >= 0;
        }
        if (!blocked)
            break;
    }
    int fx[3], fy[3];
    for (int i = 0; i < 3; i++)
        follower_pos(g, i, &fx[i], &fy[i]);
    g->tx = x + dx * dist;
    g->ty = y + dy * dist;
    g->jump_x = g->px;
    g->jump_y = g->py;
    g->jump_peak = 10 + dist - 4;       /* Game_CharacterBase.jump, speed 4 */
    g->jump_count = g->jump_total = g->jump_peak * 2;
    g->moving = 0;
    for (int i = 0; i < 3; i++) {       /* Game_Followers.jumpAll */
        g->fol[i].fx = fx[i];
        g->fol[i].fy = fy[i];
        g->fol[i].tx = g->tx * MV_TILE;
        g->fol[i].ty = g->ty * MV_TILE;
        int ax = g->fol[i].tx - fx[i], ay = g->fol[i].ty - fy[i];
        if (ax || ay)
            g->fol[i].dir = abs(ax) > abs(ay) ? (ax > 0 ? 6 : 4)
                                              : (ay > 0 ? 2 : 8);
    }
    audio_play_se_pitch("Jump1", 80, 150);
    plat_log("jump: %d tile(s) to (%d,%d)", dist, g->tx, g->ty);
}

static int jump_height(const game *g)
{
    int d = g->jump_count - g->jump_peak;
    return g->jump_count > 0 ? (g->jump_peak * g->jump_peak - d * d) / 2 : 0;
}

static int route_tile_ok(game *g, int x, int y, int d)
{
    int nx = x, ny = y;
    switch (d) {
    case 2: ny++; break;
    case 8: ny--; break;
    case 4: nx--; break;
    case 6: nx++; break;
    default: return 0;
    }
    if (nx < 0 || ny < 0 || nx >= g->map.width || ny >= g->map.height)
        return 0;
    return mv_is_passable(&g->map, &g->ts, x, y, d) &&
           mv_is_passable(&g->map, &g->ts, nx, ny, reverse_dir(d));
}

static int load_json_file(const char *dir, const char *name, json_doc *doc,
                          void **blob)
{
    char path[512];
    int size = 0;
    snprintf(path, sizeof(path), "%s/data/%s", dir, name);
    if (plat_read_file(path, blob, &size) < 0)
        return -1;
    if (json_parse(doc, (const char *)*blob, size) < 0) {
        plat_free_file(*blob);
        *blob = NULL;
        return -1;
    }
    return 0;
}

/* --- event movement (Game_Character / Game_Event) ----------------------- */

static void step_xy(int d, int *x, int *y)
{
    if (d == 2) ++*y;
    else if (d == 8) --*y;
    else if (d == 4) --*x;
    else ++*x;
}

static int party_has(int actor) { return battle_in_party(actor); }

/* GameOver.png is 816x624: averaged down once, freed when the title opens. */
static img_t *over_img;
int evt_only = -2;

/* Which events have an autorun page, a parallel page or a light: most have
 * none, so the loops of every tick need not look at them. */
short ev_par[MV_MAX_EVENTS];
int ev_par_n;
static short ev_auto[MV_MAX_EVENTS], ev_light[MV_MAX_EVENTS];
static int ev_auto_n, ev_light_n;

/* Every condition of the map's pages once, and whether it held at the last
 * refresh.  Counting events set pages_dirty in every tick, but the pages only
 * change when one of these does. */
#define COND_MAX 2048
#define NOT_ZERO (-0x7FFFFFFF - 1)
static struct { const int *p; int min; } cond[COND_MAX];    /* *p >= min or NOT_ZERO */
static unsigned char cond_was[COND_MAX], cond_actor_was[32];
static int cond_actor[32], cond_actor_n, cond_only;
static int cond_n = -1;                 /* -1: refresh in any case */

static void cond_add(const int *p, int min)
{
    if (cond_n < 0)
        return;
    for (int i = cond_n - 1; i >= 0; i--)
        if (cond[i].p == p && cond[i].min == min)
            return;
    if (cond_n == COND_MAX) {
        cond_n = -1;
        return;
    }
    cond[cond_n].p = p;
    cond_was[cond_n] = 2;
    cond[cond_n++].min = min;
}

static void events_index(game *g)
{
    const evb_t *e = g->map.evb;
    ev_par_n = ev_auto_n = ev_light_n = cond_n = cond_actor_n = 0;
    cond_only = -3;                     /* the first refresh is a full one */
    for (int i = 0; i < g->map.event_count; i++) {
        const mv_event *ev = &g->map.events[i];
        int par = 0, aut = 0;
        for (int k = 0; k < ev->page_count; k++) {
            const int32_t *p = e->pages[ev->first_page + k];
            par |= p[PG_TRIGGER] == 4;
            aut |= p[PG_TRIGGER] == 3;
            if (p[PG_SW1])
                cond_add(&g->switches[p[PG_SW1]], NOT_ZERO);
            if (p[PG_SW2])
                cond_add(&g->switches[p[PG_SW2]], NOT_ZERO);
            if (p[PG_VAR])
                cond_add(&g->variables[p[PG_VAR]], p[PG_VARVAL]);
            if (p[PG_SELF])
                cond_add(&g->self_sw[i * 4 + p[PG_SELF] - 1], NOT_ZERO);
            if (p[PG_ITEM])
                cond_add(&g->items[p[PG_ITEM]], 1);
            if (p[PG_ACTOR]) {
                int a = 0;
                while (a < cond_actor_n && cond_actor[a] != p[PG_ACTOR])
                    a++;
                if (a == 32) {
                    cond_n = -1;
                } else if (a == cond_actor_n) {
                    cond_actor_was[a] = 2;
                    cond_actor[cond_actor_n++] = p[PG_ACTOR];
                }
            }
        }
        if (par)
            ev_par[ev_par_n++] = (short)i;
        if (aut)
            ev_auto[ev_auto_n++] = (short)i;
        if (e->lights[i][0] > 0)
            ev_light[ev_light_n++] = (short)i;
    }
    plat_log("pages: %d conditions, %d parallel, %d autorun, %d lights", cond_n,
             ev_par_n, ev_auto_n, ev_light_n);
}

static int conditions_same(void)
{
    if (cond_n < 0)
        return 0;
    int same = cond_only == evt_only;   /* evt_only: tests */
    cond_only = evt_only;
    for (int i = 0; i < cond_n; i++) {
        int v = *cond[i].p, on = cond[i].min == NOT_ZERO ? v != 0 : v >= cond[i].min;
        if (cond_was[i] != on) {
            cond_was[i] = (unsigned char)on;
            same = 0;
        }
    }
    for (int i = 0; i < cond_actor_n; i++) {
        int on = party_has(cond_actor[i]) != 0;
        if (cond_actor_was[i] != on) {
            cond_actor_was[i] = (unsigned char)on;
            same = 0;
        }
    }
    return same;
}

void game_pages_forget(void) { cond_only = -3; }

int pages_check, pages_wrong, pages_kept;       /* test pagecheck.txt */

void game_refresh_pages(game *g)
{
    g->pages_dirty = 0;
    if (conditions_same()) {
        pages_kept++;
        for (int i = 0; pages_check && i < g->map.event_count; i++) {
            const mv_event *ev = &g->map.events[i];
            if (!ev->erased && evt_only == -2 &&
                ev->page_index != mv_page_pick(&g->map, ev, g->switches, g->variables,
                                               g->self_sw, g->items, party_has))
                pages_wrong++;
        }
        return;
    }
    for (int i = 0; i < g->map.event_count; i++) {
        mv_event *ev = &g->map.events[i];
        if (ev->erased)
            continue;
        int page = mv_page_pick(&g->map, ev, g->switches, g->variables,
                                g->self_sw, g->items, party_has);
        if (evt_only != -2 && i != evt_only)
            page = -1;
        ev->page_index = page;
        if (ev->applied == page + 2)
            continue;
        ev->applied = page + 2;
        mv_page_motion(&g->map, ev);
        int dir = 2;
        ev->sheet[0] = 0;
        ev->tile_id = 0;
        if (mv_page_graphics(&g->map, ev, page, ev->sheet, sizeof(ev->sheet),
                             &ev->index, &dir, &ev->tile_id) == 0 &&
            ev->page_dir != dir)        /* else it keeps looking where it does */
            ev->direction = ev->page_dir = dir;
    }
}

static int event_solid_at(game *g, const mv_event *self, int x, int y)
{
    for (int i = 0; i < g->map.event_count; i++) {
        const mv_event *ev = &g->map.events[i];
        if (ev->x == x && ev->y == y && ev != self && !ev->erased &&
            ev->priority == 1 && !ev->through && ev->page_index >= 0)
            return 1;
    }
    return 0;
}

/* The player's tile; while walking it is already the next one, like MV. */
static void hero_tile(game *g, int *x, int *y)
{
    *x = g->moving ? g->tx : g->px / MV_TILE;
    *y = g->moving ? g->ty : g->py / MV_TILE;
}

static int follower_at(game *g, int x, int y)
{
    if (g->no_followers)
        return 0;
    for (int i = 0; i < 3 && i + 1 < battle_party_count(); i++)
        if (g->fol[i].tx == x * MV_TILE && g->fol[i].ty == y * MV_TILE)
            return 1;
    return 0;
}

static int terrain_tag(game *g, int x, int y)
{
    for (int z = 3; z >= 0; z--) {
        int tag = g->ts.flags[mv_map_tile(&g->map, x, y, z) & 8191] >> 12;
        if (tag > 0)
            return tag & 7;
    }
    return 0;
}

/* YEP_FootstepSounds.  scale in percent of the terrain's volume. */
static void footstep(game *g, int x, int y, int scale)
{
    if (scale <= 0 || x < 0 || y < 0 || x >= g->map.width || y >= g->map.height)
        return;
    int t = terrain_tag(g, x, y);
    int vol = g->map.steps[t].volume * scale / 100;
    if (g->map.steps[t].name[0] && vol > 0)
        audio_play_se_pitch(g->map.steps[t].name, vol, g->map.steps[t].pitch);
}

static int event_can_move(game *g, const mv_event *ev, int d)
{
    int nx = ev->x, ny = ev->y;
    step_xy(d, &nx, &ny);
    if (nx < 0 || ny < 0 || nx >= g->map.width || ny >= g->map.height)
        return 0;
    if (ev->through)
        return 1;
    int hx = g->moving ? g->tx : g->px / MV_TILE;
    int hy = g->moving ? g->ty : g->py / MV_TILE;
    return route_tile_ok(g, ev->x, ev->y, d) && !event_solid_at(g, ev, nx, ny) &&
           !(ev->priority == 1 &&
             ((nx == hx && ny == hy) || follower_at(g, nx, ny)));
}

/* One step of an event or (ev == &g->plr) of the player. */
static int char_step(game *g, mv_event *ev, int d, int turn)
{
    if (ev == &g->plr) {
        int x = g->px / MV_TILE, y = g->py / MV_TILE;
        if (turn && !ev->dir_fix)
            g->dir = d;
        if (!ev->through && !route_tile_ok(g, x, y, d))
            return 0;
        step_xy(d, &x, &y);
        if (x < 0 || y < 0 || x >= g->map.width || y >= g->map.height)
            return 0;
        g->tx = x;
        g->ty = y;
        g->moving = 1;
        g->step_dash = 0;
        followers_step(g);
        footstep(g, x, y, 120);
        return 1;
    }
    if (turn && !ev->dir_fix)
        ev->direction = d;
    if (!event_can_move(g, ev, d)) {
        /* An enemy that walks into the player (or, with <follower touch>, into
         * a follower) starts its "event touch". */
        int nx = ev->x, ny = ev->y, trig = 0, prio = 1, hx, hy;
        step_xy(d, &nx, &ny);
        hero_tile(g, &hx, &hy);
        if (((nx == hx && ny == hy) ||
             (ev->follower_touch && follower_at(g, nx, ny))) &&
            ev->priority == 1 && !script_active() && !g->msg_active &&
            mv_page_info(&g->map, ev, ev->page_index, &trig, &prio) == 0 &&
            trig == 2)
            script_start_event(g, (int)(ev - g->map.events));
        return 0;
    }
    step_xy(d, &ev->x, &ev->y);
    ev->moving = ev->moved = 1;
    ev->stop_count = 0;
    if (!ev->no_steps) {
        int hx, hy;
        hero_tile(g, &hx, &hy);
        footstep(g, ev->x, ev->y,
                 150 - 10 * (abs(hx - ev->x) + abs(hy - ev->y)));
    }
    return 1;
}

static void char_turn(game *g, mv_event *ev, int d)
{
    if (ev->dir_fix)
        return;
    if (ev == &g->plr)
        g->dir = d;
    else
        ev->direction = d;
    ev->stop_count = 0;
}

/* Direction towards the player; 0 when on the same tile. */
static int toward_player(game *g, const mv_event *ev)
{
    int dx, dy;
    hero_tile(g, &dx, &dy);
    dx -= ev->x;
    dy -= ev->y;
    if (!dx && !dy)
        return 0;
    return abs(dx) > abs(dy) ? (dx > 0 ? 6 : 4) : (dy > 0 ? 2 : 8);
}

/* Game_CharacterBase.moveDiagonally; no route of the game does it to the player,
 * who only takes the vertical part. */
static int char_step_diagonal(game *g, mv_event *ev, int horz, int vert)
{
    if (ev == &g->plr)
        return char_step(g, ev, vert, 1);
    mv_event side = *ev, up = *ev;
    step_xy(horz, &side.x, &side.y);
    step_xy(vert, &up.x, &up.y);
    int ok = (event_can_move(g, ev, vert) && event_can_move(g, &up, horz)) ||
             (event_can_move(g, ev, horz) && event_can_move(g, &side, vert));
    if (ok) {
        ev->x = side.x;
        ev->y = up.y;
        ev->moving = ev->moved = 1;
        ev->stop_count = 0;
    }
    if (!ev->dir_fix && ev->direction == reverse_dir(horz))
        ev->direction = horz;
    if (!ev->dir_fix && ev->direction == reverse_dir(vert))
        ev->direction = vert;
    return ok;
}

static int step_toward(game *g, mv_event *ev)
{
    int dx = g->px / MV_TILE - ev->x, dy = g->py / MV_TILE - ev->y;
    int d = toward_player(g, ev);
    if (!d)
        return 0;
    if (char_step(g, ev, d, 1))
        return 1;
    int other = d == 4 || d == 6 ? (dy > 0 ? 2 : dy < 0 ? 8 : 0)
                                 : (dx > 0 ? 6 : dx < 0 ? 4 : 0);
    return other && !script_active() ? char_step(g, ev, other, 1) : 0;
}

static int rot_right(int d) { return d == 2 ? 4 : d == 4 ? 8 : d == 8 ? 6 : 2; }

static void route_end(game *g, mv_event *ev)
{
    if (ev->rt_repeat) {
        ev->rt_i = 0;
        return;
    }
    ev->rt = NULL;
    if (!ev->rt_forced)
        return;
    ev->rt_forced = 0;
    evb_unref(ev->rt_evb);
    ev->rt_evb = NULL;
    if (ev == &g->plr) {
        g->route_active = 0;
        return;
    }
    /* Back to the page's own route, keeping what the forced one changed. */
    mv_event now = *ev;
    mv_page_motion(&g->map, ev);
    ev->through = now.through;
    ev->dir_fix = now.dir_fix;
    ev->speed = now.speed;
    ev->freq = now.freq;
    ev->walk_anime = now.walk_anime;
    ev->step_anime = now.step_anime;
    ev->opacity = now.opacity;
    ev->transparent = now.transparent;
}

/* Game_Character.updateRoutineMove: one command per tick. */
static void route_tick(game *g, mv_event *ev)
{
    if (ev->rt_wait > 0) {
        ev->rt_wait--;
        return;
    }
    if (ev->rt_i >= ev->rt_n) {
        route_end(g, ev);
        if (!ev->rt || ev->rt_n == 0)
            return;
    }
    const evb_t *e = ev->rt_evb ? ev->rt_evb : g->map.evb;
    int n = 0, ok = 1;
    const uint32_t *c = evb_arr(e, ev->rt[ev->rt_i], &n);
    int code = c && n ? evb_int(c[0]) : 0;
    int a = n > 1 ? evb_int(c[1]) : 0, b = n > 2 ? evb_int(c[2]) : 0;
    int player = ev == &g->plr;
    int dir = player ? g->dir : ev->direction;
    switch (code) {
    case 1: case 2: case 3: case 4: ok = char_step(g, ev, code * 2, 1); break;
    case 5: case 6: case 7: case 8:
        ok = char_step_diagonal(g, ev, code & 1 ? 4 : 6, code <= 6 ? 2 : 8);
        break;
    case 9: ok = char_step(g, ev, (rand() % 4 + 1) * 2, 1); break;
    case 10: ok = player ? 1 : step_toward(g, ev); break;
    case 11: {
        int d = player ? 0 : toward_player(g, ev);
        ok = d ? char_step(g, ev, reverse_dir(d), 1) : 1;
        break;
    }
    case 12: ok = char_step(g, ev, dir, 0); break;
    case 13: ok = char_step(g, ev, reverse_dir(dir), 0); break;
    case 14:
        if (player) {
            g->px += a * MV_TILE;
            g->py += b * MV_TILE;
        } else {
            game_place_event(g, ev, ev->x + a, ev->y + b, 0);
        }
        break;
    case 15: ev->rt_wait = a - 1; break;
    case 16: case 17: case 18: case 19: char_turn(g, ev, (code - 15) * 2); break;
    case 20: char_turn(g, ev, rot_right(dir)); break;
    case 21: char_turn(g, ev, reverse_dir(rot_right(dir))); break;
    case 22: char_turn(g, ev, reverse_dir(dir)); break;
    case 23: char_turn(g, ev, rand() & 1 ? rot_right(dir) : reverse_dir(rot_right(dir))); break;
    case 24: char_turn(g, ev, (rand() % 4 + 1) * 2); break;
    case 25: case 26: {
        int d = player ? 0 : toward_player(g, ev);
        if (d)
            char_turn(g, ev, code == 25 ? d : reverse_dir(d));
        break;
    }
    case 27: case 28:
        if (a > 0 && a < MV_SWITCHES)
            g->switches[a] = code == 27;
        g->pages_dirty = 1;
        break;
    case 29: ev->speed = a; break;
    case 30: ev->freq = a; break;
    case 31: case 32: ev->walk_anime = code == 31; break;
    case 33: case 34: ev->step_anime = code == 33; break;
    case 35: case 36: ev->dir_fix = code == 35; break;
    case 37: case 38: ev->through = code == 37; break;
    case 39: case 40: ev->transparent = code == 39; break;
    case 41:
        snprintf(player ? g->sheet : ev->sheet, MV_NAME_MAX, "%s",
                 n > 1 ? evb_str(e, c[1]) : "");
        *(player ? &g->sheet_index : &ev->index) = b;
        break;
    case 42: ev->opacity = a; break;
    case 44: {
        int m = 0;
        const uint32_t *s = n > 1 ? evb_arr(e, c[1], &m) : NULL;
        if (s && m > 2)
            audio_play_se_pitch(evb_str(e, s[0]), evb_int(s[1]), evb_int(s[2]));
        break;
    }
    case 45: {                          /* YEP_EventChasePlayer */
        const char *js = n > 1 ? evb_str(e, c[1]) : "";
        const char *p = strstr(js, "_chaseRange =");
        if (p)
            ev->chase = atoi(p + 13);
        if (strstr(js, "_alertSound"))
            ev->alert_witch = strstr(js, "witch_laugh") != NULL;
        break;
    }
    }
    if (ok || ev->rt_skip)
        ev->rt_i++;
}

int game_force_route(game *g, mv_event *ev, evb_t *e, uint32_t route)
{
    int n = 0;
    const uint32_t *r = evb_arr(e, route, &n);
    if (!r || n < 4)
        return 0;
    evb_t *old = ev->rt_evb;
    ev->rt_evb = evb_ref(e);
    evb_unref(old);
    ev->rt_repeat = evb_int(r[0]);
    ev->rt_skip = evb_int(r[1]);
    ev->rt = evb_arr(e, r[3], &ev->rt_n);
    ev->rt_i = ev->rt_wait = 0;
    ev->rt_forced = 1;
    if (ev == &g->plr)
        g->route_active = 1;
    return evb_int(r[2]) && !ev->rt_repeat;
}

void game_place_event(game *g, mv_event *ev, int x, int y, int dir)
{
    /* Events may stand outside of the map: that is how some are hidden. */
    if (ev == &g->plr) {
        x = x < 0 ? 0 : x >= g->map.width ? g->map.width - 1 : x;
        y = y < 0 ? 0 : y >= g->map.height ? g->map.height - 1 : y;
        g->px = x * MV_TILE;
        g->py = y * MV_TILE;
        g->moving = 0;
        if (dir)
            g->dir = dir;
        followers_gather(g);
        return;
    }
    ev->x = x;
    ev->y = y;
    ev->mpx = x * MV_TILE;
    ev->mpy = y * MV_TILE;
    ev->moving = 0;
    if (dir)
        ev->direction = dir;
}

/* Game_Character.findDirectionTo: first step of the shortest way within 12
 * tiles, or of the way that ends nearest to the goal. */
#define PATH_R 12
#define PATH_W (PATH_R * 2 + 1)
static int path_dir(game *g, const mv_event *ev, int gx, int gy)
{
    static unsigned char solid[PATH_W][PATH_W], from[PATH_W][PATH_W];
    static short queue[PATH_W * PATH_W];
    int ox = ev->x - PATH_R, oy = ev->y - PATH_R, dx = gx - ev->x, dy = gy - ev->y;
    if (!dx && !dy)
        return 0;
    int plain = abs(dx) > abs(dy) ? (dx > 0 ? 6 : 4) : (dy > 0 ? 2 : 8);
    if (ev->through || abs(dx) + abs(dy) == 1)
        return plain;
    memset(solid, 0, sizeof(solid));
    memset(from, 0, sizeof(from));
    for (int i = 0; i < g->map.event_count; i++) {
        const mv_event *o = &g->map.events[i];
        int x = o->x - ox, y = o->y - oy;
        if (x >= 0 && y >= 0 && x < PATH_W && y < PATH_W && o != ev &&
            !o->erased && o->priority == 1 && !o->through && o->page_index >= 0)
            solid[y][x] = 1;
    }
    int hx, hy, head = 0, tail = 0, best = -1, best_d = 1 << 20, level_end = 1, depth = 0;
    hero_tile(g, &hx, &hy);
    if (ev->priority == 1 && abs(hx - ev->x) <= PATH_R && abs(hy - ev->y) <= PATH_R)
        solid[hy - oy][hx - ox] = 1;
    queue[tail++] = PATH_R * PATH_W + PATH_R;
    from[PATH_R][PATH_R] = 1;
    while (head < tail) {
        if (head == level_end) {
            level_end = tail;
            depth++;
        }
        int c = queue[head++], x = c % PATH_W + ox, y = c / PATH_W + oy;
        int d0 = abs(gx - x) + abs(gy - y);
        if (d0 < best_d) {
            best_d = d0;
            best = c;
            if (d0 <= 1)            /* the goal's own tile is taken */
                break;
        }
        if (depth >= PATH_R)
            continue;
        for (int d = 2; d <= 8; d += 2) {
            int nx = x, ny = y;
            step_xy(d, &nx, &ny);
            int cx = nx - ox, cy = ny - oy;
            if (cx < 0 || cy < 0 || cx >= PATH_W || cy >= PATH_W || from[cy][cx] ||
                solid[cy][cx] || !route_tile_ok(g, x, y, d))
                continue;
            from[cy][cx] = (unsigned char)d;
            queue[tail++] = (short)(cy * PATH_W + cx);
        }
    }
    int start = PATH_R * PATH_W + PATH_R, d = plain;
    for (int c = best; c != start; ) {
        d = from[c / PATH_W][c % PATH_W];
        c += d == 2 ? -PATH_W : d == 8 ? PATH_W : d == 4 ? 1 : -1;
    }
    return d;
}

/* YEP_EventChasePlayer: an event sees the player within its range and only in
 * the direction it looks; it then hunts for 300 more ticks after losing sight,
 * waits 180 and walks back. */
static void chase_look(game *g, mv_event *ev)
{
    int hx, hy;
    hero_tile(g, &hx, &hy);
    if (ev->alert > 0)
        ev->alert--;
    if (ev->chase > 0 && abs(hx - ev->x) + abs(hy - ev->y) <= ev->chase &&
        toward_player(g, ev) == ev->direction) {
        if (!ev->hunt && !ev->ret) {
            ev->sx = ev->x;
            ev->sy = ev->y;
            ev->sdir = ev->direction;
        }
        if (!ev->hunt && !ev->alert) {
            ev->alert = 120;
            game_start_balloon(g, ev->mpx, ev->mpy, 1);
            audio_play_se_pitch(ev->alert_witch ? "witch_laugh" : "horror_chord",
                                100, 100);
            plat_log("chase: event %d saw the player", ev->id);
        }
        ev->hunt = 300;
        ev->ret = 0;
    } else if (ev->hunt > 0 && --ev->hunt == 0) {
        ev->ret = 1;
        ev->ret_wait = 180;
    }
}

/* 1 while the event hunts or walks back. */
static int chase_move(game *g, mv_event *ev)
{
    if (!ev->hunt && !ev->ret)
        return 0;
    if (ev->path_wait > 0) {
        ev->path_wait--;
        return 1;
    }
    int gx = ev->sx, gy = ev->sy;
    if (ev->hunt) {
        hero_tile(g, &gx, &gy);
    } else {
        if (ev->ret_wait > 0) {
            ev->ret_wait--;
            return 1;
        }
        if (ev->x == gx && ev->y == gy) {
            ev->ret = 0;
            char_turn(g, ev, ev->sdir);
            return 1;
        }
    }
    int d = path_dir(g, ev, gx, gy);
    if (d && !char_step(g, ev, d, 1))
        ev->path_wait = 4;
    return 1;
}

static void events_step(game *g)
{
    int stopped = script_active() || g->msg_active || g->choice_active;
    if (g->plr.rt_forced && !g->moving)
        route_tick(g, &g->plr);
    for (int i = 0; i < g->map.event_count; i++) {
        mv_event *ev = &g->map.events[i];
        if (ev->erased)
            continue;
        if ((ev->chase || ev->hunt) && !stopped && ev->page_index >= 0)
            chase_look(g, ev);
        if (ev->moving) {
            /* 2^speed / 256 tile per tick: speed 3 is 1 px, 4 is 2 px */
            int px = ev->speed >= 3 ? 1 << (ev->speed - 3)
                                    : !(g->frame & ((1 << (3 - ev->speed)) - 1));
            int tx = ev->x * MV_TILE, ty = ev->y * MV_TILE;
            int dx = tx - ev->mpx, dy = ty - ev->mpy;
            ev->mpx += dx > px ? px : dx < -px ? -px : dx;
            ev->mpy += dy > px ? px : dy < -px ? -px : dy;
            if (ev->mpx == tx && ev->mpy == ty)
                ev->moving = 0;
            continue;
        }
        ev->stop_count++;
        if (ev->rt_forced) {
            route_tick(g, ev);
            continue;
        }
        if (stopped || ev->page_index < 0 ||
            abs(ev->mpx - g->px) > 480 || abs(ev->mpy - g->py) > 400)
            continue;
        if (evt_only != -2 || chase_move(g, ev))
            continue;
        if (!ev->move_type)
            continue;
        if (ev->stop_count <= 30 * (5 - ev->freq))
            continue;
        if (ev->move_type == 3) {
            if (ev->rt)
                route_tick(g, ev);
            continue;
        }
        int r = rand() % 6, dir = ev->direction;
        if (ev->move_type == 2 && r < 4)
            step_toward(g, ev);
        else if (r < 2 || (ev->move_type == 2 && r == 4))
            char_step(g, ev, (rand() % 4 + 1) * 2, 1);
        else if (r < 5 || ev->move_type == 2)
            char_step(g, ev, dir, 1);
        else
            ev->stop_count = 0;
    }
}

/* --- light (TerraxLighting) --------------------------------------------- */

/* Quarter resolution light map: 0 dark .. 255 lit, per colour channel. */
#define LIGHT_W (VIEW_W / 4 + 1)
#define LIGHT_H (VIEW_H / 4 + 1)
static unsigned short g_light[LIGHT_H][LIGHT_W][3];
/* The white and grey lights, one byte each: this one fits the PSP's 16 KB data
 * cache.  light_join() adds it to g_light when someone needs that. */
static unsigned char g_light1[LIGHT_H][LIGHT_W];
static int light_split;

static int light_grey;           /* every light so far is white or grey */

/* The same grids for the GE, one texel per 4 pixels. */
static uint32_t g_light_tex[128 * 128] __attribute__((aligned(64)));
static uint32_t g_fog_tex[128 * 128] __attribute__((aligned(64)));
static int light_todo, fog_todo;        /* present() still has to add them */
int gpu_off;                            /* test: everything on the CPU */
static int gpu_light_ok(game *g);
static int pictures_late;      /* draw_pictures() left them for the windows */

static void light_add(int cx, int cy, int radius, unsigned rgb)
{
    if (radius < 4)
        return;
    int x0 = (cx - radius) / 4, x1 = (cx + radius) / 4 + 1;
    int y0 = (cy - radius) / 4, y1 = (cy + radius) / 4 + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= LIGHT_W) x1 = LIGHT_W - 1;
    if (y1 >= LIGHT_H) y1 = LIGHT_H - 1;
    int r2 = radius * radius, col[3] = {rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255};
    float scale = 256.0f / (float)r2;
    if (x0 > x1 || y0 > y1)
        return;
    if (col[0] == col[1] && col[1] == col[2]) {
        for (int y = y0; y <= y1; y++) {
            int dy = y * 4 - cy, dy2 = dy * dy, dx = x0 * 4 - cx;
            unsigned char *p = g_light1[y];
            for (int x = x0; x <= x1; x++, dx += 4) {
                int d2 = dx * dx + dy2;
                if (d2 >= r2 || p[x] == 255)
                    continue;
                int v = p[x] + (col[0] * (256 - (int)((float)d2 * scale)) >> 8);
                p[x] = (unsigned char)(v > 255 ? 255 : v);
            }
        }
        return;
    }
    if (light_grey)
        memset(g_light, 0, sizeof(g_light));
    light_grey = 0;
    for (int y = y0; y <= y1; y++) {
        int dy = y * 4 - cy, dy2 = dy * dy, dx = x0 * 4 - cx;
        unsigned short *p = g_light[y][x0];
        for (int x = x0; x <= x1; x++, dx += 4, p += 3) {
            int d2 = dx * dx + dy2;
            if (d2 >= r2 || (p[0] & p[1] & p[2]) == 255)
                continue;
            int k = 256 - (int)((float)d2 * scale);
            for (int c = 0; c < 3; c++) {
                int v = p[c] + (col[c] * k >> 8);
                p[c] = (unsigned short)(v > 255 ? 255 : v);
            }
        }
    }
}

static int fog_grid(game *g, int battle);
static inline uint32_t add_grey(uint32_t c, uint32_t q);
static void draw_fog(game *g, int battle);
static unsigned char g_fog[VIEW_H / 4 + 1][VIEW_W / 4 + 1];

/* Fog, then the darkness around the lights, in one pass; x0 and x1 are
 * multiples of 4. */
static void light_join(void)
{
    if (!light_split)
        return;
    light_split = 0;
    for (int y = 0; y < LIGHT_H; y++)
        for (int x = 0; x < LIGHT_W; x++)
            for (int c = 0; c < 3; c++) {
                int v = g_light1[y][x] + (light_grey ? 0 : g_light[y][x][c]);
                g_light[y][x][c] = (unsigned short)(v > 255 ? 255 : v);
            }
}

static void light_cpu(game *g, int fog, int x0, int y0, int x1, int y1)
{
    light_join();
    for (int y = y0; y < y1; y++) {
        const unsigned short *a = g_light[y / 4][x0 / 4], *b = g_light[y / 4 + 1][x0 / 4];
        const unsigned char *fa = g_fog[y / 4] + x0 / 4, *fb = g_fog[y / 4 + 1] + x0 / 4;
        int fy = y & 3;
        uint32_t *d = (uint32_t *)(void *)g->view->px + (size_t)y * VIEW_W + x0;
        for (int x = x0; x < x1; x += 4, a += 3, b += 3, fa++, fb++, d += 4) {
            int v[3], s[3], cn = light_grey ? 1 : 3;
            for (int c = 0; c < cn; c++) {
                int l = a[c] * (4 - fy) + b[c] * fy;
                int r = a[c + 3] * (4 - fy) + b[c + 3] * fy;
                v[c] = l * 4;
                s[c] = r - l;
            }
            if (light_grey) {
                v[1] = v[2] = v[0];
                s[1] = s[2] = s[0];
            }
            if (!(v[0] | v[1] | v[2] | s[0] | s[1] | s[2])) {
                d[0] = d[1] = d[2] = d[3] = 0;
                continue;
            }
            if (fog) {
                unsigned l = fa[0] * (4 - fy) + fb[0] * fy;
                unsigned n = fa[1] * (4 - fy) + fb[1] * fy;
                uint32_t q = ((l * 3 + n) >> 4) * 0x10101u;
                uint32_t p = ((l + n * 3) >> 4) * 0x10101u;
                d[0] = add_grey(d[0], q);
                d[1] = add_grey(d[1], q);
                d[2] = add_grey(d[2], p);
                d[3] = add_grey(d[3], p);
            }
            if (light_grey || (v[0] == v[1] && v[1] == v[2] && s[0] == s[1] && s[1] == s[2])) {
                int w = v[0], t = s[0];         /* white light: most of them */
                if (w == 255 * 16 && !t)
                    continue;                   /* fully lit */
                for (int k = 0; k < 4; k++, w += t) {
                    uint32_t c = d[k], m = (uint32_t)w >> 4;
                    d[k] = 0xFF000000u | ((c & 0xFF00FF) * m >> 8 & 0xFF00FF) |
                           ((c & 0xFF00) * m >> 8 & 0xFF00);
                }
                continue;
            }
            for (int k = 0; k < 4; k++) {
                uint32_t c = d[k];
                d[k] = 0xFF000000u | (c & 255) * (uint32_t)(v[0] >> 4) >> 8 |
                       ((c >> 8 & 255) * (uint32_t)(v[1] >> 4) & 0xFF00) |
                       ((c >> 16 & 255) * (uint32_t)(v[2] >> 4) << 8 & 0xFF0000);
                v[0] += s[0];
                v[1] += s[1];
                v[2] += s[2];
            }
        }
    }
}

/* TerraxLighting's flicker: in one frame of eight a fire is 1 to 7 of the
 * original's pixels smaller, else steady. */
static int fire_flicker(void)
{
    return rand() % 8 ? 0 : -((rand() % 7 + 1) * 2 / 3);
}

/* The brightness of every grid point; draw_light() uses it later. */
static void light_grid(game *g)
{
    /* The plugin only draws on maps that have a light source. */
    const evb_t *e = g->map.evb;
    if (!g->map.light_n)
        return;
    memset(g_light1, 0, sizeof(g_light1));
    light_grey = light_split = 1;
    int flick = g->light_fire ? fire_flicker() : 0;
    light_add(g->px - g->camx + MV_TILE / 2, g->py - g->camy + MV_TILE / 2,
              g->light_radius * 2 / 3 + flick, 0xFFFFFF);
    for (int k = 0; k < ev_light_n && ev_light[k] < g->map.event_count; k++) {
        int i = ev_light[k];
        const mv_event *ev = &g->map.events[i];
        const int32_t *l = e->lights[i];
        if (l[0] <= 0 || ev->erased || (l[2] && !g->light_on[l[2] & 255]))
            continue;
        light_add(ev->mpx - g->camx + MV_TILE / 2, ev->mpy - g->camy + MV_TILE / 2,
                  l[0] * 2 / 3 + (l[3] ? fire_flicker() : 0), (unsigned)l[1]);
    }
}

static void draw_light(game *g)
{
    if (!g->map.light_n) {
        draw_fog(g, 0);
        return;
    }
    int fog = fog_grid(g, 0);
    if (gpu_light_ok(g)) {
        light_todo = 1;
        fog_todo = fog;
        for (int y = 0; light_grey && y < LIGHT_H; y++) {
            const unsigned char *s = g_light1[y];
            uint32_t *d = g_light_tex + y * 128;
            for (int x = 0; x < LIGHT_W; x++)
                d[x] = 0xFF000000u | s[x] * 0x10101u;
        }
        if (light_grey)
            return;
        light_join();
        for (int y = 0; y < LIGHT_H; y++) {
            const unsigned short *s = g_light[y][0];
            uint32_t *d = g_light_tex + y * 128;
            for (int x = 0; x < LIGHT_W; x++, s += 3)
                d[x] = 0xFF000000u | s[0] | (uint32_t)s[1] << 8 | (uint32_t)s[2] << 16;
        }
        return;
    }
    light_cpu(g, fog, 0, 0, VIEW_W, VIEW_H);
}

/* --- YEP_GabWindow ------------------------------------------------------ */

void game_show_gab(game *g)
{
    if (!g->gab_next[0])
        return;
    if (g->gab_n && !strcmp(g->gab[(g->gab_n - 1) & 7], g->gab_next))
        return;                         /* anti-repeat */
    if (g->gab_n < 8)
        snprintf(g->gab[g->gab_n++], sizeof(g->gab[0]), "%s", g->gab_next);
    if (g->gab_n == 1)
        g->gab_timer = 90 + 4 * (int)strlen(g->gab[0]);
    plat_log("gab: %s", g->gab_next);
}

static void gab_tick(game *g)
{
    if (!g->gab_n || --g->gab_timer > 0)
        return;
    memmove(g->gab[0], g->gab[1], sizeof(g->gab[0]) * 7);
    if (--g->gab_n)
        g->gab_timer = 90 + 4 * (int)strlen(g->gab[0]);
}

static int draw_coded_line(img_t *dst, int x, int y, const char *text,
                           unsigned col);

/* --- timer and scrolling text (credits) ---------------------------------- */

void game_timer_set(game *g, int frames)
{
    g->timer_on = frames >= 0;
    if (frames >= 0)
        g->timer_frames = frames;
}

static void timer_draw(game *g)
{
    if (!g->timer_on)
        return;
    char s[16];
    int sec = g->timer_frames / 60, prev = text_set_size(16);
    snprintf(s, sizeof(s), "%02d:%02d", sec / 60 % 60, sec % 60);
    menu_text(g->view, g->width - 28 - text_width(s) / 2, 20, s, 0xFFFFFFFF);
    text_set_size(prev);
}

#define CREDITS_MAX 200
#define CREDITS_LINE 16                 /* MV: 36 of 624 */
static char (*credits)[96];
static int credits_y, credits_speed, credits_no_fast;   /* y in 1/256 pixel */

void game_credits_start(game *g, int speed, int no_fast)
{
    if (!credits)
        credits = malloc(CREDITS_MAX * sizeof(credits[0]));
    credits_speed = speed;
    credits_no_fast = no_fast;
    credits_y = -g->height * 256;
    g->credits_n = 0;
}

void game_credits_line(game *g, const char *text)
{
    if (credits && g->credits_n < CREDITS_MAX)
        snprintf(credits[g->credits_n++], sizeof(credits[0]), "%s", text);
}

static void credits_tick(game *g, int buttons)
{
    if (!g->credits_n)
        return;
    int v = credits_speed * 256 * CREDITS_LINE / 36 / 2;
    if (!credits_no_fast && (buttons & (PB_OK | PB_SHIFT)))
        v *= 3;
    credits_y += v;
    if (credits_y >= g->credits_n * CREDITS_LINE * 256)
        g->credits_n = 0;
}

static void credits_draw(game *g)
{
    if (!g->credits_n)
        return;
    int prev = text_set_size(MSG_FONT), top = credits_y >> 8;
    for (int i = 0; i < g->credits_n; i++) {
        int y = i * CREDITS_LINE - top;
        if (y > -CREDITS_LINE && y < g->height && credits[i][0])
            draw_coded_line(g->view, 72, y + 12, credits[i], 0xFFFFFFFF);
    }
    text_set_size(prev);
}

static void gab_draw(game *g)
{
    if (!g->gab_n)
        return;
    int y = battle_active() ? 24
          : g->msg_active && g->msg_y > g->height / 2 ? g->msg_y - 20 : g->height - 24;
    int prev = text_set_size(MSG_FONT);
    toned_rect(g, 0, y, g->width, 18, 0);
    ui_window(g->view, 0, y, g->width, 18, 0x000000FF);
    draw_coded_line(g->view, 16, y + 13, g->gab[0], 0xFFFFFFFF);
    text_set_size(prev);
}

/* --- small hooks for the interpreter ------------------------------------ */

int game_button_pressed(game *g, const char *name)
{
    int b = g->fps_prev_buttons;
    return !strcmp(name, "ok") ? !!(b & PB_OK)
         : !strcmp(name, "cancel") ? !!(b & PB_CANCEL)
         : !strcmp(name, "shift") ? !!(b & PB_SHIFT)
         : !strcmp(name, "down") ? !!(b & PB_DOWN)
         : !strcmp(name, "left") ? !!(b & PB_LEFT)
         : !strcmp(name, "right") ? !!(b & PB_RIGHT)
         : !strcmp(name, "up") ? !!(b & PB_UP)
         : !strcmp(name, "pageup") ? !!(b & PB_L)
         : !strcmp(name, "pagedown") ? !!(b & PB_R) : 0;
}

/* Command 319: swaps the item with the bag, like Game_Actor.changeEquip. */
void game_change_equip(game *g, int actor, int etype, int id)
{
    int weapon = etype == 1, old = battle_actor_equip_id(g, actor, etype);
    if (id > 0 && !(weapon ? game_weapon_count(g, id) : game_armor_count(g, id)))
        return;
    void (*give)(game *, int, int) = weapon ? game_give_weapon : game_give_armor;
    if (old > 0)
        give(g, old, 1);
    if (id > 0)
        give(g, id, -1);
    battle_actor_equip(g, actor, etype, id);
    /* releaseUnequippableItems: only two-handed weapons seal a slot, the
     * shield's. */
    if ((old = battle_actor_equip_id(g, actor, 2)) > 0 &&
        battle_actor_trait(g, actor, 54, 2)) {
        game_give_armor(g, old, 1);
        battle_actor_equip(g, actor, 2, 0);
    }
}

void game_open_menu(game *g) { menu_open(g); }

/* --- CustomFaceVariable ------------------------------------------------ */

void game_player_face_name(game *g, char *out, int cap)
{
    (void)g;
    if (cap > 0)
        out[0] = 0;
}

void game_player_refresh(game *g)
{
    int index = 0;
    const char *leader = battle_leader_sheet(&index);
    if (leader) {
        snprintf(g->sheet, sizeof(g->sheet), "%s", leader);
        g->sheet_index = index;
    }
}

void game_set_face(game *g, const char *name, int index)
{
    snprintf(g->face_name, sizeof(g->face_name), "%s", name ? name : "");
    g->face_index = index;
}

static const img_t *message_face(game *g)
{
    if (!g->face_name[0])
        return NULL;
    int idx = g->face_index;
    if (idx < 0 || idx > 7)
        idx = 0;
    if (g->face_img && strcmp(g->face_img_name, g->face_name) == 0 &&
        g->face_img_index == idx)
        return g->face_img;
    if (g->face_img) {
        img_free(g->face_img);
        g->face_img = NULL;
        g->face_img_name[0] = 0;
    }
    char path[512];
    snprintf(path, sizeof(path), "%s/img/faces_fit/%s_%d.png", g->game_dir,
             g->face_name, idx);
    if (img_load_png(&g->face_img, path) != 0) {
        g->face_img = NULL;
        /* Fall back to the standard MV 4x2 face sheet (576x288): crop the
         * requested 144x144 cell and keep only the 54x54 message-window
         * version, so the big sheet is not held on the tight PSP heap. */
        snprintf(path, sizeof(path), "%s/img/faces/%s.png", g->game_dir,
                 g->face_name);
        img_t *sheet = NULL;
        if (img_load_png(&sheet, path) == 0 && sheet) {
            int cw = sheet->w / 4, ch = sheet->h / 2;
            if (cw > 0 && ch > 0) {
                img_t *small = img_new(MSG_FACE, MSG_FACE);
                if (small) {
                    int sx = (idx % 4) * cw;
                    int sy = (idx / 4) * ch;
                    img_blit_scaled(small, sheet, sx, sy, cw, ch, 0, 0,
                                    MSG_FACE, MSG_FACE);
                    g->face_img = small;
                }
            }
            img_free(sheet);
        }
        if (!g->face_img) {
            plat_log("face: cannot load %s", path);
            return NULL;
        }
    }
    snprintf(g->face_img_name, sizeof(g->face_img_name), "%s", g->face_name);
    g->face_img_index = idx;
    return g->face_img;
}

static int tone_todo, tone_rects;      /* defined with the tone code below */

/* The PSP decodes every tileset synchronously, which can take several
 * seconds.  Paint a loading frame first so the transfer does not look like a
 * frozen/black screen (the FPS timer is reset after the load). */
static void show_loading(game *g, const char *label)
{
    if (!g->view)
        return;
    img_t *v = g->view;
    plat_gpu_wait();            /* it may still be reading the last frame */
    light_todo = fog_todo = tone_todo = tone_rects = 0;     /* last frame's */
    img_fill(v, 0, 0, v->w, v->h, 0x081018FF);
    int tw = text_width(label);
    text_draw_line(v, (v->w - tw) / 2, v->h / 2, label, 0xFFFFFFFF);
    FILE *lf = fopen("loadshot.txt", "rb");
    if (lf) {
        fclose(lf);
        if (img_save_png(v, "view_loading.png") == 0)
            plat_log("dumped view_loading.png");
    }
    g->fade_alpha = 0;
    g->fade_target = 0;
    present(g);
    plat_gpu_wait();            /* show it now, not after the load */
}

/* --- GameTime plugin: clock and day/night tint -------------------------- */

static const char *DAYS[7] = {"Minggu", "Senin", "Selasa", "Rabu", "Kamis",
                              "Jumat", "Sabtu"};
static const char *MONTHS[12] = {
    "Januari", "Februari", "Maret", "April", "Mei", "Juni", "Juli", "Agustus",
    "September", "Oktober", "November", "Desember"};

static void time_reset(game *g)
{
    g->time_min = g->time_hour = g->time_day = g->time_week = 0;
    g->time_month = 0;
    g->time_year = 1;
    g->tint_paused = 0;
    g->clock_drawn = -1;
}

static void time_tint(game *g)
{
    (void)g;                /* this game has no day/night clock */
}

static void time_add_hour(game *g)
{
    static const int LEN[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (++g->time_hour < 24)
        return;
    g->time_hour = 0;
    g->time_week = (g->time_week + 1) % 7;
    if (++g->time_day < LEN[g->time_month])
        return;
    g->time_day = 0;
    if (++g->time_month == 12) {
        g->time_month = 0;
        g->time_year++;
    }
}

static void time_add_min(game *g)
{
    if (++g->time_min == 60) {
        g->time_min = 0;
        time_add_hour(g);
    }
}

void game_time_add(game *g, const char *unit, int n)
{
    int hours = strcmp(unit, "hour") == 0 ? 1 : strcmp(unit, "day") == 0 ? 24 : 0;
    for (int i = 0; i < n * hours; i++)
        time_add_hour(g);
    for (int i = 0; strcmp(unit, "min") == 0 && i < n; i++)
        time_add_min(g);
    time_tint(g);
    plat_log("time: +%d %s -> %02d:%02d", n, unit, g->time_hour, g->time_min);
}

void game_time_set(game *g, int hour, int min)
{
    g->time_hour = ((hour % 24) + 24) % 24;
    g->time_min = ((min % 60) + 60) % 60;
    time_tint(g);
    plat_log("time: set %02d:%02d", g->time_hour, g->time_min);
}

static int clock_shown(game *g)
{
    (void)g;
    return 0;
}

#define CLOCK_W 126
#define CLOCK_H 34

/* The plugin's "Full" clock: "Januari, 1 Waktu" over "Minggu,  1  7:05". */
static void clock_draw(game *g)
{
    int key = (g->time_hour * 60 + g->time_min) * 2 + (g->frame % 120 > 60);
    if (!g->clock_img && !(g->clock_img = img_new(CLOCK_W, CLOCK_H)))
        return;
    if (key != g->clock_drawn) {
        g->clock_drawn = key;
        img_t *m = g->clock_img;
        window_clear(m);
        window_plate(m, 0, 0, m->w, m->h, (unsigned)g->window_color);
        int prev = text_set_size(MSG_FONT);
        char s[48];
        snprintf(s, sizeof(s), "%s, %d Waktu", MONTHS[g->time_month],
                 g->time_year);
        text_draw_line(m, 7, 14, s, 0xFFFFFFFF);
        snprintf(s, sizeof(s), "%s, %2d %2d%c%02d", DAYS[g->time_week],
                 g->time_day + 1, g->time_hour, key & 1 ? ' ' : ':',
                 g->time_min);
        text_draw_line(m, 7, 28, s, 0xFFFFFFFF);
        text_set_size(prev);
    }
    toned_rect(g, g->width - CLOCK_W, 0, CLOCK_W, CLOCK_H, 0);
    blit_window(g, g->view, g->clock_img, CLOCK_W, CLOCK_H,
                g->width - CLOCK_W, 0);
}

/* --- map name window ---------------------------------------------------- */

#define NAME_W 240
#define NAME_H 24

static void map_name_build(game *g)
{
    if (!g->name_count)
        return;
    if (!g->mapname_img && !(g->mapname_img = img_new(NAME_W, NAME_H)))
        return;
    img_t *m = g->mapname_img;
    window_clear(m);
    for (int y = 0; y < NAME_H; y++)        /* dimColor gradient, 0.6 black */
        for (int x = 0; x < NAME_W; x++) {
            int d = x < NAME_W / 2 ? x : NAME_W - 1 - x;
            m->px[((size_t)y * NAME_W + x) * 4 + 3] =
                (unsigned char)(153 * d / (NAME_W / 2));
        }
    int prev = text_set_size(15);
    int w = text_width(g->map.display_name);
    text_draw_line(m, w < NAME_W ? (NAME_W - w) / 2 : 0, 18,
                   g->map.display_name, 0xFFFFFFFF);
    text_set_size(prev);
}

/* Source-over with an extra opacity. */
static void blit_alpha(img_t *v, const img_t *m, int dx, int dy, int alpha)
{
    for (int y = 0; y < m->h; y++) {
        if (dy + y < 0 || dy + y >= v->h)
            continue;
        const unsigned char *s = m->px + (size_t)y * m->w * 4;
        for (int x = 0; x < m->w; x++, s += 4) {
            int a = s[3] * alpha / 255;
            if (!a || dx + x < 0 || dx + x >= v->w)
                continue;
            unsigned char *d = v->px + ((size_t)(dy + y) * v->w + dx + x) * 4;
            for (int k = 0; k < 3; k++)
                d[k] = (unsigned char)(d[k] + (s[k] - d[k]) * a / 255);
        }
    }
}

/* Command 282 */
void game_change_tileset(game *g, int id)
{
    if (id == g->map.tileset_id)
        return;
    g->map.tileset_id = id;
    mv_tileset_free(&g->ts);
    if (mv_tileset_load(&g->ts, g->game_dir, id) < 0)
        plat_log("tileset %d FAILED", id);
    mv_tileset_crop_to_map(&g->ts, &g->map);
    g_tile_valid = 0;
}

/* YEP_SaveEventLocations: where events with the note stood when the player
 * left their map. */
#define LOC_MAX 3000
static short g_loc[LOC_MAX][4];
static int g_loc_n;

static void locations_store(game *g)
{
    for (int i = 0; i < g->map.event_count; i++) {
        const mv_event *ev = &g->map.events[i];
        if (!ev->save_loc || !ev->moved)
            continue;
        int k = 0;
        while (k < g_loc_n && (g_loc[k][0] != g->map_id || g_loc[k][1] != ev->id))
            k++;
        if (k == LOC_MAX)
            return;
        g_loc[k][0] = (short)g->map_id;
        g_loc[k][1] = (short)ev->id;
        g_loc[k][2] = (short)ev->x;
        g_loc[k][3] = (short)ev->y;
        if (k == g_loc_n)
            g_loc_n++;
    }
}

static void locations_apply(game *g)
{
    int n = 0;
    for (int k = 0; k < g_loc_n; k++)
        n += g_loc[k][0] == g->map_id;
    if (n)
        plat_log("map %03d: %d event position(s) kept", g->map_id, n);
    for (int k = 0; k < g_loc_n; k++)
        for (int i = 0; g_loc[k][0] == g->map_id && i < g->map.event_count; i++)
            if (g->map.events[i].id == g_loc[k][1]) {
                game_place_event(g, &g->map.events[i], g_loc[k][2], g_loc[k][3], 0);
                g->map.events[i].moved = 1;
                break;
            }
}

static unsigned perf_load_us;  /* map loading, left out of the fps figures */

int game_change_map(game *g, int map_id, int x, int y, int dir)
{
    locations_store(g);
    uint32_t lt[6];
    lt[0] = plat_time_ms();
    plat_log("map %03d: loading...", map_id);
    show_loading(g, "Loading...");
    anim_stop();
    g->jump_count = 0;
    script_map_changed();
    mv_map_free(&g->map);
    mv_tileset_free(&g->ts);
    mv_char_cache_clear();

    char path[512];
    snprintf(path, sizeof(path), "%s/data/Map%03d.json", g->game_dir, map_id);
    if (mv_map_load(&g->map, path) < 0) {
        plat_log("map %03d: load FAILED", map_id);
        return -1;
    }
    lt[1] = plat_time_ms();
    if (mv_tileset_load(&g->ts, g->game_dir, g->map.tileset_id) < 0) {
        plat_log("map %03d: tileset %d FAILED", map_id, g->map.tileset_id);
        return -1;
    }
    mv_tileset_crop_to_map(&g->ts, &g->map);
    lt[2] = plat_time_ms();
    /* Only decode the sheets the player's first screen (plus the tile-cache
     * margin) actually uses; the rest load lazily as the camera reaches them. */
    {
        int px = x * MV_TILE, py = y * MV_TILE;
        int mw = g->map.width * MV_TILE, mh = g->map.height * MV_TILE;
        int camx = px + MV_TILE / 2 - g->width / 2;
        int camy = py + MV_TILE / 2 - g->height / 2;
        if (camx < 0) camx = 0;
        if (camy < 0) camy = 0;
        if (camx > mw - g->width) camx = mw - g->width;
        if (camy > mh - g->height) camy = mh - g->height;
        if (camx < 0) camx = 0;
        if (camy < 0) camy = 0;
        int ax = camx - camx % MV_TILE;
        int ay = camy - camy % MV_TILE;
        if (mv_tileset_load_area(&g->ts, &g->map, ax / MV_TILE - 1,
                                 ay / MV_TILE - 1,
                                 (ax + TILE_CACHE_W) / MV_TILE + 1,
                                 (ay + TILE_CACHE_H) / MV_TILE + 1) < 0) {
            plat_log("map %03d: tileset %d FAILED", map_id,
                     g->map.tileset_id);
            return -1;
        }
    }
    lt[3] = plat_time_ms();
    g_tile_valid = 0;
    g->scroll_x = g->scroll_y = g->scroll_rest = 0;
    g->msg_y = 0;
    g->map_id = map_id;
    g->px = x * MV_TILE;
    g->py = y * MV_TILE;
    g->dir = dir ? dir : 2;
    g->moving = 0;
    g->pattern = 1;
    g->walk = 0;
    g->enc_steps = 0;
    g->enc_target = g->map.encounter_step > 0
                        ? g->map.encounter_step * (80 + rand() % 41) / 100
                        : 0;
    if (g->enc_target < 1)
        g->enc_target = 1;

    /* Load this map's self switches from the global store. */
    memset(g->self_sw, 0, sizeof(g->self_sw));
    for (int i = 0; i < g->map.event_count; i++) {
        for (int k = 0; k < g->selfsw_n; k++) {
            if (g->selfsw[k].map_id == map_id &&
                g->selfsw[k].ev_id == g->map.events[i].id) {
                g->self_sw[i * 4 + 0] = (g->selfsw[k].bits >> 0) & 1;
                g->self_sw[i * 4 + 1] = (g->selfsw[k].bits >> 1) & 1;
                g->self_sw[i * 4 + 2] = (g->selfsw[k].bits >> 2) & 1;
                g->self_sw[i * 4 + 3] = (g->selfsw[k].bits >> 3) & 1;
            }
        }
    }
    locations_apply(g);
    events_index(g);
    game_refresh_pages(g);
    g->name_count = g->map.display_name[0] && !g->names_off ? 150 : 0;
    g->name_alpha = 0;
    map_name_build(g);
    followers_gather(g);
    g->icon_key = -1;
    g->icon_id = 0;
    lt[4] = plat_time_ms();
    /* Decode the characters now, not when the camera reaches them. */
    int lead = 0;
    for (int i = 0; i < 4 && i < battle_party_count(); i++) {
        const char *s = battle_party_sheet(i, &lead);
        mv_char_preload(g->game_dir, s, lead);
    }
    for (int i = 0; i < g->map.event_count; i++)
        mv_char_preload(g->game_dir, g->map.events[i].sheet,
                        g->map.events[i].index);
    lt[5] = plat_time_ms();
    perf_load_us += (lt[5] - lt[0]) * 1000;
    plat_log("map %03d: %u ms (json %u, tileset %u, sheets %u, events %u, "
             "characters %u)", map_id, (unsigned)(lt[5] - lt[0]),
             (unsigned)(lt[1] - lt[0]), (unsigned)(lt[2] - lt[1]),
             (unsigned)(lt[3] - lt[2]), (unsigned)(lt[4] - lt[3]),
             (unsigned)(lt[5] - lt[4]));
    img_stat_log("map");
    g->fps_last = plat_wall_ms();
    g->fps_frames = 0;
    for (int i = 0; i < 8; i++)
        if (g->map.steps[i].name[0])
            audio_preload_se(g->map.steps[i].name);
    if (g->map.autoplay_bgm && g->map.bgm_name[0])
        audio_play_bgm(g->map.bgm_name, g->map.bgm_volume);
    audio_stop_bgs();
    if (g->map.autoplay_bgs && g->map.bgs_name[0])
        audio_play_bgs(g->map.bgs_name, g->map.bgs_volume);
    plat_log("map %03d '%s' %dx%d, %d events, mem %d KB", map_id,
             g->map.display_name, g->map.width, g->map.height,
             g->map.event_count, plat_heap_free_kb());
    /* Fade the freshly loaded map in from the loading screen. */
    g->fade_alpha = 255;
    g->fade_target = 0;
    return 0;
}

/* A transfer inside the map: only the player moves; events, erased ones
 * included, stay as they are. */
void game_relocate(game *g, int x, int y, int dir)
{
    g->px = x * MV_TILE;
    g->py = y * MV_TILE;
    if (dir)
        g->dir = dir;
    g->moving = g->jump_count = 0;
    g->pattern = 1;
    g->walk = 0;
    g->scroll_x = g->scroll_y = g->scroll_rest = 0;
    g_tile_valid = 0;
    followers_gather(g);
    g->pages_dirty = 1;
    g->fade_alpha = 255;
    g->fade_target = 0;
    plat_log("map %03d: player to %d,%d", g->map_id, x, y);
}

int game_event_by_id(game *g, int id)
{
    for (int i = 0; i < g->map.event_count; i++)
        if (!g->map.events[i].erased && g->map.events[i].id == id)
            return i;
    return -1;
}

void game_start_balloon(game *g, int px, int py, int id)
{
    if (id < 1 || id > 8)
        return;
    g->balloon_active = 1;
    g->balloon_id = id;
    g->balloon_px = px;
    g->balloon_py = py;
    g->balloon_timer = 8 * 8 + 12;   /* Sprite_Balloon: 8*8 + 12 frames */
}

static void draw_balloon(game *g)
{    if (!g->balloon_active)
        return;
    if (g->balloon_img_id != g->balloon_id) {
        if (g->balloon_img) {
            img_free(g->balloon_img);
            g->balloon_img = NULL;
        }
        char path[512];
        snprintf(path, sizeof(path), "%s/img/system/balloon_%d.png",
                 g->game_dir, g->balloon_id);
        if (img_load_png(&g->balloon_img, path) != 0)
            g->balloon_img = NULL;
        g->balloon_img_id = g->balloon_id;
    }
    if (!g->balloon_img)
        return;
    int index = (g->balloon_timer - 12) / 8;
    if (index < 0)
        index = 0;
    int frame = 7 - index;
    if (frame < 0)
        frame = 0;
    if (frame > 7)
        frame = 7;
    int dx = g->balloon_px - g->camx + MV_TILE / 2 - 16;
    int dy = g->balloon_py - g->camy - MV_TILE;
    img_blit(g->view, g->balloon_img, frame * 32, 0, 32, 32, dx, dy);
}

/* --- name input (command 303) ------------------------------------------ */

/* img_fill with alpha 0 is a source-over no-op, so transparent windows need a
 * real clear before they are rebuilt. */
static void window_clear(img_t *m)
{
    memset(m->px, 0, (size_t)m->w * m->h * 4);
}

/* MV-style window plate: translucent windowTone backdrop plus a light frame,
 * kept as RGBA so img_blit composites it over the map. */
static void window_plate(img_t *m, int x, int y, int w, int h, unsigned base)
{
    img_fill(m, x + 1, y + 1, w - 2, h - 2, (base & 0xFFFFFF00u) | 192u);
    ui_frame(m, x, y, w, h);
}

static inline unsigned w_div255(unsigned v)
{
    return (v + 1u + (v >> 8)) >> 8;
}

/* Blits a translucent window built with window_plate() over the opaque scene.
 * The flat plate covers most of the box, so pixels equal to the plate colour
 * (constant alpha 192) use a table-driven blend; glyphs, faces and frame
 * pixels fall back to exact source-over. */
static void blit_window(game *g, img_t *dst, img_t *src, int sw, int sh,
                        int dx, int dy)
{
    unsigned rr = (g->window_color >> 24) & 0xFF;
    unsigned gg = (g->window_color >> 16) & 0xFF;
    unsigned bb = (g->window_color >> 8) & 0xFF;
    uint32_t plate = rr | (gg << 8) | (bb << 16) | (192u << 24);
    static unsigned tr[256], tg[256], tb[256];
    unsigned pr = w_div255(rr * 192), pg = w_div255(gg * 192),
             pb = w_div255(bb * 192);
    for (int i = 0; i < 256; i++) {
        unsigned t = w_div255((unsigned)i * 63);
        tr[i] = t + pr;
        tg[i] = t + pg;
        tb[i] = t + pb;
    }
    int x0 = dx < 0 ? -dx : 0;
    int y0 = dy < 0 ? -dy : 0;
    if (sw > src->w) sw = src->w;
    if (sh > src->h) sh = src->h;
    int x1 = sw;
    if (dx + x1 > dst->w) x1 = dst->w - dx;
    int y1 = sh;
    if (dy + y1 > dst->h) y1 = dst->h - dy;
    for (int y = y0; y < y1; y++) {
        const uint32_t *sp = (const uint32_t *)(const void *)
            (src->px + (size_t)y * src->w * 4);
        uint32_t *dp = (uint32_t *)(void *)
            (dst->px + (size_t)(dy + y) * dst->w * 4 + (size_t)dx * 4);
        for (int x = x0; x < x1; x++) {
            uint32_t s = sp[x];
            if (s == plate) {
                uint32_t d = dp[x];
                dp[x] = tr[d & 0xFF] | (tg[(d >> 8) & 0xFF] << 8) |
                        (tb[(d >> 16) & 0xFF] << 16) | 0xFF000000u;
                continue;
            }
            unsigned sa = s >> 24;
            if (sa == 0)
                continue;
            if (sa == 255) {
                dp[x] = s;
                continue;
            }
            uint32_t d = dp[x];
            unsigned ia = 255 - sa;
            unsigned r = s & 0xFF, g2 = (s >> 8) & 0xFF, b = (s >> 16) & 0xFF;
            unsigned dr = d & 0xFF, dg = (d >> 8) & 0xFF, db = (d >> 16) & 0xFF;
            dr = w_div255(r * sa + dr * ia);
            dg = w_div255(g2 * sa + dg * ia);
            db = w_div255(b * sa + db * ia);
            dp[x] = dr | (dg << 8) | (db << 16) | 0xFF000000u;
        }
    }
}

/* Bake a translucent window overlay over the frozen map snapshot, so the menu
 * scene can be presented with a plain memcpy instead of an alpha blit. */
static void overlay_bake(img_t *v, const unsigned char *bg)
{
    for (int y = 0; y < v->h; y++) {
        unsigned char *d = v->px + (size_t)y * v->w * 4;
        const unsigned char *b = bg + (size_t)y * v->w * 4;
        for (int x = 0; x < v->w; x++, d += 4, b += 4) {
            unsigned sa = d[3];
            if (sa >= 255) {
                d[3] = 255;
                continue;
            }
            unsigned ia = 255 - sa;
            d[0] = (unsigned char)((d[0] * sa + b[0] * ia) / 255);
            d[1] = (unsigned char)((d[1] * sa + b[1] * ia) / 255);
            d[2] = (unsigned char)((d[2] * sa + b[2] * ia) / 255);
            d[3] = 255;
        }
    }
}

static const char *NAME_ROWS[3] = {
    "ABCDEFGHIJKLMNOP",
    "QRSTUVWXYZ012345",
    "6789 -_.,!?<>()&",
};

static void msg_img_changed(void);

static void build_name_screen(game *g)
{
    img_t *m = g->msg_img;
    msg_img_changed();
    int prev_size = text_set_size(MSG_FONT);
    int lh = text_line_height();
    window_clear(m);
    window_plate(m, 0, 0, m->w, m->h, (unsigned)g->window_color);

    char line[128];
    snprintf(line, sizeof(line), "Name for %s:", g->actor_names[g->name_actor]);
    text_draw_line(m, 12, 6 + lh - 8, line, 0xC0C0C0FF);
    snprintf(line, sizeof(line), "%s_", g->name_buf);
    text_draw_line(m, 12, 6 + lh * 2 - 4, line, 0xFFFFFFFF);

    int row = g->name_sel / 16, col = g->name_sel % 16;
    for (int r = 0; r < 3; r++) {
        const char *s = NAME_ROWS[r];
        for (int c = 0; c < 16 && s[c]; c++) {
            char ch[2] = {s[c], 0};
            unsigned colr = (r == row && c == col) ? 0xFFFFFFFF : 0xFFFFFFFF;
            if (r == row && c == col)
                img_fill(m, 12 + c * 28, 46 + r * 22, 24, 22,
                         0x75535CFF);
            text_draw_line(m, 14 + c * 28, 62 + r * 22, ch, colr);
        }
    }
    text_draw_line(m, 12, m->h - 12, "OK add  CANCEL del  START done",
                   0x888888FF);
    text_set_size(prev_size);
}

void game_open_name_input(game *g, int actor_id, int max_len)
{
    if (actor_id < 1 || actor_id > 7)
        return;
    if (max_len < 1)
        max_len = 14;
    if (max_len > 30)
        max_len = 30;
    g->name_actor = actor_id;
    g->name_max = max_len;
    snprintf(g->name_buf, sizeof(g->name_buf), "%s", g->actor_names[actor_id]);
    g->name_len = (int)strlen(g->name_buf);
    if (g->name_len > max_len)
        g->name_len = max_len;
    g->name_buf[g->name_len] = 0;
    g->name_sel = 0;
    g->name_prev = ~0;
    g->name_active = 1;
    if (!g->msg_img)
        g->msg_img = img_new(VIEW_W, 150);
    build_name_screen(g);
    plat_log("name input: actor %d max %d", actor_id, max_len);
}

static void name_update(game *g, int buttons)
{
    int press = buttons & ~g->name_prev;
    g->name_prev = buttons;
    int row = g->name_sel / 16, col = g->name_sel % 16;
    if (press & PB_LEFT) {
        col = (col + 15) % 16;
        g->name_sel = row * 16 + col;
        build_name_screen(g);
    }
    if (press & PB_RIGHT) {
        col = (col + 1) % 16;
        g->name_sel = row * 16 + col;
        build_name_screen(g);
    }
    if (press & PB_UP) {
        row = (row + 2) % 3;
        g->name_sel = row * 16 + col;
        build_name_screen(g);
    }
    if (press & PB_DOWN) {
        row = (row + 1) % 3;
        g->name_sel = row * 16 + col;
        build_name_screen(g);
    }
    if (press & PB_OK) {
        char ch = NAME_ROWS[row][col];
        if (ch && g->name_len < g->name_max) {
            g->name_buf[g->name_len++] = ch;
            g->name_buf[g->name_len] = 0;
            build_name_screen(g);
        }
    }
    if (press & PB_CANCEL) {
        if (g->name_len > 0) {
            g->name_buf[--g->name_len] = 0;
            build_name_screen(g);
        }
    }
    if (press & PB_START) {
        if (g->name_len == 0)
            return;
        snprintf(g->actor_names[g->name_actor],
                 sizeof(g->actor_names[g->name_actor]), "%s", g->name_buf);
        battle_actor_set_name(g, g->name_actor, g->name_buf);
        plat_log("name: actor %d -> '%s'", g->name_actor, g->name_buf);
        g->name_active = 0;
    }
}

static void name_draw(game *g)
{
    if (!g->msg_img)
        return;
    int y = g->height - g->msg_img->h - 8;
    toned_rect(g, 0, y, g->msg_img->w, g->msg_img->h, 1);
    img_fill(g->view, 0, y, g->msg_img->w, g->msg_img->h, 0x000000FF);
    blit_window(g, g->view, g->msg_img, g->msg_img->w, g->msg_img->h, 0, y);
}

/* --- input number (command 103) ---------------------------------------- */

static void build_number_screen(game *g)
{
    img_t *m = g->msg_img;
    msg_img_changed();
    int prev_size = text_set_size(MSG_FONT);
    int lh = text_line_height();
    window_clear(m);
    window_plate(m, 0, 0, m->w, m->h, (unsigned)g->window_color);
    text_draw_line(m, 12, 6 + lh - 8, "Enter number:", 0xC0C0C0FF);

    char line[32];
    int x = 24;
    text_set_size(18);
    for (int i = 0; i < g->number_digits; i++) {
        snprintf(line, sizeof(line), "%d", g->number_digit[i]);
        if (i == g->number_pos)
            img_fill(m, x - 6, 44, 30, 30, 0x75535CFF);
        text_draw_line(m, x, 68, line,
                       i == g->number_pos ? 0xFFFFFFFF : 0xFFFFFFFF);
        x += 32;
    }
    text_set_size(MSG_FONT);
    snprintf(line, sizeof(line), "%s", "UP/DOWN change  OK next/confirm");
    text_draw_line(m, 12, m->h - 12, line, 0x888888FF);
    text_set_size(prev_size);
}

void game_open_number_input(game *g, int variable_id, int digits)
{
    if (digits < 1)
        digits = 1;
    if (digits > 8)
        digits = 8;
    g->number_var = variable_id;
    g->number_digits = digits;
    g->number_pos = 0;
    g->number_prev = ~0;
    for (int i = 0; i < 8; i++)
        g->number_digit[i] = 0;
    g->number_active = 1;
    if (!g->msg_img)
        g->msg_img = img_new(VIEW_W, 150);
    build_number_screen(g);
    plat_log("number input: variable %d, %d digit(s)", variable_id, digits);
}

static void number_update(game *g, int buttons)
{
    int press = buttons & ~g->number_prev;
    g->number_prev = buttons;
    int pos = g->number_pos;
    if (press & PB_UP) {
        g->number_digit[pos] = (g->number_digit[pos] + 1) % 10;
        build_number_screen(g);
    }
    if (press & PB_DOWN) {
        g->number_digit[pos] = (g->number_digit[pos] + 9) % 10;
        build_number_screen(g);
    }
    if (press & PB_LEFT) {
        if (g->number_pos > 0)
            g->number_pos--;
        build_number_screen(g);
    }
    if (press & PB_RIGHT) {
        if (g->number_pos + 1 < g->number_digits)
            g->number_pos++;
        build_number_screen(g);
    }
    if (press & PB_CANCEL) {
        g->number_digit[pos] = 0;
        build_number_screen(g);
    }
    int confirm = (press & PB_START) != 0;
    if (press & PB_OK) {
        if (g->number_pos + 1 < g->number_digits) {
            g->number_pos++;
            build_number_screen(g);
            return;
        }
        confirm = 1;
    }
    if (!confirm)
        return;
    int value = 0;
    for (int i = 0; i < g->number_digits; i++)
        value = value * 10 + g->number_digit[i];
    if (g->number_var >= 0 && g->number_var < MV_VARIABLES)
        g->variables[g->number_var] = value;
    g->number_active = 0;
    plat_log("number: variable %d = %d", g->number_var, value);
}

static void number_draw(game *g)
{
    if (!g->msg_img)
        return;
    int y = g->height - g->msg_img->h - 8;
    toned_rect(g, 0, y, g->msg_img->w, g->msg_img->h, 1);
    img_fill(g->view, 0, y, g->msg_img->w, g->msg_img->h, 0x000000FF);
    blit_window(g, g->view, g->msg_img, g->msg_img->w, g->msg_img->h, 0, y);
}

/* Options live in their own small file, like MV's config.rpgsave. */
static void options_load(game *g)
{
    g->opt_bgm = g->opt_bgs = g->opt_me = g->opt_se = 100;
    g->opt_dash = g->opt_remember = 0;
    g->opt_clock = 1;
    FILE *f = fopen("config.dat", "rb");
    if (!f)
        return;
    int v[7] = {0, 0, 100, 100, 100, 100, 1};
    if (fscanf(f, "%d %d %d %d %d %d %d", &v[0], &v[1], &v[2], &v[3], &v[4],
               &v[5], &v[6]) >= 6) {
        g->opt_clock = v[6] != 0;
        g->opt_dash = v[0] != 0;
        g->opt_remember = v[1] != 0;
        g->opt_bgm = v[2];
        g->opt_bgs = v[3];
        g->opt_me = v[4];
        g->opt_se = v[5];
        audio_set_bgm_master(g->opt_bgm);
        audio_set_bgs_master(g->opt_bgs);
        audio_set_me_master(g->opt_me);
        audio_set_se_master(g->opt_se);
    }
    fclose(f);
}

static void options_save(game *g)
{
    FILE *f = fopen("config.dat", "wb");
    if (!f)
        return;
    fprintf(f, "%d %d %d %d %d %d %d\n", g->opt_dash, g->opt_remember,
            g->opt_bgm, g->opt_bgs, g->opt_me, g->opt_se, g->opt_clock);
    fclose(f);
}

static void title_open(game *g)
{
    /* Title screen: the package step writes img/title.png at 320x181. */
    g->title_active = 1;
    g->title_sel = 0;
    g->title_prev = ~0;
    g->title_has_save = 0;
    g->title_options = 0;
    g->opt_sel = 0;
    options_load(g);
    FILE *sv = fopen("save1.dat", "rb");
    if (sv) {
        g->title_has_save = 1;
        fclose(sv);
    }
    /* Window_TitleCommand.selectLast: prefer Continue when a save exists. */
    g->title_sel = g->title_has_save ? 1 : 0;
    char tpath[512];
    if (g->title1_name[0]) {
        snprintf(tpath, sizeof(tpath), "%s/img/titles1/%s.png", g->game_dir,
                 g->title1_name);
        if (img_load_png(&g->title_img, tpath) != 0) {
            g->title_img = NULL;
            plat_log("title: cannot load %s", tpath);
        } else {
            plat_log("title: title1 '%s' %dx%d", g->title1_name,
                     g->title_img->w, g->title_img->h);
        }
    }
    if (!g->title_img) {
        snprintf(tpath, sizeof(tpath), "%s/img/title.png", g->game_dir);
        if (img_load_png(&g->title_img, tpath) != 0) {
            g->title_img = NULL;
            plat_log("title: cannot load %s", tpath);
        }
    }
    if (g->title2_name[0]) {
        snprintf(tpath, sizeof(tpath), "%s/img/titles2/%s.png", g->game_dir,
                 g->title2_name);
        if (img_load_png(&g->title_img2, tpath) != 0) {
            g->title_img2 = NULL;
            plat_log("title: cannot load %s", tpath);
        } else {
            plat_log("title: title2 '%s' %dx%d", g->title2_name,
                     g->title_img2->w, g->title_img2->h);
        }
    }
    /* Bake the title artwork once: the title screen is static, and scaling
     * two 816x624 images every frame is expensive on the PSP. */
    {
        img_t vb = {g->width, g->height, 0, g_scene_px};
        img_fill(&vb, 0, 0, vb.w, vb.h, 0x101030FF);
        if (g->title_img)
            img_blit_scaled(&vb, g->title_img, 0, 0, g->title_img->w,
                            g->title_img->h, 0, 0, g->width, g->height);
        if (g->title_img2)
            img_blit_scaled(&vb, g->title_img2, 0, 0, g->title_img2->w,
                            g->title_img2->h, 0, 0, g->width, g->height);
        if (g->title_img) {
            img_free(g->title_img);
            g->title_img = NULL;
        }
        if (g->title_img2) {
            img_free(g->title_img2);
            g->title_img2 = NULL;
        }
        g->title_bg = 1;
    }
    if (g->title_bgm[0]) {
        audio_stop_bgm();
        audio_play_bgm(g->title_bgm, g->title_bgm_volume);
        plat_log("title: bgm '%s', save %d", g->title_bgm,
                 g->title_has_save);
    }

}

void game_return_to_title(game *g)
{
    battle_abort();
    plat_log("title: returned from the game");
    script_stop();
    g->menu_active = g->shop_active = g->name_active = g->number_active = 0;
    g->route_active = g->moving = g->enc_effect = 0;
    g->fade_alpha = g->fade_target = 0;
    title_open(g);
}

void game_pretitle(game *g)
{
    audio_stop_bgm();
    g->title_active = 0;
    g->map.event_count = 0;
    if (game_change_map(g, PRETITLE_MAP, 0, 0, 2) < 0) {
        game_return_to_title(g);
        return;
    }
    g->plr.transparent = 1;
    plat_log("pretitle: map %d", PRETITLE_MAP);
}

int game_init(game *g, const char *game_dir)
{
    memset(g, 0, sizeof(*g));
    g->game_dir = game_dir;
    g->width = VIEW_W;
    g->height = VIEW_H;

    void *blob = NULL;
    json_doc doc;
    int map_id = 1, sx = 0, sy = 0, actor_id = 1;

    if (load_json_file(game_dir, "System.json", &doc, &blob) == 0) {
        json_int(&doc, json_get(&doc, 0, "startMapId"), &map_id);
        json_int(&doc, json_get(&doc, 0, "startX"), &sx);
        json_int(&doc, json_get(&doc, 0, "startY"), &sy);
        terms_load(&doc);
        g->start_map = map_id;
        g->start_x = sx;
        g->start_y = sy;
        int party = json_get(&doc, 0, "party");
        json_int(&doc, json_at(&doc, party, 0), &actor_id);
        int tone = json_get(&doc, 0, "windowTone");
        int tr = 0, tg = 0, tb = 0;
        json_int(&doc, json_at(&doc, tone, 0), &tr);
        json_int(&doc, json_at(&doc, tone, 1), &tg);
        json_int(&doc, json_at(&doc, tone, 2), &tb);
        /* Window.png's backdrop tile averages (65,60,54); MV adds the tone. */
        int wr = 65 + tr, wg = 60 + tg, wb = 54 + tb;
        if (wr < 0) wr = 0;
        if (wr > 255) wr = 255;
        if (wg < 0) wg = 0;
        if (wg > 255) wg = 255;
        if (wb < 0) wb = 0;
        if (wb > 255) wb = 255;
        g->window_color = (wr << 24) | (wg << 16) | (wb << 8) | 0xFF;
        plat_log("window tone %d,%d,%d -> #%02X%02X%02X", tr, tg, tb, wr, wg, wb);
        json_string(&doc, json_get(&doc, 0, "title1Name"), g->title1_name,
                    sizeof(g->title1_name));
        json_string(&doc, json_get(&doc, 0, "title2Name"), g->title2_name,
                    sizeof(g->title2_name));
        g->title_bgm_volume = 90;
        int tb2 = json_get(&doc, 0, "titleBgm");
        if (tb2 >= 0) {
            json_string(&doc, json_get(&doc, tb2, "name"), g->title_bgm,
                        sizeof(g->title_bgm));
            json_int(&doc, json_get(&doc, tb2, "volume"),
                     &g->title_bgm_volume);
        }
        /* gameoverMe is "Gameover2" in the original project. */
        g->gameover_me_volume = 90;
        int gme = json_get(&doc, 0, "gameoverMe");
        if (gme >= 0) {
            json_string(&doc, json_get(&doc, gme, "name"), g->gameover_me,
                        sizeof(g->gameover_me));
            json_int(&doc, json_get(&doc, gme, "volume"),
                     &g->gameover_me_volume);
        }
        int snd = json_get(&doc, 0, "sounds");
        for (int i = 0; i < SYS_COUNT && i < json_count(&doc, snd); i++) {
            int s = json_at(&doc, snd, i), vol = 90;
            char name[64] = {0};
            json_string(&doc, json_get(&doc, s, "name"), name, sizeof(name));
            json_int(&doc, json_get(&doc, s, "volume"), &vol);
            audio_set_sys_se(i, name, vol);
        }
        json_free(&doc);
        plat_free_file(blob);
        blob = NULL;
        plat_log("system: map %d at (%d,%d) actor %d", map_id, sx, sy, actor_id);
    }

    if (load_json_file(game_dir, "Actors.json", &doc, &blob) == 0) {
        int n = json_count(&doc, 0);
        for (int i = 1; i < n && i < 48; i++) {
            int a = json_at(&doc, 0, i);
            if (a >= 0)
                json_string(&doc, json_get(&doc, a, "name"),
                            g->actor_names[i], sizeof(g->actor_names[i]));
        }
        int a = json_at(&doc, 0, actor_id);
        json_string(&doc, json_get(&doc, a, "characterName"), g->sheet,
                    sizeof(g->sheet));
        json_int(&doc, json_get(&doc, a, "characterIndex"), &g->sheet_index);
        json_free(&doc);
        plat_free_file(blob);
        blob = NULL;
    }

    /* CustomFaceVariable runs updatePlayerImage() when the map scene starts. */
    game_player_refresh(g);

    char cepath[512];
    snprintf(cepath, sizeof(cepath), "%s/data/CommonEvents.evb", game_dir);
    g->ce = evb_load(cepath);
    if (!g->ce)
        return -1;
    g->light_radius = 300;

    time_reset(g);
    g->gold = 0;
    g->view = img_new(VIEW_W, VIEW_H);
    if (g->view) {                      /* the GE wants aligned pictures */
        void *px = memalign(64, VIEW_W * VIEW_H * 4);
        if (px) {
            memset(px, 0, VIEW_W * VIEW_H * 4);
            free(g->view->px);
            g->view->px = px;
        } else {
            gpu_off = 1;
        }
    }
    g->msg_img = img_new(VIEW_W, 150);
    g->choice_img = img_new(VIEW_W, CHOICE_ROWS * 16 + 16);
    {
        char skin[300];
        snprintf(skin, sizeof(skin), "%s/img/system/skin.png", g->game_dir);
        ui_skin_load(skin);
    }
    g->fps_img = img_new(170, 30);
    g->fps_last = plat_wall_ms();
    g->fps_value = -1;
    if (!g->view || !g->msg_img || !g->fps_img) {
        plat_log("game: out of memory for the view");
        return -1;
    }

    char font[512];
    snprintf(font, sizeof(font), "%s/fonts/gamefont.ttf", game_dir);
    if (text_init(font, 20) != 0)
        plat_log("font: load failed");

    audio_init(game_dir);
    screen_init(game_dir);
    anim_init(game_dir);

    g->plr.opacity = 255;
    script_init(g);
    battle_load_party(g);
    if (game_change_map(g, map_id, sx, sy, 2) < 0)
        return -1;
    /* The saved game is deliberately NOT loaded here: loading a heavy map
     * (11+ MB of tilesets) before the title screen left too little heap for
     * the title artwork and made Continue reload the map twice.  Auto-start
     * hooks call game_load() explicitly (main.c); the title's Continue command
     * loads the save when chosen. */

    title_open(g);

    /* FPS overlay: on by default for this debug build; L toggles it. */
    g->show_fps = 0;
    FILE *ff = fopen("hidefps.txt", "rb");
    if (ff) {
        g->show_fps = 0;
        fclose(ff);
    }
    ff = fopen("showfps.txt", "rb");
    if (ff) {
        g->show_fps = 1;
        fclose(ff);
    }
    plat_log("fps overlay: %s (SELECT toggles)", g->show_fps ? "on" : "off");
    return 0;
}


/* Game_Player.checkEventTriggerTouch: walking against a tile starts a touch event
 * on it only when that event is on the player's level ("same as characters"). */
static void bump_trigger(game *g, int x, int y)
{
    for (int i = 0; i < g->map.event_count; i++) {
        const mv_event *ev = &g->map.events[i];
        int trig = 0, prio = 1;
        if (ev->x == x && ev->y == y && !ev->erased &&
            mv_page_info(&g->map, ev, ev->page_index, &trig, &prio) == 0 &&
            (trig == 1 || trig == 2) && prio == 1 && script_event_has_list(g, i)) {
            script_start_event(g, i);
            return;
        }
    }
}

static void touch_trigger(game *g)
{
    int x = g->px / MV_TILE, y = g->py / MV_TILE;
    for (int i = 0; i < g->map.event_count; i++) {
        const mv_event *ev = &g->map.events[i];
        int trig = 0, prio = 1;
        if (ev->x == x && ev->y == y && !ev->erased &&
            mv_page_info(&g->map, ev, ev->page_index, &trig, &prio) == 0 &&
            (trig == 1 || trig == 2) && prio != 1 && script_event_has_list(g, i)) {
            script_start_event(g, i);
            return;
        }
    }
}

/* MV's encounter counter: a step on a map with an encounter list eventually
 * starts a random troop. Script scenes and messages pause the counter. */
static void try_encounter(game *g)
{
    if (g->map.encounter_count <= 0 || g->map.encounter_step <= 0)
        return;
    if (script_active() || g->msg_active || g->choice_active)
        return;
    g->enc_steps++;
    if (g->enc_steps < g->enc_target)
        return;
    g->enc_steps = 0;
    g->enc_target = g->map.encounter_step * (80 + rand() % 41) / 100;
    if (g->enc_target < 1)
        g->enc_target = 1;
    g->enc_troop = g->map.encounters[rand() % g->map.encounter_count];
    g->enc_effect = 60;
    audio_play_sys(SYS_BATTLE_START);
    plat_log("encounter: troop %d, transition start", g->enc_troop);
}

/* RPG Maker MV's default encounter transition: zoom/flash/fade over 60 frames.
 * The map keeps its BGM until frame 30, when the battle BGM replaces it. */
static void encounter_effect_update(game *g)
{
    g->enc_effect--;
    int elapsed = 60 - g->enc_effect;
    if (elapsed == 2)
        screen_start_flash(255, 255, 255, 255, 30);
    else if (elapsed == 10)
        screen_start_flash(255, 255, 255, 255, 30);
    else if (elapsed == 30) {
        battle_play_bgm(g);
        g->fade_target = 255;
    }
    if (g->enc_effect <= 0) {
        int troop = g->enc_troop;
        g->enc_effect = 0;
        g->fade_alpha = 0;
        g->fade_target = 0;
        if (battle_start(g, troop) < 0) {
            if (g->map.autoplay_bgm && g->map.bgm_name[0])
                audio_play_bgm(g->map.bgm_name, g->map.bgm_volume);
        }
    }
}

static void front_tile(int dir, int *x, int *y)
{
    if (dir == 2) ++*y;
    else if (dir == 8) --*y;
    else if (dir == 4) --*x;
    else ++*x;
}

/* normal: characters (any player trigger); otherwise things on the floor. */
static int start_event_at(game *g, int x, int y, int normal)
{
    for (int i = 0; i < g->map.event_count; i++) {
        const mv_event *ev = &g->map.events[i];
        if (ev->erased || ev->x != x || ev->y != y ||
            (ev->priority == 1) != normal)
            continue;
        int trig = 0, prio = 1;
        if (mv_page_info(&g->map, ev, ev->page_index, &trig, &prio) < 0 ||
            trig > (normal ? 2 : 0) || !script_event_has_list(g, i))
            continue;
        script_start_event(g, i);
        return 1;
    }
    return 0;
}

/* GALV_ActionIndicators: the icon of the event the player could talk to. */
static void icon_update(game *g)
{
    (void)g;
}

static void message_tick(game *g);

void game_update(game *g, int buttons)
{
    g->frame++;
    if (!g->title_active && ++g->play_ticks >= 60) {
        g->play_ticks = 0;
        g->playtime++;
        if (!battle_active() && !g->gameover_active) {
            time_add_min(g);
            time_tint(g);
        }
    }
    if (g->bump_wait > 0)
        g->bump_wait--;
    if (g->name_count > 0) {
        g->name_count--;
        g->name_alpha = g->name_alpha > 239 ? 255 : g->name_alpha + 16;
    } else if (g->name_alpha > 0) {
        g->name_alpha = g->name_alpha < 16 ? 0 : g->name_alpha - 16;
    }
    screen_update();
    message_tick(g);

    int press = buttons & ~g->fps_prev_buttons;
    g->btn_hold = buttons && buttons == g->fps_prev_buttons ? g->btn_hold + 1 : 0;
    g->fps_prev_buttons = buttons;
    g->btn_press = press;
    g->btn_repeat = press | (g->btn_hold >= 24 && g->btn_hold % 6 == 0 ? buttons : 0);
    if (press & PB_MENU) {              /* SELECT */
        g->show_fps = !g->show_fps;
        plat_log("fps overlay: %s", g->show_fps ? "on" : "off");
    }

    /* Fades must keep progressing in every scene, including the title screen
     * (the initial map load leaves fade_alpha at 255 for the fade-in). */
    if (g->fade_alpha < g->fade_target) {
        g->fade_alpha += 8;
        if (g->fade_alpha > g->fade_target)
            g->fade_alpha = g->fade_target;
    } else if (g->fade_alpha > g->fade_target) {
        g->fade_alpha -= 8;
        if (g->fade_alpha < g->fade_target)
            g->fade_alpha = g->fade_target;
    }

    if (g->title_active) {
        title_update(g, buttons);
        return;
    }
    if (g->gameover_active) {
        if (g->gameover_timer > 0)
            g->gameover_timer--;
        else if (g->btn_press & PB_OK) {        /* MV waits for a key */
            g->gameover_active = 0;
            img_free(over_img);
            over_img = NULL;
            game_return_to_title(g);
        }
        return;
    }

    gab_tick(g);
    credits_tick(g, buttons);
    if (g->timer_on && g->timer_frames > 0 && !g->menu_active)
        g->timer_frames--;
    anim_update(g);
    if (g->balloon_active) {
        if (g->balloon_timer > 0)
            g->balloon_timer--;
        if (g->balloon_timer <= 0)
            g->balloon_active = 0;
    }

    if (battle_active()) {
        battle_update(g, buttons);
        return;
    }
    if (g->enc_effect > 0) {
        encounter_effect_update(g);
        return;
    }
    if (g->menu_active) {
        menu_update(g, buttons);
        return;
    }
    if (g->name_active) {
        name_update(g, buttons);
        return;
    }
    if (g->number_active) {
        number_update(g, buttons);
        return;
    }
    if (g->shop_active) {
        shop_update(g, buttons);
        return;
    }
    if (g->pages_dirty)
        game_refresh_pages(g);
    if (g->scroll_rest > 0) {           /* Game_Map.updateScroll */
        int n = 1 << g->scroll_speed;
        n = n < g->scroll_rest ? n : g->scroll_rest;
        g->scroll_rest -= n;
        g->scroll_x += g->scroll_dir == 6 ? n : g->scroll_dir == 4 ? -n : 0;
        g->scroll_y += g->scroll_dir == 2 ? n : g->scroll_dir == 8 ? -n : 0;
    }
    events_step(g);
    int talking = g->msg_active || g->choice_active;
    script_update_parallel(g, buttons);
    if (talking && !g->msg_active && !g->choice_active)
        press = 0;                      /* it closed the message, no more */
    if (g->title_active || g->gameover_active || battle_active())
        return;
    /* Scene_Map.menuCalling: a press during a step counts when it ends. */
    if (script_active())
        g->call_keys = 0;
    else
        g->call_keys |= press & (PB_START | PB_CANCEL | PB_JUMP | PB_R | PB_L);
    if (0 && (press & PB_JUMP) && g->jump_count == 0 && !script_active() &&
        !g->route_active && !g->msg_active && !g->choice_active)
        jump_start(g);
    if (g->jump_count > 0) {
        int left = --g->jump_count, all = g->jump_total;
        int ex = g->tx * MV_TILE, ey = g->ty * MV_TILE;
        g->px = ex - (ex - g->jump_x) * left / all;
        g->py = ey - (ey - g->jump_y) * left / all;
        if (left == 0 && (ex != g->jump_x || ey != g->jump_y)) {
            touch_trigger(g);
            try_encounter(g);
        }
        return;
    }
    if (g->moving) {
        /* TDDP_ManageDashing "Force Dashing": always, unless forbidden. */
        int dash = g->step_dash;    /* updateDashing: fixed for the step */
        int speed = dash ? DASH_SPEED : WALK_SPEED;
        g->walk_idle = 0;
        int tpx = g->tx * MV_TILE;
        int tpy = g->ty * MV_TILE;
        int dx = tpx - g->px;
        int dy = tpy - g->py;
        if (dx != 0) {
            if (abs(dx) <= speed)
                g->px = tpx;
            else
                g->px += dx > 0 ? speed : -speed;
        }
        if (dy != 0) {
            if (abs(dy) <= speed)
                g->py = tpy;
            else
                g->py += dy > 0 ? speed : -speed;
        }
        if (++g->walk >= (dash ? DASH_ANIM_TICKS : WALK_ANIM_TICKS) * 4)
            g->walk = 0;
        g->pattern = (int[]){1, 2, 1, 0}[g->walk / (dash ? DASH_ANIM_TICKS
                                                         : WALK_ANIM_TICKS)];
        if (g->px == tpx && g->py == tpy) {
            g->moving = 0;
            /* MV checks the tile after every step unless the map interpreter
             * runs.  A parallel event's route (the speed check, common event
             * 40, sets one again and again) only stops encounters. */
            if (!script_active()) {
                touch_trigger(g);
                if (!g->route_active)
                    try_encounter(g);
            }
        }
        return;
    }
    /* Keep the step cycle running across tiles; stand still once stopped. */
    if (++g->walk_idle > 2) {
        g->pattern = 1;
        g->walk = 0;
    }
    if (script_active()) {
        script_update(g, buttons);
        return;
    }
    int call = g->call_keys;            /* a forced route does not block these */
    g->call_keys = 0;
    if (call && !g->msg_active && !g->choice_active && !g->number_active) {
        if ((call & (PB_START | PB_CANCEL | PB_JUMP)) && !g->no_menu) {
            audio_play_sys(SYS_OK);
            menu_open(g);
            return;
        }
        /* YEP_ButtonCommonEvents: key T lights a torch, key C is the phase. */
        if ((call & PB_R) && script_start_common(g, CE_TORCH) == 0)
            return;
        if ((call & PB_L) && script_start_common(g, CE_PHASE) == 0)
            return;
    }
    /* An OK press during the short route of the speed check (common event 40)
     * counts when the route is over; a longer scene forgets it. */
    if (g->route_active && (press & PB_OK) && !g->msg_active && !g->choice_active)
        g->ok_wait = 6;
    else if (g->ok_wait > 0 && --g->ok_wait > 0 && !g->route_active)
        press |= PB_OK;
    if (g->msg_active || g->choice_active || !g->route_active)
        g->ok_wait = 0;
    if (g->route_active || g->msg_active || g->number_active)
        return;
    if (g->choice_active)
        return;

    if (script_start_autorun_common(g))
        return;
    if (!g->moving && g->autorun_cd == 0) {
        for (int k = 0; k < ev_auto_n && ev_auto[k] < g->map.event_count; k++) {
            int i = ev_auto[k];
            if (g->map.events[i].erased)
                continue;
            int trig = 0, prio = 1;
            mv_page_info(&g->map, &g->map.events[i],
                         g->map.events[i].page_index, &trig, &prio);
            if (trig == 3) {
                script_start_event(g, i);
                if (script_active()) {
                    g->autorun_cd = 0;  /* keeps a stuck autorun from spinning */
                    return;
                }
            }
        }
    }
    if (g->autorun_cd > 0)
        g->autorun_cd--;

    int d = dir_from_buttons(buttons);
    if (d) {
        g->dir = d;
        if (!can_walk(g, d)) {
            /* MV's player touch also fires when the player bumps into a
             * blocked tile: doors are commonly an event on the wall tile with
             * trigger 1 and no graphic. */
            int fx = g->px / MV_TILE;
            int fy = g->py / MV_TILE;
            switch (d) {
            case 2: fy++; break;
            case 8: fy--; break;
            case 4: fx--; break;
            case 6: fx++; break;
            }
            bump_trigger(g, fx, fy);
            return;
        }
        int nx = g->px / MV_TILE;
        int ny = g->py / MV_TILE;
        switch (d) {
        case 2: ny++; break;
        case 8: ny--; break;
        case 4: nx--; break;
        case 6: nx++; break;
        }
        g->moving = 1;
        g->step_dash = !g->no_dash && !g->map.no_dash;
        g->tx = nx;
        g->ty = ny;
        followers_step(g);
        footstep(g, nx, ny, 120);
        return;
    }

    if (press & PB_OK) {                /* isTriggered: once per press */
        /* Game_Player.triggerButtonAction: the event underfoot, the one in
         * front, then the one behind a counter. */
        int x = g->px / MV_TILE, y = g->py / MV_TILE;
        if (start_event_at(g, x, y, 0))
            return;
        front_tile(g->dir, &x, &y);
        if (start_event_at(g, x, y, 1))
            return;
        if (mv_is_counter(&g->map, &g->ts, x, y)) {
            front_tile(g->dir, &x, &y);
            start_event_at(g, x, y, 1);
        }
    }
}

static void draw_event(game *g, const mv_event *ev)
{
    if (ev->transparent || ev->opacity < 64)
        return;
    int px = ev->mpx, py = ev->mpy;
    if (ev->sheet[0]) {
        /* Game_CharacterBase.updateAnimation: 0 1 2 1, walking 1.5x faster. */
        static const int SEQ[4] = {0, 1, 2, 1};
        int walk = ev->moving && ev->walk_anime;
        int wait = (9 - ev->speed) * (walk ? 2 : 3);
        int pattern = ev->pattern;
        if ((walk || ev->step_anime) && wait > 0)
            pattern = SEQ[g->frame / wait % 4];
        mv_draw_actor_px(g->view, g->game_dir, ev->sheet, ev->index, px - g->camx,
                         py - g->camy, ev->direction, pattern);
    } else if (ev->tile_id) {
        mv_draw_tile(g->view, &g->ts, ev->tile_id, px - g->camx, py - g->camy, 0);
    }
}

static void draw_shadow(game *g, int px, int py)
{
    static int tried;
    if (!g->shadow_img && !tried) {
        char path[512];
        tried = 1;
        snprintf(path, sizeof(path), "%s/img/system/Shadow1.png", g->game_dir);
        if (img_load_png(&g->shadow_img, path) < 0)
            g->shadow_img = NULL;
    }
    if (g->shadow_img)
        img_blit(g->view, g->shadow_img, 0, 0, g->shadow_img->w,
                 g->shadow_img->h,
                 px - g->camx + (MV_TILE - g->shadow_img->w) / 2,
                 py - g->camy + MV_TILE - 1 - g->shadow_img->h);
}

/* Characters in MV's order: priority layer, then y, then events before the
 * followers (last one first) before the player.  over = 1 draws the events
 * that are above the characters, which also cover the upper tiles. */
static void draw_characters(game *g, int over)
{
    struct { int key, who; } list[MV_MAX_EVENTS + 4];
    int n = 0;
    for (int i = 0; i < g->map.event_count; i++) {
        const mv_event *ev = &g->map.events[i];
        if (ev->erased || (!ev->sheet[0] && !ev->tile_id) ||
            (ev->priority == 2) != over)
            continue;
        int px = ev->mpx;
        int py = ev->mpy;
        if (px < g->camx - 144 || px > g->camx + g->width + 96 ||
            py < g->camy - 96 || py > g->camy + g->height + 192)
            continue;
        list[n].key = ((ev->priority == 0 ? 0 : 1) << 20) + (py << 4);
        list[n++].who = i;
    }
    if (!over && !g->plr.transparent && g->plr.opacity >= 64) {
        int x, y;
        for (int i = 2; i >= 0; i--) {
            if (g->no_followers || i + 1 >= battle_party_count())
                continue;
            follower_pos(g, i, &x, &y);
            list[n].key = (1 << 20) + (y << 4) + 1;
            list[n++].who = -2 - i;
        }
        /* A vertical jump passes over the characters on the way. */
        list[n].key = (1 << 20) + (g->py << 4) + 2 +
                      (g->jump_count > 0 && g->jump_y != g->ty * MV_TILE
                           ? 1 << 19 : 0);
        list[n++].who = -1;
    }
    for (int i = 1; i < n; i++)      /* insertion sort: short, almost sorted */
        for (int k = i; k > 0 && list[k].key < list[k - 1].key; k--) {
            int key = list[k].key, who = list[k].who;
            list[k] = list[k - 1];
            list[k - 1].key = key;
            list[k - 1].who = who;
        }
    for (int i = 0; i < n; i++) {
        int who = list[i].who;
        if (who >= 0) {
            draw_event(g, &g->map.events[who]);
        } else if (who == -1) {
            if (g->sheet[0])
                draw_shadow(g, g->px, g->py);
            mv_draw_actor_px(g->view, g->game_dir, g->sheet, g->sheet_index,
                             g->px - g->camx,
                             g->py - g->camy - jump_height(g), g->dir,
                             g->pattern);
        } else {
            int x, y, index = 0, f = -2 - who;
            const char *sheet = battle_party_sheet(f + 1, &index);
            follower_pos(g, f, &x, &y);
            if (!sheet)
                continue;
            draw_shadow(g, x, y);
            mv_draw_actor_px(g->view, g->game_dir, sheet, index, x - g->camx,
                             y - g->camy - jump_height(g), g->fol[f].dir,
                             g->pattern);
        }
    }
}

static void draw_icon(game *g)
{
    icon_update(g);
    if (g->icon_event < 0 || g->icon_event >= g->map.event_count ||
        !g->icon_img || script_active())
        return;
    const mv_event *ev = &g->map.events[g->icon_event];
    if (ev->erased)
        return;
    int bob = g->frame / 8 % 8;
    blit_alpha(g->view, g->icon_img, ev->x * MV_TILE - g->camx + 8,
               ev->y * MV_TILE - g->camy + MV_TILE - 6 - 38 - 32 +
                   (bob < 4 ? bob : 7 - bob), 200);
}

/* GALV_VisibilityRange: black everywhere but a hole around the player;
 * variable 3 is the zoom and variable 4 the opacity. */

static int draw_run(img_t *dst, int x, int y, const char *s, int len,
                    unsigned color)
{
    char tmp[MV_MAX_TEXT];
    if (len > MV_MAX_TEXT - 1)
        len = MV_MAX_TEXT - 1;
    memcpy(tmp, s, (size_t)len);
    tmp[len] = 0;
    return text_draw_line(dst, x, y, tmp, color);
}

/* One line with inline \C[n] colours; returns the advance. */
static int draw_coded_line(img_t *dst, int x, int y, const char *text,
                           unsigned color)
{
    char run[MV_MAX_TEXT];
    int n = 0, cx = x, base = text_size();
    unsigned cur = color;
    const char *p = text;
    while (*p) {
        if (*p == '\\' && p[1] && (p[1] == 'C' || p[1] == 'c') && p[2] == '[') {
            if (n) {
                cx += draw_run(dst, cx, y, run, n, cur);
                n = 0;
            }
            p += 3;
            int v = 0, got = 0;
            while (*p && *p != ']') {
                if (*p >= '0' && *p <= '9') {
                    v = v * 10 + (*p - '0');
                    got = 1;
                }
                p++;
            }
            if (*p == ']')
                p++;
            cur = (got && v >= 0 && v < 32) ? text_color(v) : color;
            continue;
        }
        if (*p == '\\') {
            p++;
            if (*p == '{' || *p == '}') {       /* 12 of 28 px per step */
                if (n) {
                    cx += draw_run(dst, cx, y, run, n, cur);
                    n = 0;
                }
                int size = text_size() + (*p == '{' ? 5 : -5);
                if (size >= 6 && size <= 36)
                    text_set_size(size);
            }
            if (*p)
                p++;
            continue;
        }
        run[n++] = *p++;
        if (n >= MV_MAX_TEXT - 1) {
            cx += draw_run(dst, cx, y, run, n, cur);
            n = 0;
        }
    }
    if (n)
        cx += draw_run(dst, cx, y, run, n, cur);
    text_set_size(base);
    return cx - x;
}

/* Pre-wrap the message into visual lines (MV paginates by displayed lines,
 * not by source newlines).  Colour codes are kept, and a wrapped line starts
 * with the colour that was active at the break. */
static void add_vline(game *g, const char *line, int len)
{
    if (g->vline_count >= MV_MSG_VLINES)
        return;
    if (len > MV_MSG_VLINE_LEN - 1)
        len = MV_MSG_VLINE_LEN - 1;
    memcpy(g->vlines[g->vline_count], line, (size_t)len);
    g->vlines[g->vline_count][len] = 0;
    g->vline_count++;
}

static void wrap_message(game *g)
{
    int prev = text_set_size(MSG_FONT);
    int tx = MSG_PAD + (g->face_name[0] ? MSG_FACE + 2 : 0);
    int maxw = g->msg_img->w - tx - MSG_PAD;
    int space_w = text_width(" ");
    char line[MV_MSG_VLINE_LEN];
    char color[16] = {0};
    int llen = 0, lw = 0, has_text = 0, spaces = 0;
    const char *p = g->msg;

    g->vline_count = 0;
    line[0] = 0;

    while (*p) {
        if (*p == '\n') {
            add_vline(g, line, llen);
            llen = 0;
            lw = 0;
            has_text = spaces = 0;
            line[0] = 0;
            p++;
            continue;
        }
        if (*p == ' ') {
            p++;
            spaces++;
            continue;
        }

        char raw[MV_MAX_TEXT];
        char clean[MV_MAX_TEXT];
        int rn = 0, cn = 0;
        while (*p && *p != ' ' && *p != '\n') {
            if (*p == '\\' && p[1] && (p[1] == 'C' || p[1] == 'c') &&
                p[2] == '[') {
                const char *cs = p;
                p += 3;
                while (*p && *p != ']')
                    p++;
                if (*p == ']')
                    p++;
                int cl = (int)(p - cs);
                if (cl < (int)sizeof(color)) {
                    memcpy(color, cs, (size_t)cl);
                    color[cl] = 0;
                }
                if (rn + cl < (int)sizeof(raw)) {
                    memcpy(raw + rn, cs, (size_t)cl);
                    rn += cl;
                }
                continue;
            }
            if (*p == '\\') {
                p++;
                if (*p && strchr("{}.|<>", *p) && rn < (int)sizeof(raw) - 2) {
                    raw[rn++] = '\\';
                    raw[rn++] = *p;
                }
                if (*p)
                    p++;
                continue;
            }
            if (rn < (int)sizeof(raw) - 1)
                raw[rn++] = *p;
            if (cn < (int)sizeof(clean) - 1)
                clean[cn++] = *p;
            p++;
        }
        raw[rn] = 0;
        clean[cn] = 0;
        if (cn == 0) {              /* only codes: no space, no width */
            if (llen + rn < (int)sizeof(line)) {
                memcpy(line + llen, raw, (size_t)rn);
                llen += rn;
            }
            continue;
        }

        int ww = text_width(clean);
        int need = spaces * space_w + ww;
        if (has_text && lw + need > maxw) {
            add_vline(g, line, llen);
            llen = 0;
            lw = 0;
            has_text = 0;
            line[0] = 0;
            if (color[0]) {
                int cl = (int)strlen(color);
                if (cl < (int)sizeof(line)) {
                    memcpy(line, color, (size_t)cl);
                    llen = cl;
                }
            }
            need = ww;
            spaces = 0;
        }
        for (; spaces > 0 && llen < (int)sizeof(line) - 1; spaces--)
            line[llen++] = ' ';
        spaces = 0;
        if (llen + rn < (int)sizeof(line)) {
            memcpy(line + llen, raw, (size_t)rn);
            llen += rn;
        }
        lw += need;
        has_text = 1;
    }
    if (has_text || llen == 0)
        add_vline(g, line, llen);
    text_set_size(prev);
}

static int msg_serial;      /* counts message pages */
static unsigned msg_rev;    /* and every change of msg_img */
static void msg_img_changed(void) { msg_rev++; }

static void build_message(game *g)
{
    msg_serial++;
    msg_rev++;
    img_t *m = g->msg_img;
    int prev = text_set_size(MSG_FONT);
    const img_t *face = message_face(g);
    int tx = MSG_PAD;
    window_clear(m);
    if (g->msg_bg == 0) {
        window_plate(m, 0, 0, m->w, MSG_WIN_H, (unsigned)g->window_color);
    } else if (g->msg_bg == 1) {                /* dim: 24 px fades of 180 */
        for (int y = 0; y < MSG_WIN_H; y++) {
            int e = y < MSG_WIN_H - 1 - y ? y : MSG_WIN_H - 1 - y;
            img_fill(m, 0, y, m->w, 1, (unsigned)(e < 10 ? e * 153 / 10 : 153));
        }
    }

    if (face) {
        img_blit_scaled(m, face, 0, 0, face->w, face->h, MSG_PAD, MSG_PAD,
                        MSG_FACE, MSG_FACE);
        tx = MSG_PAD + MSG_FACE + 2;
    }

    g->msg_done = g->msg_line = g->msg_pos = g->msg_pause = g->msg_fast = 0;
    g->msg_x = tx;
    g->msg_size = MSG_FONT;
    g->msg_color = 0xFFFFFFFF;
    text_set_size(prev);
}

/* Window_Message.processCharacter: draws the next letter of the page (or ends
 * a line) and runs the codes before it. */
static void message_letter(game *g)
{
    int index = g->msg_page * MSG_LINES + g->msg_line;
    if (g->msg_line >= MSG_LINES || index >= g->vline_count) {
        g->msg_done = 1;
        return;
    }
    const char *p = g->vlines[index] + g->msg_pos;
    while (*p == '\\' && p[1]) {
        char code = p[1];
        p += 2;
        if ((code == 'C' || code == 'c') && *p == '[') {
            int v = atoi(p + 1);
            while (*p && *p != ']')
                p++;
            if (*p)
                p++;
            g->msg_color = v >= 0 && v < 32 ? text_color(v) : 0xFFFFFFFF;
        } else if (code == '{' || code == '}') {        /* 12 of 28 px */
            int size = g->msg_size + (code == '{' ? 5 : -5);
            if (size >= 6 && size <= 36)
                g->msg_size = size;
        } else if (code == '>' || code == '<') {
            g->msg_fast = code == '>';
        } else if (code == '.' || code == '|') {
            g->msg_pause = code == '.' ? 15 : 60;
            g->msg_pos = (int)(p - g->vlines[index]);
            return;
        }
    }
    if (!*p) {
        const img_t *face = g->face_name[0] ? message_face(g) : NULL;
        g->msg_line++;
        g->msg_pos = g->msg_fast = 0;
        g->msg_x = face ? MSG_PAD + MSG_FACE + 2 : MSG_PAD;
        g->msg_size = MSG_FONT;
        g->msg_color = 0xFFFFFFFF;
        if (g->msg_line >= MSG_LINES || index + 1 >= g->vline_count)
            g->msg_done = 1;
        return;
    }
    char letter[8];
    int n = 0;
    do
        letter[n++] = *p++;
    while (((unsigned char)*p & 0xC0) == 0x80 && n < 7);
    letter[n] = 0;
    int prev = text_set_size(g->msg_size);
    msg_rev++;
    g->msg_x += text_draw_line(g->msg_img, g->msg_x, 20 + g->msg_line * 16,
                               letter, g->msg_color);
    text_set_size(prev);
    g->msg_pos = (int)(p - g->vlines[index]);
}

/* One letter per tick (1/60 s), like MV. */
static void message_tick(game *g)
{
    if (!g->msg_active || g->msg_done)
        return;
    if (g->msg_pause > 0) {
        g->msg_pause--;
        return;
    }
    do
        message_letter(g);
    while (g->msg_fast && !g->msg_done && !g->msg_pause);
    if (g->msg_done)
        plat_log("msg: page typed");
}

void game_message_reveal(game *g)
{
    if (!g->msg_done)
        plat_log("msg: page completed");
    while (!g->msg_done)
        message_letter(g);
    g->msg_pause = 0;
}

/* Window_ChoiceList.updatePlacement: beside the message, or where the last one
 * of this map was. */
static void choice_rect(game *g, int *x, int *y, int *w, int *h)
{
    int prev = text_set_size(MSG_FONT), n = g->choice_count > 0 ? g->choice_count : 1;
    int most = 26;
    for (int i = 0; i < g->choice_count; i++) {
        char plain[128];
        int o = 0;
        for (const char *p = g->choices[i]; *p && o < 127; p++) {
            if (*p == '\\' && p[1]) {
                p++;
                if (p[1] == '[')
                    while (*p && *p != ']')
                        p++;
                if (!*p)
                    break;
                continue;
            }
            plain[o++] = *p;
        }
        plain[o] = 0;
        int tw = text_width(plain);
        most = tw > most ? tw : most;
    }
    text_set_size(prev);
    *w = most + 24 > g->width ? g->width : most + 24;
    *h = (n > CHOICE_ROWS ? CHOICE_ROWS : n) * 16 + 16;
    *x = g->choice_pos == 0 ? 0 : g->choice_pos == 1 ? (g->width - *w) / 2 : g->width - *w;
    *y = g->msg_y >= g->height / 2 ? g->msg_y - *h : g->msg_y + MSG_WIN_H;
    if (*y < 0)
        *y = 0;
}

static void build_choices(game *g)
{
    img_t *m = g->choice_img;
    int x, y, w, h, prev = text_set_size(MSG_FONT);
    choice_rect(g, &x, &y, &w, &h);
    window_clear(m);
    if (g->choice_bg == 0)
        window_plate(m, 0, 0, w, h, (unsigned)g->window_color);
    else if (g->choice_bg == 1)
        img_fill(m, 0, 0, w, h, 0x00000099);
    int top = g->choice_sel >= CHOICE_ROWS ? g->choice_sel - CHOICE_ROWS + 1 : 0;
    for (int i = top; i < g->choice_count && i < top + CHOICE_ROWS; i++) {
        int ry = 8 + (i - top) * 16;
        if (i == g->choice_sel)
            ui_cursor_row(m, 8, ry, w - 16, 16);
        draw_coded_line(m, 11, ry + 12, g->choices[i],
                        g->choice_off[i] ? 0xA0A0A0FF : 0xFFFFFFFF);
    }
    text_set_size(prev);
}

void game_show_message(game *g)
{
    g->msg_y = (g->height - MSG_WIN_H) * g->msg_pos_type / 2;
    g->msg_page = 0;
    wrap_message(g);
    build_message(g);
    g->choice_active = 0;
    g->choice_drawn = 0;
}

int game_message_more(game *g)
{
    return (g->msg_page + 1) * MSG_LINES < g->vline_count;
}

int game_message_advance(game *g)
{
    if ((g->msg_page + 1) * MSG_LINES < g->vline_count) {
        g->msg_page++;
        build_message(g);
        return 1;
    }
    return 0;
}

static int backdrop_only;               /* game_draw() stops before the windows */
static int tone_todo;                   /* present() still has to tone the scene */
static int light_in_view = 1;           /* 0: only the GE's page has the light */
static int tone_in_view = 1;            /* 0: only the framebuffer has the tone */
static int tone_rects;                  /* except in these (they are done) */
static int pics_todo;                   /* present() still has to add the pictures */
static int pics_in_view = 1;            /* 0: only the GE's page has them */
static plat_pic pics[PLAT_PICS];
static int pics_n, pics_bars;
static struct { int x0, y0, x1, y1; } tone_rect[12];

/* --- what pictures hide -----------------------------------------------------
 * The story pictures stand still for seconds and hide most of the screen.  While
 * screen_pictures_key() stays the same, their rows that show nothing of the scene
 * are kept: cover_y is the first of them, and all rows below are like it. */
#define COVER_BAND 34                   /* rows looked at per frame */
int keep_check;
static uint32_t *keep_px;
static unsigned cover_key, cover_serial;
static int cover_y, cover_at, cover_done;
static int cover_on = VIEW_H;           /* first kept row of this frame */
static int cover_left = VIEW_H;         /* the same of the last presented one */

uint32_t *game_keep_page(void)
{
    static int tried;
    if (gpu_off)
        return NULL;
    if (!tried) {
        tried = 1;
        keep_px = memalign(64, VIEW_W * (VIEW_H + KEEP_MORE) * 4);
        if (!keep_px)
            plat_log("keep: no memory");
    }
    cover_key = 0;
    cover_done = 0;
    return keep_px;
}

static unsigned cover_want(int black)
{
    unsigned k = screen_pictures_key();
    return !k ? 0 : black ? (k ^ 0x9E3779B9u) | 1 : k;
}

static int cover_ready(int black)
{
    return cover_done && cover_y < VIEW_H && cover_key == cover_want(black);
}

/* The pictures of rows y0..y1 over one colour; px: where row 0 would be. */
static void cover_draw(uint32_t *px, int y0, int y1, uint32_t back)
{
    img_t m = {VIEW_W, VIEW_H, 0, (unsigned char *)px};
    for (int i = y0 * VIEW_W; i < y1 * VIEW_W; i++)
        px[i] = back;
    screen_draw_pictures_in(&m, 0, y0, VIEW_W, y1);
}

/* Once per frame with large pictures.  A row that comes out the same over black
 * and over white hides the scene; a black scene needs no second look. */
static void cover_step(int black)
{
    unsigned key = cover_want(black);
    if (!key || key != cover_key) {
        if (game_keep_page()) {
            cover_key = key;
            cover_y = cover_at = VIEW_H;
            cover_serial++;
        }
        return;
    }
    if (cover_done) {
        static int at;
        static unsigned seen, bad;
        if (!keep_check || cover_y >= VIEW_H)
            return;
        at = at + 1 < VIEW_H ? at + 1 : 0;      /* test: one row per frame */
        at = at < cover_y ? cover_y : at;
        uint32_t *row = keep_px + VIEW_W * VIEW_H;
        cover_draw(row - at * VIEW_W, at, at + 1, black ? 0xFF000000u : 0xFF55AA33u);
        for (int x = 0; x < VIEW_W; x++)
            bad += ((row[x] ^ keep_px[at * VIEW_W + x]) & 0xFFFFFF) != 0;
        if (++seen % 300 == 0 || (bad && seen % 60 == 0))
            plat_log("keepcheck cover: from row %d, %u rows, %u pixels wrong", cover_y, seen, bad);
        return;
    }
    int y1 = cover_at, y0 = y1 > COVER_BAND ? y1 - COVER_BAND : 0, y = y1;
    uint32_t *two = keep_px + VIEW_W * VIEW_H - y0 * VIEW_W;
    cover_draw(keep_px, y0, y1, 0xFF000000u);
    if (!black)
        cover_draw(two, y0, y1, 0xFFFFFFFFu);
    for (; y > y0; y--) {
        int x = black ? VIEW_W : 0;
        const uint32_t *a = keep_px + (y - 1) * VIEW_W, *b = two + (y - 1) * VIEW_W;
        while (x < VIEW_W && !((a[x] ^ b[x]) & 0xFFFFFF))
            x++;
        if (x < VIEW_W)
            break;
    }
    cover_y = cover_at = y;
    cover_done = y > y0 || y == 0;
}

/* Call before drawing a window: tones the scene behind it, or only leaves it to
 * the window when that is opaque. */
static void light_rect(game *g, int x0, int y0, int x1, int y1);

/* The next stretch of row y from *x on that rectangles 0..n-1 leave free;
 * returns its end, or 0 when there is none before x1. */
static int free_span(int y, int *x, int x1, int n)
{
    while (*x < x1) {
        int end = x1, skip = 0;
        for (int i = 0; i < n; i++) {
            if (y < tone_rect[i].y0 || y >= tone_rect[i].y1 || tone_rect[i].x1 <= *x)
                continue;
            if (tone_rect[i].x0 <= *x)
                skip = tone_rect[i].x1;
            else if (tone_rect[i].x0 < end)
                end = tone_rect[i].x0;
        }
        if (!skip)
            return end;
        *x = skip;
    }
    return 0;
}

/* Kept rows into the view, without rectangles 0..n-1. */
static void cover_rect(game *g, int x0, int y0, int x1, int y1, int n)
{
    for (int y = y0; y < y1; y++)
        for (int x = x0, end; (end = free_span(y, &x, x1, n)) != 0; x = end)
            memcpy(g->view->px + ((size_t)y * VIEW_W + x) * 4, keep_px + y * VIEW_W + x,
                   (size_t)(end - x) * 4);
}

/* The message window: the GE's copy of msg_img, or msg_by_cpu()'s last result. */
static unsigned char msg_keep[VIEW_W * MSG_WIN_H * 4] __attribute__((aligned(64)));
static enum { MSG_NOTHING, MSG_BLENDED, MSG_WINDOW } msg_keep_is;
static int msg_late;                    /* present() has the GE draw it */
static int msg_left;                    /* only the GE's page has it */
static void msg_by_cpu(game *g);

/* Adds the three colour bytes of a and b, each up to 255. */
static inline uint32_t add_sat(uint32_t a, uint32_t b)
{
    uint32_t lo = (a & 0x7F7F7Fu) + (b & 0x7F7F7Fu), x = (a ^ b) & 0x808080u;
    uint32_t over = ((a & b) | (x & lo)) & 0x808080u;
    return (lo ^ x) | (over >> 7) * 255;
}

/* The CPU's pictures in one rectangle, without rectangles 0..n-1. */
static void pics_rect(game *g, int x0, int y0, int x1, int y1, int n)
{
    int alone = 1;
    for (int i = 0; i < n; i++)
        alone &= tone_rect[i].x0 >= x1 || tone_rect[i].x1 <= x0 ||
                 tone_rect[i].y0 >= y1 || tone_rect[i].y1 <= y0;
    if (alone) {
        screen_draw_pictures_in(g->view, x0, y0, x1, y1);
        return;
    }
    for (int y = y0; y < y1; y++)
        for (int x = x0, end; (end = free_span(y, &x, x1, n)) != 0; x = end)
            screen_draw_pictures_in(g->view, x, y, end, y + 1);
}

/* Tones rectangle i, without what it shares with the ones before it. */
static void tone_one(game *g, int i)
{
    int t[3], x1 = tone_rect[i].x1;
    const unsigned short *lut = screen_tone_lut();
    if (!lut)
        return;
    int plain = screen_tone_plain(t);
    uint32_t add = 0, sub = 0;
    for (int c = 0; c < 3; c++) {
        int a = t[c] > 255 ? 255 : t[c] < -255 ? -255 : t[c];
        if (a > 0)
            add |= (uint32_t)a << (8 * c);
        else
            sub |= (uint32_t)-a << (8 * c);
    }
    for (int y = tone_rect[i].y0; y < tone_rect[i].y1; y++) {
        uint32_t *row = (uint32_t *)(void *)g->view->px + (size_t)y * g->width;
        for (int x = tone_rect[i].x0, end; (end = free_span(y, &x, x1, i)) != 0;) {
            for (; x < end; x++) {
                uint32_t v = row[x];
                if (plain) {            /* exactly what the GE does around it */
                    if (add)
                        v = add_sat(v, add);
                    if (sub)
                        v = ~add_sat(~v, sub);
                    row[x] = v | 0xFF000000u;
                } else {
                    uint32_t c = lut[((v & 0xF80000u) >> 8) | ((v & 0xFC00u) >> 5) |
                                     ((v & 0xF8u) >> 3)];
                    row[x] = 0xFF000000u | (c & 0xF800u) << 8 | (c & 0x7E0u) << 5 |
                             (c & 0x1Fu) << 3;
                }
            }
        }
    }
}

static void toned_rect(game *g, int x, int y, int w, int h, int opaque)
{
    if (msg_late && y < g->msg_y + MSG_WIN_H && y + h > g->msg_y) {
        msg_late = 0;                   /* this lies over it */
        msg_by_cpu(g);
    }
    if ((!tone_todo && !light_todo && !fog_todo && !pics_todo && cover_on >= VIEW_H) ||
        tone_rects >= 12)
        return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > g->width) w = g->width - x;
    if (y + h > g->height) h = g->height - y;
    if (w <= 0 || h <= 0)
        return;
    int kept = cover_on <= y;
    if (!opaque && !kept)
        light_rect(g, x, y, x + w, y + h);
    int i = tone_rects++;
    tone_rect[i].x0 = x;
    tone_rect[i].y0 = y;
    tone_rect[i].x1 = x + w;
    tone_rect[i].y1 = y + h;
    if (!opaque && kept) {
        cover_rect(g, x, y, x + w, y + h, i);
        return;
    }
    if (!opaque && tone_todo)
        tone_one(g, i);
    if (!opaque && pics_todo)
        pics_rect(g, x, y, x + w, y + h, i);
}

void game_kept_rect(game *g, int x0, int y0, int x1, int y1)
{
    toned_rect(g, x0, y0, x1 - x0, y1 - y0, 1);
}

/* Something is about to be drawn on the lit scene, before its tone. */
void game_lit_rect(game *g, int x0, int y0, int x1, int y1)
{
    if (light_todo || fog_todo || tone_todo || cover_on < VIEW_H)
        toned_rect(g, x0, y0, x1 - x0, y1 - y0, 0);
}

static void convert_row(uint16_t *out, const uint32_t *sp, int n,
                        const unsigned short *lut)
{
    int x = 0;
    if (lut && n > 0 && ((uintptr_t)out & 2)) {
        uint32_t p = sp[x];
        out[x++] = lut[((p & 0xF80000u) >> 8) | ((p & 0xFC00u) >> 5) |
                       ((p & 0xF8u) >> 3)];
    }
    for (; lut && x + 1 < n; x += 2) {      /* two pixels per store */
        uint32_t p = sp[x], q = sp[x + 1];
        uint32_t a = lut[((p & 0xF80000u) >> 8) | ((p & 0xFC00u) >> 5) |
                         ((p & 0xF8u) >> 3)];
        uint32_t b = lut[((q & 0xF80000u) >> 8) | ((q & 0xFC00u) >> 5) |
                         ((q & 0xF8u) >> 3)];
        *(uint32_t *)(void *)(out + x) = a | b << 16;
    }
    for (; x < n; x++) {
        uint32_t p = sp[x];
        uint32_t c = ((p & 0xF80000u) >> 8) | ((p & 0xFC00u) >> 5) |
                     ((p & 0xF8u) >> 3);
        out[x] = lut ? lut[c] : (uint16_t)c;
    }
}

static void present_toned(game *g, uint16_t *dst, int stride,
                          const unsigned short *lut)
{
    for (int y = 0; y < g->height; y++) {
        const uint32_t *sp = (const uint32_t *)(const void *)
            (g->view->px + (size_t)y * g->width * 4);
        uint16_t *out = dst + (size_t)y * stride;
        int x = 0;
        while (x < g->width) {
            int end = g->width, stop = 0;   /* stop = end of a done window */
            for (int i = 0; i < tone_rects; i++) {
                if (y < tone_rect[i].y0 || y >= tone_rect[i].y1 ||
                    tone_rect[i].x1 <= x)
                    continue;
                if (tone_rect[i].x0 <= x)
                    stop = tone_rect[i].x1;
                else if (tone_rect[i].x0 < end)
                    end = tone_rect[i].x0;
            }
            if (stop)
                end = stop;
            convert_row(out + x, sp + x, end - x, stop ? NULL : lut);
            x = end;
        }
    }
}

/* map = 0: title, game over, loading, menus: the tone is not for them. */
/* The tone colours the map but not the pictures (Spriteset_Base puts them
 * beside the base sprite), so it is applied before they are drawn. */
static int tone_done;

static void draw_pictures(game *g)
{
    tone_done = 0;
    pictures_late = 0;
    if (!screen_has_pictures())
        return;
    if (gpu_light_ok(g)) {      /* see draw_windows in game_draw() */
        pictures_late = 1;
        return;
    }
    screen_apply_tone(g->view->px, g->width * g->height);
    tone_done = 1;
    screen_draw_pictures(g->view);
}

/* --- parallax and fog ------------------------------------------------------
 * Both belong to the original's 816x624 screen, of which this one shows a
 * part: orig_view() gives the original's scroll position and where our view
 * starts inside its screen, in original pixels. */

static img_t *g_par;
static uint32_t *par_px;                    /* tiles over the parallax, kept */
static int par_kept;                        /* 0 no, 1 drawn once, 2 in par_px */
static char g_par_name[MV_NAME_MAX];
static unsigned char *g_fog_px;             /* 256x256 grey, 2 px per texel */

static void orig_view(const game *g, int *dx, int *dy, int *vx, int *vy)
{
    int ex = g->map.width * 48 - 816, ey = g->map.height * 48 - 624;
    int x = g->px * 3 / 2 + 24 - 408, y = g->py * 3 / 2 + 24 - 312;
    *dx = ex < 0 ? ex / 2 : x < 0 ? 0 : x > ex ? ex : x;
    *dy = ey < 0 ? ey / 2 : y < 0 ? 0 : y > ey ? ey : y;
    *vx = g->camx * 3 / 2 - *dx;
    *vy = g->camy * 3 / 2 - *dy;
}

/* Before the tile cache is used: loads the picture of this map. */
static void parallax_prepare(game *g)
{
    if (strcmp(g_par_name, g->map.parallax) != 0) {
        char path[512];
        img_free(g_par);
        g_par = NULL;
        par_kept = 0;
        free(par_px);
        par_px = NULL;
        snprintf(g_par_name, sizeof(g_par_name), "%s", g->map.parallax);
        if (g_par_name[0]) {
            snprintf(path, sizeof(path), "%s/img/parallaxes/%s.png", g->game_dir,
                     g_par_name);
            if (img_load_png(&g_par, path) < 0) {
                g_par = NULL;
                plat_log("parallax: cannot load %s", path);
            } else {
                plat_log("parallax: %s %dx%d", g_par_name, g_par->w, g_par->h);
            }
        }
    }
    if (mv_tile_holes != (g_par != NULL)) {
        mv_tile_holes = g_par != NULL;
        g_tile_valid = 0;
    }
}

/* Copies the tiles over the parallax; ox, oy: the view inside the cache. */
static void parallax_blit(game *g, int ox, int oy)
{
    int dx, dy, vx, vy, w = g_par->w, h = g_par->h;
    orig_view(g, &dx, &dy, &vx, &vy);
    vx = ((vx * 2 / 3) % w + w) % w;
    vy = ((vy * 2 / 3) % h + h) % h;
    for (int y = 0; y < VIEW_H; y++) {
        const uint32_t *t = (const uint32_t *)(const void *)g_tile_px +
                            (size_t)(y + oy) * TILE_CACHE_W + ox;
        const uint32_t *row = (const uint32_t *)(const void *)g_par->px +
                              (size_t)((vy + y) % h) * w;
        uint32_t *d = (uint32_t *)(void *)g->view->px + (size_t)y * VIEW_W;
        int x = 0, stop = w - vx < VIEW_W ? w - vx : VIEW_W;
        for (row += vx; x < VIEW_W; row -= w, stop = VIEW_W)
            for (; x < stop; x++) {
                uint32_t s = t[x];
                unsigned a = s >> 24;
                if (a != 255) {
                    uint32_t p = row[x];
                    if (!a) {
                        s = p;
                    } else {
                        uint32_t rb = (s & 0xFF00FF) * a + (p & 0xFF00FF) * (255 - a);
                        uint32_t gg = (s & 0xFF00) * a + (p & 0xFF00) * (255 - a);
                        s = 0xFF000000u | (rb >> 8 & 0xFF00FF) | (gg >> 8 & 0xFF00);
                    }
                }
                d[x] = s;
            }
    }
}

/* The same, kept while nothing moves; 1: the GE is copying it. */
static int parallax_draw(game *g, int ox, int oy)
{
    static int last[4];
    static unsigned rev;
    int dx, dy, now[4] = {g->camx, g->camy, 0, 0};
    orig_view(g, &dx, &dy, &now[2], &now[3]);
    if (gpu_off || rev != g_tile_rev || memcmp(last, now, sizeof(now)) != 0)
        par_kept = 0;
    memcpy(last, now, sizeof(now));
    rev = g_tile_rev;
    if (par_kept == 2 && keep_check) {
        static unsigned seen, bad;
        parallax_blit(g, ox, oy);
        bad += memcmp(par_px, g->view->px, VIEW_W * VIEW_H * 4) != 0;
        if (++seen % 300 == 0 || (bad && seen % 60 == 0))
            plat_log("keepcheck parallax: %u frames, %u wrong", seen, bad);
        return 0;
    }
    if (par_kept == 2) {
        plat_gpu_copy(g->view->px, VIEW_W, VIEW_H, par_px, VIEW_W, 0, 0);
        return 1;
    }
    parallax_blit(g, ox, oy);
    if (par_kept == 1 && !par_px)
        par_px = memalign(64, VIEW_W * VIEW_H * 4);
    if (par_kept == 1 && par_px) {
        memcpy(par_px, g->view->px, VIEW_W * VIEW_H * 4);
        par_kept = 2;
    } else {
        par_kept = !gpu_off;
    }
    return 0;
}

/* VE_FogAndOverlay: the layers are added over the scene.  They are summed on
 * a 4x4 grid and interpolated.  A battle shows 816x624 as 356x272 at x 62. */
/* Fills g_fog; 0 = this scene has no fog. */
static int fog_grid(game *g, int battle)
{
    static int key[7];
    const mv_map *m = &g->map;
    int dx, dy, vx, vy, size = 0;
    if (!m->fog_n || (battle && !m->fog_battle))
        return 0;
    if (!g_fog_px) {
        char path[512];
        void *data = NULL;
        snprintf(path, sizeof(path), "%s/data/fog.raw", g->game_dir);
        if (plat_read_file(path, &data, &size) < 0 || size < 65536) {
            plat_log("fog: cannot read %s", path);
            free(data);
            g->map.fog_n = 0;
            return 0;
        }
        g_fog_px = data;
    }
    orig_view(g, &dx, &dy, &vx, &vy);
    int step = battle ? 2349 : 1536;        /* 4 pixels here, x 256 */
    if (battle) {
        vx = -142;
        vy = 0;
    }
    int now[7] = {g->map_id, dx, dy, vx, vy, battle, 1};
    if (memcmp(key, now, sizeof(key)) != 0) {
        static unsigned short sum[VIEW_W / 4 + 1];
        memcpy(key, now, sizeof(key));
        for (int y = 0; y <= VIEW_H / 4; y++) {
            memset(sum, 0, sizeof(sum));
            for (int i = 0; i < m->fog_n; i++) {
                int zoom = m->fog_zoom[i] > 0 ? m->fog_zoom[i] : 100;
                int op = m->fog_opacity[i];
                int du = step * 100 / zoom;
                int u = vx * 256 * 100 / zoom + dx * 128;
                int v = (vy * 256 + y * step) / zoom * 100 + dy * 128;
                const unsigned char *row = g_fog_px + ((v >> 9) & 255) * 256;
                for (int x = 0; x <= VIEW_W / 4; x++, u += du)
                    sum[x] += (unsigned short)(row[(u >> 9) & 255] * op >> 4);
            }
            for (int x = 0; x <= VIEW_W / 4; x++) {
                int s = sum[x] >> 4;
                g_fog[y][x] = (unsigned char)(s > 255 ? 255 : s);
            }
        }
    }
    return 1;
}

/* Adds the grey q (three equal bytes) to a pixel, each channel up to 255. */
static inline uint32_t add_grey(uint32_t c, uint32_t q)
{
    uint32_t t = c + q;
    if (((c & q) | ((c | q) & ~t)) & 0x808080u) {
        uint32_t rb = (c & 0xFF00FF) + (q & 0xFF00FF);
        uint32_t gg = (c & 0xFF00) + (q & 0xFF00);
        uint32_t o = rb & 0x1000100, e = gg & 0x10000;
        rb |= o - (o >> 8);
        gg |= e - (e >> 8);
        t = 0xFF000000u | (rb & 0xFF00FF) | (gg & 0xFF00);
    }
    return t;
}

static void fog_cpu(game *g, int x0, int y0, int x1, int y1)
{
    for (int y = y0; y < y1; y++) {
        const unsigned char *a = g_fog[y / 4], *b = g_fog[y / 4 + 1];
        int k = y & 3;
        uint32_t *d = (uint32_t *)(void *)g->view->px + (size_t)y * VIEW_W + x0;
        unsigned l = a[x0 / 4] * (4 - k) + b[x0 / 4] * k;
        for (int x = x0 / 4 + 1; x <= x1 / 4; x++, d += 4) {
            unsigned n = a[x] * (4 - k) + b[x] * k;
            uint32_t q = ((l * 3 + n) >> 4) * 0x10101u;
            uint32_t p = ((l + n * 3) >> 4) * 0x10101u;
            l = n;
            d[0] = add_grey(d[0], q);
            d[1] = add_grey(d[1], q);
            d[2] = add_grey(d[2], p);
            d[3] = add_grey(d[3], p);
        }
    }
}

static void draw_fog(game *g, int battle)
{
    if (!fog_grid(g, battle))
        return;
    if (gpu_light_ok(g))
        fog_todo = 1;
    else
        fog_cpu(g, 0, 0, VIEW_W, VIEW_H);
}

/* May the GE add fog and light?  Only when nothing but windows is drawn after
 * them; windows call toned_rect() first. */
static int cpu_light_why;               /* bits, for the log: what kept the light on the CPU */

/* Small pictures are drawn like windows, over the lit scene, on the map only. */
static int pictures_need_cpu(void)
{
    int x0, y0, x1, y1;
    if (!screen_has_pictures())
        return 0;
    return battle_active() ||
           (!screen_small_pictures(VIEW_W, VIEW_H, &x0, &y0, &x1, &y1) &&
            screen_gpu_pictures(pics, PLAT_PICS, &pics_bars) < 0);
}

static int gpu_light_ok(game *g)
{
    int tone[3], r, gg, b, a, dim = 0;
    if (gpu_off || backdrop_only)
        return 0;
    screen_flash_rgba(&r, &gg, &b, &a);
    screen_weather_dim_table(&dim);
    int why = (g->fade_alpha > 0) | (g->enc_effect > 0) << 1 |
              (g->timer_on || g->credits_n) << 3 |
              pictures_need_cpu() << 5 | !!screen_has_weather() << 6 |
              !!screen_shake_x() << 7 | !screen_tone_plain(tone) << 8 |
              (a > 0) << 9 | !!dim << 10;
    cpu_light_why |= why;
    return !why;
}

/* The CPU's version for one rectangle, without the parts that are done. */
static void light_rect(game *g, int x0, int y0, int x1, int y1)
{
    if (!light_todo && !fog_todo)
        return;
    for (int y = y0; y < y1; y++) {
        uint32_t *row = (uint32_t *)(void *)g->view->px + (size_t)y * VIEW_W;
        for (int x = x0, end; (end = free_span(y, &x, x1, tone_rects)) != 0;) {
            uint32_t l[3], r[3];        /* pixels of the outer blocks to keep */
            int a = x & ~3, b = (end + 3) & ~3;
            for (int i = 0; i < x - a; i++)
                l[i] = row[a + i];
            for (int i = 0; i < b - end; i++)
                r[i] = row[end + i];
            if (light_todo)
                light_cpu(g, fog_todo, a, y, b, y + 1);
            else
                fog_cpu(g, a, y, b, y + 1);
            for (int i = 0; i < x - a; i++)
                row[a + i] = l[i];
            for (int i = 0; i < b - end; i++)
                row[end + i] = r[i];
            x = end;
        }
    }
}

int game_scene_plain(game *g)
{
    return !fog_todo && !light_todo && gpu_light_ok(g);
}

static void compose_screen(game *g, int map)
{
    img_t *v = g->view;
    int n = g->width * g->height;

    /* Called before the message/menu windows are blitted (see game_draw), so
     * the screen tone/flash/fade affect only the scene; MV windows sit above
     * the tone layer and stay readable during the intro's black tint. */
    int fr = 0, fg = 0, fb = 255, fa = 0;
    int dim = 0;
    screen_flash_rgba(&fr, &fg, &fb, &fa);
    screen_weather_dim_table(&dim);
    tone_todo = 0;
    if (map && !tone_done) {
        /* Usually the tone waits for present(), which applies it while it
         * converts the pixels; toned_rect() handles what is under windows. */
        if (fa > 0 || g->fade_alpha > 0 || dim || screen_shake_x() ||
            backdrop_only)
            screen_apply_tone(v->px, n);
        else
            tone_todo = 1;
    }
    tone_done = 0;
    if (!light_todo && !fog_todo)
        tone_rects = 0;
    else if (tone_todo)                 /* under animations, already lit */
        for (int i = 0; i < tone_rects; i++)
            tone_one(g, i);

    if (fa > 0) {
        for (int i = 0; i < n; i++) {
            unsigned char *d = v->px + i * 4;
            d[0] = (unsigned char)((fr * fa + d[0] * (255 - fa)) / 255);
            d[1] = (unsigned char)((fg * fa + d[1] * (255 - fa)) / 255);
            d[2] = (unsigned char)((fb * fa + d[2] * (255 - fa)) / 255);
        }
    }

    if (g->fade_alpha > 0 && !g->menu_active && !g->shop_active) {
        unsigned k = (unsigned)(255 - g->fade_alpha);
        for (int i = 0; i < n; i++) {
            unsigned char *p = v->px + (size_t)i * 4;
            p[0] = (unsigned char)(p[0] * k / 255);
            p[1] = (unsigned char)(p[1] * k / 255);
            p[2] = (unsigned char)(p[2] * k / 255);
        }
    }
}

static void draw_fps(game *g)
{
    img_t *m = g->fps_img;
    if (!m)
        return;
    g->fps_frames++;
    uint32_t now = plat_wall_ms();
    uint32_t dt = now - g->fps_last;
    if (dt >= 1000) {
        int fps = (int)((unsigned long long)g->fps_frames * 1000ull / dt);
        g->fps_frames = 0;
        g->fps_last = now;
        if (fps < 0)
            fps = 0;
        if (fps > 999)
            fps = 999;
        if (fps != g->fps_value) {
            g->fps_value = fps;
            img_fill(m, 0, 0, m->w, m->h, 0x000000FF);
            char s[48];
            int ms = fps > 0 ? 1000 / fps : 0;
            snprintf(s, sizeof(s), "%d fps  %d ms", fps, ms);
            unsigned col = fps >= 20 ? 0x60FF60FF :
                           (fps >= 15 ? 0xFFFF60FF : 0xFF6060FF);
            text_draw_line(m, 5, text_line_height() - 4, s, col);
        }
    }
    if (g->show_fps && g->fps_value >= 0) {
        toned_rect(g, g->view->w - m->w - 4, clock_shown(g) ? CLOCK_H + 4 : 4,
                   m->w, m->h, 1);
        img_blit(g->view, m, 0, 0, m->w, m->h, g->view->w - m->w - 4,
                 clock_shown(g) ? CLOCK_H + 4 : 4);
    }
}

static int zoom_src(int out, int center, float inv)
{
    float d = (out - center) * inv;
    int i = (int)d;
    if (d < 0 && d != (float)i)
        i--;   /* floor, so the inverse zoom stays symmetric */
    return center + i;
}

/* Scene_Map's default encounter transition: the map is magnified about the
 * player (MV's zoom curve) while the characters and window layer are hidden. */
static void encounter_apply_zoom(game *g)
{
    if (g->enc_effect <= 0)
        return;
    int n = 60 - g->enc_effect;
    if (n < 2)
        return;
    float p = (float)n / 60.0f;
    float q = ((p - 1.0f) * 20.0f * p + 5.0f) * p + 1.0f;
    if (q <= 1.001f)
        return;
    int w = g->width, h = g->height;
    if (w <= 0 || h <= 0 || (size_t)w * h * 4 > sizeof(g_scene_px))
        return;
    memcpy(g_scene_px, g->view->px, (size_t)w * h * 4);
    int zx = g->px - g->camx + MV_TILE / 2;
    int zy = g->py - g->camy + MV_TILE - 9;   /* MV: screenY - 24 */
    float inv = 1.0f / q;
    int xmap[VIEW_W], ymap[VIEW_H];
    if (w > VIEW_W)
        w = VIEW_W;
    if (h > VIEW_H)
        h = VIEW_H;
    for (int x = 0; x < w; x++)
        xmap[x] = zoom_src(x, zx, inv);
    for (int y = 0; y < h; y++)
        ymap[y] = zoom_src(y, zy, inv);
    for (int y = 0; y < h; y++) {
        int sy = ymap[y];
        unsigned char *dst = g->view->px + (size_t)y * w * 4;
        if (sy < 0 || sy >= h) {
            memset(dst, 0, (size_t)w * 4);
            for (int x = 0; x < w; x++)
                dst[x * 4 + 3] = 255;
            continue;
        }
        const unsigned char *src = g_scene_px + (size_t)sy * w * 4;
        for (int x = 0; x < w; x++) {
            int sx = xmap[x];
            unsigned char *d = dst + (size_t)x * 4;
            if (sx < 0 || sx >= w) {
                d[0] = d[1] = d[2] = 0;
                d[3] = 255;
                continue;
            }
            const unsigned char *s = src + (size_t)sx * 4;
            d[0] = s[0];
            d[1] = s[1];
            d[2] = s[2];
            d[3] = 255;
        }
    }
}

static void present(game *g)
{
    img_t *v = g->view;
    int shake = screen_shake_x();
    int dim = 0;
    const unsigned char *dt = screen_weather_dim_table(&dim);
    if (battle_active() || g->menu_active || g->shop_active)
        dim = 0;   /* weather belongs to the map scene only */

    if (!g->composed)
        compose_screen(g, 0);
    g->composed = 0;

    int tone[3];
    if (!gpu_off && shake == 0 && dim == 0 && (screen_tone_plain(tone) || !tone_todo)) {
        static plat_scene s;
        s.px = v->px;
        s.light = light_todo ? g_light_tex : NULL;
        s.fog = fog_todo ? g_fog_tex : NULL;
        if (fog_todo)
            for (int y = 0; y <= VIEW_H / 4; y++)
                for (int x = 0; x <= VIEW_W / 4; x++)
                    g_fog_tex[y * 128 + x] = 0xFF000000u | g_fog[y][x] * 0x10101u;
        for (int c = 0; c < 3; c++)
            s.tone[c] = tone_todo ? tone[c] : 0;
        s.pics = pics_todo ? pics_n : 0;
        s.pic = pics;
        s.bars = pics_todo ? pics_bars : 0;
        pics_in_view = !pics_todo;
        pics_todo = 0;
        s.cover = cover_on < VIEW_H ? keep_px : NULL;
        s.cover_y = cover_left = cover_on;
        cover_on = VIEW_H;
        static plat_pic window = {msg_keep, VIEW_W, MSG_WIN_H, VIEW_W, 0, 0, VIEW_W, 0,
                                  0, 0, 1, 1, 255};
        window.y0 = (short)g->msg_y;
        window.y1 = (short)(g->msg_y + MSG_WIN_H);
        s.window = msg_late ? &window : NULL;
        msg_left = msg_late;
        msg_late = 0;
        s.rects = tone_rects;
        for (int i = 0; i < tone_rects; i++) {
            s.rect[i].x0 = (short)tone_rect[i].x0;
            s.rect[i].y0 = (short)tone_rect[i].y0;
            s.rect[i].x1 = (short)tone_rect[i].x1;
            s.rect[i].y1 = (short)tone_rect[i].y1;
        }
        tone_in_view = !tone_todo;
        tone_todo = 0;
        light_in_view = !light_todo && !fog_todo;
        plat_gpu_present(&s);
        return;
    }
    if (msg_late) {                     /* not on this path's terms */
        msg_late = 0;
        msg_by_cpu(g);
    }
    if (cover_on <= 0)
        cover_rect(g, 0, 0, g->width, g->height, tone_rects);
    cover_on = VIEW_H;
    if (pics_todo)
        toned_rect(g, 0, 0, g->width, g->height, 0);
    pics_todo = 0;
    light_rect(g, 0, 0, g->width, g->height);
    light_todo = fog_todo = 0;
    light_in_view = 1;
    int stride = 0;
    uint16_t *dst = plat_begin_frame(&stride);
    int w = g->width, h = g->height;
    const unsigned short *lut = tone_todo ? screen_tone_lut() : NULL;
    tone_todo = 0;
    tone_in_view = lut == NULL;
    if (lut) {
        present_toned(g, dst, stride, lut);
    } else if (shake == 0 && dim == 0) {
        /* Fast RGBA8888 -> RGB565: 32-bit loads, two pixels per 32-bit store.
         * The old byte-at-a-time loop took ~6 ms/frame on the PSP CPU. */
        for (int y = 0; y < h; y++) {
            const uint32_t *sp = (const uint32_t *)(const void *)
                (v->px + (size_t)y * w * 4);
            uint16_t *out = dst + (size_t)y * stride;
            int x = 0;
            for (; x + 3 < w; x += 4) {
                uint32_t a = sp[x], b = sp[x + 1];
                uint32_t c = sp[x + 2], d = sp[x + 3];
                /* Framebuffer is little-endian BGR565: blue in bits 11-15,
                 * green 5-10, red 0-4. */
                uint32_t ca = ((a & 0xF80000u) >> 8) | ((a & 0xFC00u) >> 5) |
                              ((a & 0xF8u) >> 3);
                uint32_t cb = ((b & 0xF80000u) >> 8) | ((b & 0xFC00u) >> 5) |
                              ((b & 0xF8u) >> 3);
                uint32_t cc = ((c & 0xF80000u) >> 8) | ((c & 0xFC00u) >> 5) |
                              ((c & 0xF8u) >> 3);
                uint32_t cd = ((d & 0xF80000u) >> 8) | ((d & 0xFC00u) >> 5) |
                              ((d & 0xF8u) >> 3);
                uint32_t p0 = ca | (cb << 16);
                uint32_t p1 = cc | (cd << 16);
                memcpy(out + x, &p0, 4);
                memcpy(out + x + 2, &p1, 4);
            }
            for (; x + 1 < w; x += 2) {
                uint32_t a = sp[x], b = sp[x + 1];
                uint32_t ca = ((a & 0xF80000u) >> 8) | ((a & 0xFC00u) >> 5) |
                              ((a & 0xF8u) >> 3);
                uint32_t cb = ((b & 0xF80000u) >> 8) | ((b & 0xFC00u) >> 5) |
                              ((b & 0xF8u) >> 3);
                uint32_t pair = ca | (cb << 16);
                memcpy(out + x, &pair, 4);
            }
            if (x < w) {
                uint32_t a = sp[x];
                out[x] = (uint16_t)(((a & 0xF80000u) >> 8) |
                                    ((a & 0xFC00u) >> 5) |
                                    ((a & 0xF8u) >> 3));
            }
        }
    } else if (shake == 0) {
        static uint32_t dr[256], dg[256], db[256];
        static int dim_last = -1;
        if (dim != dim_last) {
            for (int i = 0; i < 256; i++) {
                unsigned d = dt[i];
                dr[i] = d >> 3;            /* red: bits 0-4 */
                dg[i] = (d >> 2) << 5;     /* green: bits 5-10 */
                db[i] = (d >> 3) << 11;    /* blue: bits 11-15 */
            }
            dim_last = dim;
        }
        int m_on = 0, my0 = 0, my1 = 0, mx0 = 0, mx1 = 0;
        if (g->msg_active) {
            my0 = g->msg_y;
            my1 = my0 + MSG_WIN_H;
            mx0 = 0;
            mx1 = w;
            m_on = 1;
        } else if (g->choice_active) {
            choice_rect(g, &mx0, &my0, &mx1, &my1);
            mx1 += mx0;
            my1 += my0;
            m_on = 1;
        } else if ((g->name_active || g->number_active) && g->msg_img) {
            my0 = h - g->msg_img->h - 8;
            my1 = my0 + g->msg_img->h;
            mx0 = 0;
            mx1 = g->msg_img->w;
            m_on = 1;
        }
        for (int y = 0; y < h; y++) {
            const uint32_t *sp = (const uint32_t *)(const void *)
                (v->px + (size_t)y * w * 4);
            uint16_t *out = dst + (size_t)y * stride;
            int m_row = m_on && y >= my0 && y < my1;
            for (int x = 0; x < w; x++) {
                uint32_t p = sp[x];
                uint32_t r = p & 0xFF, gg = (p >> 8) & 0xFF, b = (p >> 16) & 0xFF;
                uint32_t c;
                if (m_row && x >= mx0 && x < mx1)
                    c = ((b >> 3) << 11) | ((gg >> 2) << 5) | (r >> 3);
                else
                    c = dr[r] | dg[gg] | db[b];
                out[x] = (uint16_t)c;
            }
        }
    } else {
        for (int y = 0; y < h; y++) {
            const unsigned char *row = v->px + (size_t)y * w * 4;
            uint16_t *out = dst + (size_t)y * stride;
            for (int x = 0; x < w; x++) {
                int sx = x - shake;
                if (sx < 0 || sx >= w) {
                    out[x] = 0;
                    continue;
                }
                const unsigned char *p = row + sx * 4;
                unsigned r = p[0], gg = p[1], b = p[2];
                if (dim > 0) {
                    r = dt[r];
                    gg = dt[gg];
                    b = dt[b];
                }
                out[x] = (uint16_t)(((b >> 3) << 11) | ((gg >> 2) << 5) |
                                    (r >> 3));
            }
        }
    }
    plat_end_frame();
}

static void gameover_draw(game *g)
{
    static int tried;
    if (g->gameover_timer > 40)
        tried = 0;                              /* a new game over */
    if (!over_img && !tried) {
        char path[512];
        img_t *big = NULL;
        tried = 1;
        snprintf(path, sizeof(path), "%s/img/system/GameOver.png", g->game_dir);
        if (img_load_png(&big, path) == 0 && big) {
            int w = big->w * 272 / 624, h = 272;
            for (int y = 0; y < h; y++)         /* in place: never overtakes */
                for (int x = 0; x < w; x++) {
                    int x0 = x * big->w / w, x1 = (x + 1) * big->w / w;
                    int y0 = y * big->h / h, y1 = (y + 1) * big->h / h;
                    int sum[3] = {0, 0, 0}, n = 0;
                    for (int v = y0; v < y1; v++)
                        for (int u = x0; u < x1; u++, n++)
                            for (int c = 0; c < 3; c++)
                                sum[c] += big->px[((size_t)v * big->w + u) * 4 + c];
                    unsigned char *d = big->px + ((size_t)y * w + x) * 4;
                    for (int c = 0; c < 3; c++)
                        d[c] = (unsigned char)(n ? sum[c] / n : 0);
                    d[3] = 255;
                }
            big->w = w;
            big->h = h;
            over_img = big;
        }
    }
    if (over_img)
        img_blit(g->view, over_img, 0, 0, over_img->w, over_img->h,
                 (g->width - over_img->w) / 2, 0);
    if (g->gameover_timer > 0)                  /* slow fade in: 48 frames */
        img_fill(g->view, 0, 0, g->width, g->height,
                 (unsigned)(g->gameover_timer * 255 / 48));
}

/* Where the time of a frame goes; one log line per 300 frames of map or battle. */
enum { P_TILES, P_CHARS, P_UPPER, P_LIGHT, P_EFFECTS, P_WINDOWS, P_OUTPUT, P_N };
static unsigned perf_us[P_N], perf_t, perf_n, perf_gpu, perf_upd, perf_t0, perf_ge0, perf_vb0;

static void perf_mark(int stage)
{
    unsigned t = plat_time_us();
    perf_us[stage] += t - perf_t;
    perf_t = t;
}

void game_perf_update(unsigned us)
{
    perf_upd += us;
}

static void perf_frame(game *g)
{
    static int map = -1;
    int now = battle_active() ? -g->map_id : g->map_id;
    if (g->title_active || g->menu_active || g->shop_active || g->gameover_active)
        now = 0;
    if (now != map || perf_n >= 300) {
        if (map && perf_n >= 60) {
            unsigned el = plat_time_us() - perf_t0 - perf_load_us, n = perf_n;
            perf_upd -= perf_load_us < perf_upd ? perf_load_us : perf_upd;
            plat_log("perf: %s %d, %u frames, %u.%u fps, us: update %u tiles %u chars %u upper %u"
                     " light %u effects %u windows %u output %u, wait ge %u vblank %u, light on ge %u, why not %x",
                     map < 0 ? "battle, map" : "map", abs(map), n, n * 1000000u / el,
                     (unsigned)(n * 10000000ull / el % 10), perf_upd / n, perf_us[P_TILES] / n,
                     perf_us[P_CHARS] / n, perf_us[P_UPPER] / n, perf_us[P_LIGHT] / n,
                     perf_us[P_EFFECTS] / n, perf_us[P_WINDOWS] / n, perf_us[P_OUTPUT] / n,
                     (plat_ge_us() - perf_ge0) / n, (plat_vblank_us() - perf_vb0) / n, perf_gpu,
                     cpu_light_why);
        }
        map = now;
        memset(perf_us, 0, sizeof(perf_us));
        perf_n = perf_gpu = perf_upd = 0;
        perf_load_us = 0;
        cpu_light_why = 0;
        perf_t0 = plat_time_us();
        perf_ge0 = plat_ge_us();
        perf_vb0 = plat_vblank_us();
    }
    perf_n++;
}

/* Copying the ground: the CPU or the GE, whichever keeps the CPU busy for less
 * time.  The first 64 frames try both in turn. */
static unsigned ground_us[2], ground_n;

static int ground_by_ge(void)
{
    return ground_n < 64 ? (int)(ground_n & 1) : ground_us[1] < ground_us[0];
}

static void ground_time(int ge, unsigned us)
{
    if (ground_n >= 64)
        return;
    if (ground_n >= 4)                  /* the very first ones set things up */
        ground_us[ge] += us;
    if (++ground_n == 64)
        plat_log("ground copy: cpu %u us, ge %u us", ground_us[0] / 30, ground_us[1] / 30);
}

/* The message window into the view. */
static void msg_by_cpu(game *g)
{
    /* The blended window is reused for four frames: what moves behind it
     * is hardly visible, and the blend is the dearest part at night. */
    static int keep_serial = -1, keep_x, keep_y, keep_frame;
    img_t *v = g->view;
    int box_y = g->msg_y, plain = g->fade_alpha > 0 || !tone_todo;
    unsigned char *box = v->px + (size_t)box_y * v->w * 4;
    if (!plain && msg_keep_is == MSG_BLENDED && keep_serial == msg_serial &&
        keep_x == g->camx && keep_y == g->camy &&
        (unsigned)(g->frame - keep_frame) < (g->msg_done ? 4u : 2u)) {
        toned_rect(g, 0, box_y, g->width, MSG_WIN_H, 1);
        memcpy(box, msg_keep, sizeof(msg_keep));
        return;
    }
    toned_rect(g, 0, box_y, g->width, MSG_WIN_H, 0);
    blit_window(g, v, g->msg_img, g->width, MSG_WIN_H, 0, box_y);
    memcpy(msg_keep, box, sizeof(msg_keep));
    msg_keep_is = plain ? MSG_NOTHING : MSG_BLENDED;
    keep_serial = msg_serial;
    keep_x = g->camx;
    keep_y = g->camy;
    keep_frame = g->frame;
}

/* Or the GE lays it over its frame, which costs the CPU nothing; 0: it cannot. */
static int msg_by_ge(game *g)
{
    static unsigned rev;
    int y = g->msg_y;
    if (!gpu_light_ok(g) || g->msg_img->w != VIEW_W || y < 0 || y + MSG_WIN_H > VIEW_H)
        return 0;
    for (int i = 0; i < tone_rects; i++)        /* those are drawn later */
        if (tone_rect[i].y0 < y + MSG_WIN_H && tone_rect[i].y1 > y)
            return 0;
    if (msg_keep_is != MSG_WINDOW || rev != msg_rev)    /* letters come while it draws */
        memcpy(msg_keep, g->msg_img->px, sizeof(msg_keep));
    msg_keep_is = MSG_WINDOW;
    rev = msg_rev;
    msg_late = 1;
    return 1;
}

void game_draw(game *g)
{
    img_t *v = g->view;
    plat_gpu_wait();
    if (!backdrop_only)
        perf_frame(g);
    perf_t = plat_time_us();
    light_todo = fog_todo = tone_todo = tone_rects = pics_todo = 0;
    light_in_view = pics_in_view = 1;
    cover_on = cover_left = VIEW_H;
    msg_late = msg_left = 0;
    mv_cache_tick();
    if (g->title_active) {
        title_draw(g);
        draw_fps(g);
        present(g);
        return;
    }
    if (g->gameover_active) {
        img_fill(g->view, 0, 0, g->width, g->height, 0x000000FF);
        gameover_draw(g);
        draw_fps(g);
        present(g);
        return;
    }
    if (battle_active()) {
        battle_draw(g);
        perf_mark(P_TILES);
        draw_fog(g, 1);
        perf_mark(P_LIGHT);
        perf_gpu += (unsigned)fog_todo;
        tone_done = 0;
        if (!gpu_light_ok(g)) {         /* else the GE tones it too */
            screen_apply_tone(g->view->px, g->width * g->height);
            screen_draw_pictures(g->view);
            tone_done = 1;
        }
        compose_screen(g, 1);
        g->composed = 1;
        perf_mark(P_CHARS);             /* tone and pictures */
        battle_draw_ui(g);
        perf_mark(P_UPPER);             /* its windows */
        goto draw_windows;
    }
    if (g->menu_active) {
        menu_draw(g);
        draw_fps(g);
        present(g);
        return;
    }
    if (g->shop_active) {
        shop_draw(g);
        draw_fps(g);
        present(g);
        return;
    }
    int mapw = g->map.width * MV_TILE;
    int maph = g->map.height * MV_TILE;

    g->camx = g->px + MV_TILE / 2 - g->width / 2 + g->scroll_x * MV_TILE / 256;
    g->camy = g->py + MV_TILE / 2 - g->height / 2 + g->scroll_y * MV_TILE / 256;
    if (g->camx < 0)
        g->camx = 0;
    if (g->camy < 0)
        g->camy = 0;
    if (g->camx > mapw - g->width)
        g->camx = mapw - g->width;
    if (g->camy > maph - g->height)
        g->camy = maph - g->height;
    if (g->camx < 0)
        g->camx = 0;
    if (g->camy < 0)
        g->camy = 0;

    /* Fully black screen tone (e.g. the intro): everything below the window
     * layer is invisible, so skip rendering the map and go straight to the
     * windows. This keeps the intro responsive on real hardware. */
    int black = screen_tone_is_black();
    if (gpu_light_ok(g) && cover_ready(black) && cover_y == 0) {
        cover_on = 0;                   /* pictures hide all of it */
        cover_step(black);
        pictures_late = tone_done = 0;
        g->composed = 1;
        goto draw_windows;
    }
    if (black) {
        img_fill(v, 0, 0, g->width, g->height, 0x000000FF);
        draw_pictures(g);
        compose_screen(g, 1);
        g->composed = 1;
        goto draw_windows;
    }

    /* Lower tile layer from the tile-aligned cache (see g_tile_img).
     * Full renders only happen on map load / teleports; camera moves scroll
     * the cache by one tile and redraw just the exposed strip, and animation
     * phase changes only redraw cells that actually contain A1 tiles. */
    int phase = g->frame / 30;
    int camx0 = g->camx - g->camx % MV_TILE;
    int camy0 = g->camy - g->camy % MV_TILE;
    if (mv_tileset_retry_due(&g->ts))
        g_tile_valid = 0;
    parallax_prepare(g);
    if (!g_tile_valid || g_tile_map != g->map_id) {
        tile_clear(&g_tile_img, 0, 0, TILE_CACHE_W, TILE_CACHE_H);
        mv_render_view_lower(&g_tile_img, &g->map, &g->ts, camx0, camy0,
                             phase);
        g_tile_rev++;
        g_tile_valid = 1;
        g_tile_map = g->map_id;
        g_tile_camx = camx0;
        g_tile_camy = camy0;
        g_tile_phase = phase;
    } else {
        int cdx = camx0 - g_tile_camx;
        int cdy = camy0 - g_tile_camy;
        g_tile_rev += cdx || cdy;
        if (cdx == 0 && cdy == 0) {
            if (g_tile_phase != phase) {
                cache_redraw_anim(g, camx0, camy0, phase);
                g_tile_phase = phase;
            }
        } else if (cdy == 0 && (cdx == MV_TILE || cdx == -MV_TILE)) {
            cache_scroll_h(g, cdx > 0 ? 1 : -1, camx0, camy0, phase);
            g_tile_camx = camx0;
            g_tile_camy = camy0;
            if (g_tile_phase != phase) {
                cache_redraw_anim(g, camx0, camy0, phase);
                g_tile_phase = phase;
            }
        } else if (cdx == 0 && (cdy == MV_TILE || cdy == -MV_TILE)) {
            cache_scroll_v(g, cdy > 0 ? 1 : -1, camx0, camy0, phase);
            g_tile_camx = camx0;
            g_tile_camy = camy0;
            if (g_tile_phase != phase) {
                cache_redraw_anim(g, camx0, camy0, phase);
                g_tile_phase = phase;
            }
        } else {
            tile_clear(&g_tile_img, 0, 0, TILE_CACHE_W, TILE_CACHE_H);
            mv_render_view_lower(&g_tile_img, &g->map, &g->ts, camx0, camy0,
                                 phase);
            g_tile_camx = camx0;
            g_tile_camy = camy0;
            g_tile_phase = phase;
        }
    }
    int ox = g->camx - camx0;
    int oy = g->camy - camy0;
    /* The GE copies the ground while the CPU works on the light. */
    int ge_copy = !g_par && !gpu_off && ground_by_ge();
    unsigned copy_t = plat_time_us(), copy_us;
    if (g_par)
        ge_copy = parallax_draw(g, ox, oy);
    else if (ge_copy)
        plat_gpu_copy(v->px, v->w, v->h, g_tile_img.px, TILE_CACHE_W, ox, oy);
    for (int y = 0; y < v->h && !g_par && !ge_copy; y++)
        memcpy(v->px + (size_t)y * v->w * 4,
               g_tile_img.px + ((size_t)(y + oy) * TILE_CACHE_W + ox) * 4,
               (size_t)v->w * 4);

    /* MV's startEncounterEffect hides the character sprites and the window
     * layer before zooming into the player. */
    int hide_chars = g->enc_effect > 0;
    perf_mark(P_TILES);
    copy_us = plat_time_us() - copy_t;
    light_grid(g);
    perf_mark(P_LIGHT);
    copy_t = plat_time_us();
    if (ge_copy)
        plat_gpu_copy_wait();
    if (!g_par && !gpu_off)
        ground_time(ge_copy, copy_us + plat_time_us() - copy_t);
    perf_mark(P_TILES);
    if (!hide_chars)
        draw_characters(g, 0);

    perf_mark(P_CHARS);
    mv_render_view_upper(v, &g->map, &g->ts, g->camx, g->camy, g->frame / 30);
    perf_mark(P_UPPER);

    if (!hide_chars) {
        draw_characters(g, 1);
        draw_icon(g);
        draw_balloon(g);
    }
    perf_mark(P_CHARS);
    draw_light(g);
    perf_mark(P_LIGHT);
    perf_gpu += (unsigned)(light_todo || fog_todo);
    anim_draw(g);

    /* MV order: map, characters, upper tiles, pictures, weather, screen
     * tone/flash/fade, then windows above them. */
    draw_pictures(g);
    screen_draw_weather(v);

    if (g->enc_effect > 0)
        encounter_apply_zoom(g);

    compose_screen(g, 1);
    g->composed = 1;

draw_windows:
    if (backdrop_only)
        return;
    perf_mark(P_EFFECTS);
    if (pictures_late) {                /* lowest of what lies over the light */
        int x0, y0, x1, y1;
        pictures_late = 0;
        if (screen_small_pictures(VIEW_W, VIEW_H, &x0, &y0, &x1, &y1)) {
            game_lit_rect(g, x0, y0, x1, y1);
            screen_draw_pictures(v);
        } else {
            pics_n = tone_rects ? -1 : screen_gpu_pictures(pics, PLAT_PICS, &pics_bars);
            if (pics_n >= 0) {
                pics_todo = 1;
            } else {                    /* an animation is under them */
                game_lit_rect(g, 0, 0, VIEW_W, VIEW_H);
                screen_draw_pictures(v);
            }
            cover_step(screen_tone_is_black());
            if (pics_todo && cover_ready(screen_tone_is_black()))
                cover_on = cover_y;
        }
    }
    if (g->name_alpha > 0 && g->mapname_img && !battle_active()) {
        toned_rect(g, 8, 8, NAME_W, NAME_H, 0);
        blit_alpha(v, g->mapname_img, 8, 8, g->name_alpha);
    }
    if (clock_shown(g))
        clock_draw(g);
    gab_draw(g);
    timer_draw(g);
    credits_draw(g);
    if (g->msg_active) {
        int box_y = g->msg_y;
        if (!msg_by_ge(g))
            msg_by_cpu(g);
        if (g->msg_name[0]) {           /* YEP_MessageCore name box */
            int prev = text_set_size(MSG_FONT);
            int nw = text_width(g->msg_name) + 20;
            int ny = box_y >= 21 ? box_y - 21 : box_y + MSG_WIN_H + 1;
            toned_rect(g, 0, ny, nw, 20, 0);
            ui_window(v, 0, ny, nw, 20, (unsigned)g->window_color);
            text_draw_line(v, 10, ny + 14, g->msg_name, text_color(6));
            text_set_size(prev);
        }
    }
    if (g->choice_active && g->choice_img) {
        int cx, cy, cw, ch;
        choice_rect(g, &cx, &cy, &cw, &ch);
        if (g->choice_drawn != g->choice_sel + 1) {
            build_choices(g);
            g->choice_drawn = g->choice_sel + 1;
        }
        toned_rect(g, cx, cy, cw, ch, 0);
        blit_window(g, v, g->choice_img, cw, ch, cx, cy);
    }

    if (g->name_active)
        name_draw(g);
    if (g->number_active)
        number_draw(g);

    draw_fps(g);
    perf_mark(P_WINDOWS);
    present(g);
    perf_mark(P_OUTPUT);
}

int game_audit_map(game *g)
{
    enum { CX = 10, CY = 5 };       /* whole cells per rendered view */
    char name[32];
    snprintf(name, sizeof(name), "audit_%03d.bin", g->map_id);
    int w = g->map.width, h = g->map.height;
    unsigned char *out = calloc((size_t)w * h, 4);
    FILE *f = out ? fopen(name, "wb") : NULL;
    if (!f) {
        free(out);
        return -1;
    }
    for (int y0 = 0; y0 < h; y0 += CY)
        for (int x0 = 0; x0 < w; x0 += CX) {
            mv_cache_tick();
            img_fill(g->view, 0, 0, g->width, g->height, 0x000000FF);
            mv_render_view_lower(g->view, &g->map, &g->ts, x0 * MV_TILE,
                                 y0 * MV_TILE, 0);
            mv_render_view_upper(g->view, &g->map, &g->ts, x0 * MV_TILE,
                                 y0 * MV_TILE, 0);
            for (int y = y0; y < h && y < y0 + CY; y++)
                for (int x = x0; x < w && x < x0 + CX; x++) {
                    unsigned sum[3] = {0, 0, 0};
                    unsigned char *o = out + ((size_t)y * w + x) * 4;
                    for (int j = 0; j < MV_TILE; j++) {
                        const unsigned char *p = g->view->px +
                            ((size_t)((y - y0) * MV_TILE + j) * g->width +
                             (x - x0) * MV_TILE) * 4;
                        for (int i = 0; i < MV_TILE; i++, p += 4)
                            for (int k = 0; k < 3; k++)
                                sum[k] += p[k];
                    }
                    for (int k = 0; k < 3; k++)
                        o[k] = (unsigned char)(sum[k] / (MV_TILE * MV_TILE));
                    for (int d = 2; d <= 8; d += 2)
                        if (mv_is_passable(&g->map, &g->ts, x, y, d))
                            o[3] |= 1 << (d / 2 - 1);
                }
        }
    fwrite(out, 4, (size_t)w * h, f);
    fclose(f);
    free(out);
    return 0;
}

int game_check_tile_cache(game *g)
{
    if (!g_tile_valid || g->title_active || g->menu_active || g->shop_active ||
        g->enc_effect > 0 || battle_active())
        return 0;
    img_t ref = {VIEW_W, VIEW_H, 0, g_scene_px};
    tile_clear(&ref, 0, 0, VIEW_W, VIEW_H);
    mv_render_view_lower(&ref, &g->map, &g->ts, g->camx, g->camy, g_tile_phase);
    int ox = g->camx - g_tile_camx, oy = g->camy - g_tile_camy, bad = 0;
    const uint32_t *a = (const uint32_t *)(const void *)g_scene_px;
    const uint32_t *b = (const uint32_t *)(const void *)g_tile_px;
    for (int y = 0; y < VIEW_H; y++)
        for (int x = 0; x < VIEW_W; x++)
            if (a[y * VIEW_W + x] != b[(y + oy) * TILE_CACHE_W + x + ox])
                bad++;
    return bad;
}

static int file_exists_cmp(void)        /* gpucmppng.txt: keep every map picture */
{
    FILE *f = fopen("gpucmppng.txt", "rb");
    if (f)
        fclose(f);
    return f != NULL;
}

/* Test: the GE's last frame against the same frame made by the CPU. */
void game_gpu_compare(game *g, const char *name)
{
    static uint32_t ge[VIEW_W * VIEW_H];
    const uint32_t *f = plat_gpu_front();
    if (!f) {
        plat_log("gpucmp %s: CPU frame, why not %x", name, cpu_light_why);
        return;
    }
    for (int y = 0; y < VIEW_H; y++)
        for (int x = 0; x < VIEW_W; x++)
            ge[y * VIEW_W + x] = f[y * 512 + x] | 0xFF000000u;
    char path[64];
    snprintf(path, sizeof(path), "shot_%s_cpu.png", name);
    int gpu = !light_in_view;
    game_dump_png(g, path);
    unsigned worst = 0, sum = 0, over = 0;
    for (int i = 0; i < VIEW_W * VIEW_H; i++)
        for (int c = 0; c < 3; c++) {
            int d = (int)(ge[i] >> (8 * c) & 255) - g->view->px[i * 4 + c];
            if (d < 0)
                d = -d;
            sum += (unsigned)d;
            over += d > 8;
            if ((unsigned)d > worst)
                worst = (unsigned)d;
        }
    if (name[0] == 'm' && worst <= 8 && !file_exists_cmp())
        remove(path);
    memcpy(g->view->px, ge, sizeof(ge));
    snprintf(path, sizeof(path), "shot_%s_ge.png", name);
    if (name[0] != 'm' || worst > 8 || file_exists_cmp())
        img_save_png(g->view, path);
    plat_log("gpucmp %s: light on GE %d, why not %x, worst %u, mean %u/1000, over 8: %u", name, gpu, cpu_light_why, worst,
             (unsigned)((unsigned long long)sum * 1000 / (VIEW_W * VIEW_H * 3)), over);
}

int game_dump_png(game *g, const char *path)
{
    plat_gpu_wait();
    if (!light_in_view)
        light_rect(g, 0, 0, g->width, g->height);
    light_in_view = 1;
    for (int y = 0; !tone_in_view && y < g->height; y++)
        for (int x = 0; x < g->width; x++) {
            int done = 0;
            for (int i = 0; i < tone_rects; i++)
                done |= x >= tone_rect[i].x0 && x < tone_rect[i].x1 &&
                        y >= tone_rect[i].y0 && y < tone_rect[i].y1;
            if (!done)
                screen_apply_tone(g->view->px +
                                  ((size_t)y * g->width + x) * 4, 1);
        }
    tone_in_view = 1;
    if (!pics_in_view)
        pics_rect(g, 0, 0, g->width, g->height, tone_rects);
    pics_in_view = 1;
    if (cover_left < VIEW_H)
        cover_rect(g, 0, cover_left, g->width, g->height, tone_rects);
    cover_left = VIEW_H;
    if (msg_left)
        blit_window(g, g->view, g->msg_img, g->width, MSG_WIN_H, 0, g->msg_y);
    msg_left = 0;
    return img_save_png(g->view, path);
}

/* --- self switches, items, save ---------------------------------------- */

int game_self_switch(game *g, int map_id, int ev_id, int ch)
{
    for (int k = 0; k < g->selfsw_n; k++) {
        if (g->selfsw[k].map_id == map_id && g->selfsw[k].ev_id == ev_id)
            return (g->selfsw[k].bits >> ch) & 1;
    }
    return 0;
}

void game_set_self_switch(game *g, int map_id, int ev_id, int ch, int value)
{
    if (ch < 0 || ch > 3)
        return;
    int k;
    for (k = 0; k < g->selfsw_n; k++)
        if (g->selfsw[k].map_id == map_id && g->selfsw[k].ev_id == ev_id)
            break;
    if (k == g->selfsw_n) {
        if (g->selfsw_n >= MV_SELFSW)
            return;
        g->selfsw[k].map_id = map_id;
        g->selfsw[k].ev_id = ev_id;
        g->selfsw[k].bits = 0;
        g->selfsw_n++;
    }
    if (value)
        g->selfsw[k].bits |= (unsigned char)(1 << ch);
    else
        g->selfsw[k].bits &= (unsigned char)~(1 << ch);

    if (map_id == g->map_id) {
        for (int i = 0; i < g->map.event_count; i++)
            if (g->map.events[i].id == ev_id)
                g->self_sw[i * 4 + ch] = value;
    }
}

void game_give_item(game *g, int item_id, int n)
{
    if (item_id <= 0 || item_id >= MV_MAX_ITEMS)
        return;
    g->items[item_id] += n;
    if (g->items[item_id] < 0)
        g->items[item_id] = 0;
}

int game_item_count(game *g, int item_id)
{
    if (item_id <= 0 || item_id >= MV_MAX_ITEMS)
        return 0;
    return g->items[item_id];
}

void game_give_weapon(game *g, int id, int n)
{
    if (id <= 0 || id >= MV_MAX_ITEMS)
        return;
    g->weapons[id] += n;
    if (g->weapons[id] < 0)
        g->weapons[id] = 0;
}

void game_give_armor(game *g, int id, int n)
{
    if (id <= 0 || id >= MV_MAX_ITEMS)
        return;
    g->armors[id] += n;
    if (g->armors[id] < 0)
        g->armors[id] = 0;
}

int game_weapon_count(game *g, int id)
{
    return (id > 0 && id < MV_MAX_ITEMS) ? g->weapons[id] : 0;
}

int game_armor_count(game *g, int id)
{
    return (id > 0 && id < MV_MAX_ITEMS) ? g->armors[id] : 0;
}

/* What save version 7 appends. */
typedef struct {
    int time[6], tint_paused;
    char vis_name[32];
    battle_music music[3];
    battle_face faces[BATTLE_LOOKS];
} save_ext;
static save_ext g_ext;
#define SAVE_FLAGS 8    /* ints version 9 adds, before light_on and the actors */
#define SAVE_TAIL 4     /* ints version 8 adds: names off, completed, New Game+ */

int game_save(game *g)
{
    FILE *f = fopen("save1.new", "wb");
    if (!f) {
        plat_log("save: cannot open save1.dat");
        return -1;
    }
    int party_n = battle_party_count();
    fwrite("MVPSP1", 1, 6, f);
    int version = 10;
    int head[7] = {version, g->map_id, g->px / MV_TILE, g->py / MV_TILE,
                   g->dir, g->gold, g->playtime};
    fwrite(head, sizeof(int), 7, f);
    fwrite(&party_n, sizeof(int), 1, f);
    for (int i = 0; i < party_n; i++) {
        int ent[9] = {battle_party_actor_id(i), 0, 0, battle_party_exp(i)};
        battle_party_get(i, &ent[1], &ent[2]);
        for (int s = 0; s < 5; s++)
            ent[4 + s] = battle_party_equip_id(i, s + 1);
        fwrite(ent, sizeof(int), 9, f);
    }
    fwrite(&g->selfsw_n, sizeof(int), 1, f);
    fwrite(g->selfsw, sizeof(selfsw_t), (size_t)g->selfsw_n, f);
    fwrite(g->switches, sizeof(int), MV_SWITCHES, f);
    fwrite(g->variables, sizeof(int), MV_VARIABLES, f);
    fwrite(g->items, sizeof(int), MV_MAX_ITEMS, f);
    fwrite(g->weapons, sizeof(int), MV_MAX_ITEMS, f);
    fwrite(g->armors, sizeof(int), MV_MAX_ITEMS, f);
    fwrite(battle_looks(), sizeof(battle_look), BATTLE_LOOKS, f);
    int now[6] = {g->time_min, g->time_hour, g->time_day,
                  g->time_week, g->time_month, g->time_year};
    memcpy(g_ext.time, now, sizeof(now));
    g_ext.tint_paused = g->tint_paused;
    memcpy(g_ext.vis_name, g->vis_name, sizeof(g_ext.vis_name));
    memcpy(g_ext.music, battle_musics(), sizeof(g_ext.music));
    memcpy(g_ext.faces, battle_faces(), sizeof(g_ext.faces));
    fwrite(&g_ext, sizeof(g_ext), 1, f);
    int tail[SAVE_TAIL] = {g->names_off, g->completed, g->ngp_count, 0};
    fwrite(tail, sizeof(tail), 1, f);
    int flags[SAVE_FLAGS] = {g->no_dash, g->no_menu, g->no_save, g->no_followers,
                             g->light_radius, g->light_fire, g->plr.opacity, 0};
    fwrite(flags, sizeof(flags), 1, f);
    fwrite(g->light_on, sizeof(g->light_on), 1, f);
    int bad = battle_save_actors(f) | screen_save(f);
    int more[2] = {g->plr.transparent, g->map.event_count};
    fwrite(more, sizeof(more), 1, f);
    for (int i = 0; i < g->map.event_count; i++) {
        const mv_event *e = &g->map.events[i];
        int row[5] = {e->id, e->x, e->y, e->direction, e->erased | e->moved << 1};
        fwrite(row, sizeof(row), 1, f);
    }
    bad |= script_save(f);
    locations_store(g);
    fwrite(&g_loc_n, sizeof(g_loc_n), 1, f);
    fwrite(g_loc, sizeof(g_loc[0]), (size_t)g_loc_n, f);
    fwrite(g->crafted, sizeof(g->crafted), 1, f);
    if (fclose(f) != 0 || bad) {
        plat_log("save: writing failed");
        return -1;
    }
    remove("save1.dat");                /* the old save lives until here */
    if (rename("save1.new", "save1.dat") != 0) {
        plat_log("save: rename failed");
        return -1;
    }
    plat_log("save: map %d (%d,%d) gold %d party %d", g->map_id,
             g->px / MV_TILE, g->py / MV_TILE, g->gold, party_n);
    plat_log_flush();
    return 0;
}

int game_load(game *g)
{
    FILE *f = fopen("save1.dat", "rb");
    if (!f)
        return -1;
    char magic[6];
    if (fread(magic, 1, 6, f) != 6 || memcmp(magic, "MVPSP1", 6) != 0) {
        fclose(f);
        plat_log("load: bad save file");
        return -1;
    }
    int head[7];
    if (fread(head, sizeof(int), 7, f) != 7) {
        fclose(f);
        return -1;
    }
    int version = head[0];
    int old_hp = 0, old_mp = 0;
    int party_n = 0;
    int ids[MV_MAX_PARTY], ph[MV_MAX_PARTY], pm[MV_MAX_PARTY];
    int pe[MV_MAX_PARTY] = {0};
    int peq[MV_MAX_PARTY * 5] = {0};
    if (version >= 2) {
        if (fread(&party_n, sizeof(int), 1, f) != 1 ||
            party_n < 0 || party_n > MV_MAX_PARTY) {
            fclose(f);
            return -1;
        }
        for (int i = 0; i < party_n; i++) {
            int ent[9] = {0};
            int count = version >= 5 ? 9 : (version >= 3 ? 4 : 3);
            if (fread(ent, sizeof(int), (size_t)count, f) != (size_t)count) {
                fclose(f);
                return -1;
            }
            ids[i] = ent[0];
            ph[i] = ent[1];
            pm[i] = ent[2];
            pe[i] = version >= 3 ? ent[3] : 0;
            if (version >= 5)
                for (int s = 0; s < 5; s++)
                    peq[i * 5 + s] = ent[4 + s];
        }
    } else {
        int party[2];
        if (fread(party, sizeof(int), 2, f) != 2) {
            fclose(f);
            return -1;
        }
        old_hp = party[0];
        old_mp = party[1];
    }
    int map_id = head[1], x = head[2], y = head[3], dir = head[4];
    g->gold = head[5];
    g->playtime = head[6];
    if (fread(&g->selfsw_n, sizeof(int), 1, f) != 1)
        g->selfsw_n = 0;
    if (g->selfsw_n < 0 || g->selfsw_n > MV_SELFSW ||
        fread(g->selfsw, sizeof(selfsw_t), (size_t)g->selfsw_n, f) !=
            (size_t)g->selfsw_n) {
        fclose(f);
        return -1;
    }
    fread(g->switches, sizeof(int), MV_SWITCHES, f);
    fread(g->variables, sizeof(int), MV_VARIABLES, f);
    fread(g->items, sizeof(int), MV_MAX_ITEMS, f);
    memset(g->weapons, 0, sizeof(g->weapons));
    memset(g->armors, 0, sizeof(g->armors));
    if (version >= 4) {
        fread(g->weapons, sizeof(int), MV_MAX_ITEMS, f);
        fread(g->armors, sizeof(int), MV_MAX_ITEMS, f);
    }
    /* Version 6 appended the actor images; older saves have none. */
    size_t looks = sizeof(battle_look) * BATTLE_LOOKS;
    if (version < 6 || fread(battle_looks(), 1, looks, f) != looks)
        memset(battle_looks(), 0, looks);
    time_reset(g);
    int *t = g_ext.time;
    if (version >= 7 && fread(&g_ext, sizeof(g_ext), 1, f) == 1 &&
        t[0] >= 0 && t[0] < 60 && t[1] >= 0 && t[1] < 24 && t[2] >= 0 &&
        t[2] < 31 && t[3] >= 0 && t[3] < 7 && t[4] >= 0 && t[4] < 12) {
        g->time_min = t[0];
        g->time_hour = t[1];
        g->time_day = t[2];
        g->time_week = t[3];
        g->time_month = t[4];
        g->time_year = t[5];
        g->tint_paused = g_ext.tint_paused;
    } else {
        /* Older saves have no clock: the intro ends at 7:00, and a minute
         * passes per second played. */
        memset(&g_ext, 0, sizeof(g_ext));
        g->time_hour = 7;
        for (int i = 0; i < g->playtime && i < 100000; i++)
            time_add_min(g);
    }
    /* Older saves: Map 1, where every game starts, turns the names off. */
    int tail[SAVE_TAIL] = {1, 0, 0, 0};
    if (version >= 8 && fread(tail, sizeof(tail), 1, f) != 1)
        plat_log("load: save tail missing");
    g->names_off = tail[0];
    g->completed = tail[1];
    g->ngp_count = tail[2];
    int whole = 0, flags[SAVE_FLAGS];
    if (version >= 9 && fread(flags, sizeof(flags), 1, f) == 1 &&
        fread(g->light_on, sizeof(g->light_on), 1, f) == 1) {
        g->no_dash = flags[0];
        g->no_menu = flags[1];
        g->no_save = flags[2];
        g->no_followers = flags[3];
        g->light_radius = flags[4];
        g->light_fire = flags[5];
        g->plr.opacity = flags[6];
        whole = battle_load_actors(f) == 0;
    }
    static int rows[MV_MAX_EVENTS][5];
    int more[2] = {0, 0}, placed = 0;
    if (whole && screen_load(f) == 0 && fread(more, sizeof(more), 1, f) == 1 &&
        more[1] >= 0 && more[1] <= MV_MAX_EVENTS)
        placed = fread(rows, sizeof(rows[0]), (size_t)more[1], f) == (size_t)more[1];
    memcpy(g->vis_name, g_ext.vis_name, sizeof(g->vis_name));
    g->vis_name[sizeof(g->vis_name) - 1] = 0;
    memcpy(battle_musics(), g_ext.music, sizeof(g_ext.music));
    memcpy(battle_faces(), g_ext.faces, sizeof(g_ext.faces));
    if (!whole) {
        screen_change_weather("none", 0, 1);
        for (int i = 1; i <= MV_MAX_PICTURES; i++)
            screen_erase_picture(i);
        time_tint(g);
    }
    g_loc_n = g->map.event_count = 0;
    memset(g->crafted, 0, sizeof(g->crafted));
    if (game_change_map(g, map_id, x, y, dir) < 0) {
        fclose(f);
        return -1;
    }
    if (placed) {
        for (int i = 0; i < more[1] && i < g->map.event_count; i++) {
            mv_event *e = &g->map.events[i];
            if (e->id != rows[i][0])
                continue;
            game_place_event(g, e, rows[i][1], rows[i][2], rows[i][3]);
            e->erased = rows[i][4] & 1;
            e->moved = rows[i][4] >> 1;
        }
        int script_ok = script_load(f) == 0, n = 0;
        if (version >= 10 && script_ok && fread(&n, sizeof(n), 1, f) == 1 &&
            n >= 0 && n <= LOC_MAX &&
            fread(g_loc, sizeof(g_loc[0]), (size_t)n, f) == (size_t)n) {
            g_loc_n = n;
            if (fread(g->crafted, sizeof(g->crafted), 1, f) != 1)
                memset(g->crafted, 0, sizeof(g->crafted));
        }
        g->plr.transparent = more[0];
    }
    fclose(f);
    if (whole) {
        plat_log("load: actors restored");
    } else if (version >= 2) {
        battle_party_restore(g, ids, ph, pm, party_n);
        if (version >= 3)
            battle_party_restore_exp(g, pe, party_n);
        if (version >= 5)
            battle_party_restore_equips(g, peq, party_n);
    } else
        battle_set_party(old_hp, old_mp);
    g->name_count = 0;          /* Continue does not announce the map */
    plat_log("load: clock %02d:%02d", g->time_hour, g->time_min);
    plat_log("load: map %d (%d,%d) gold %d party %d", map_id, x, y, g->gold,
             battle_party_count());
    game_player_refresh(g);
    return 0;
}

/* --- menu --------------------------------------------------------------- */

void game_new_game(game *g)
{
    script_stop();
    memset(g->switches, 0, sizeof(g->switches));
    memset(g->variables, 0, sizeof(g->variables));
    memset(g->items, 0, sizeof(g->items));
    memset(g->weapons, 0, sizeof(g->weapons));
    memset(g->armors, 0, sizeof(g->armors));
    memset(g->selfsw, 0, sizeof(g->selfsw));
    g->selfsw_n = 0;
    g_loc_n = g->map.event_count = 0;   /* nothing of the old game stays */
    memset(g->crafted, 0, sizeof(g->crafted));
    g->names_off = g->completed = g->ngp_count = 0;
    g->no_dash = g->no_menu = g->no_save = g->no_followers = 0;
    g->gab_n = 0;
    g->timer_on = g->credits_n = 0;
    g->light_radius = 300;
    g->light_fire = 0;
    memset(g->light_on, 0, sizeof(g->light_on));
    evb_unref(g->plr.rt_evb);
    memset(&g->plr, 0, sizeof(g->plr));
    g->plr.opacity = 255;
    g->plr.transparent = 1;     /* optTransparent: the first map shows the hero */
    g->route_active = 0;
    battle_roster_reset();
    g->gold = 0;
    g->playtime = 0;
    g->play_ticks = 0;
    g->msg_active = 0;
    g->choice_active = 0;
    g->menu_active = 0;
    g->shop_active = 0;
    g->name_active = 0;
    g->fade_alpha = 0;
    g->fade_target = 0;
    memset(battle_looks(), 0, sizeof(battle_look) * BATTLE_LOOKS);
    memset(battle_faces(), 0, sizeof(battle_face) * BATTLE_LOOKS);
    memset(battle_musics(), 0, sizeof(battle_music) * 3);
    g->vis_name[0] = 0;
    time_reset(g);
    time_tint(g);
    battle_load_party(g);
    game_player_refresh(g);
    screen_change_weather("none", 0, 1);
    for (int i = 1; i <= MV_MAX_PICTURES; i++)
        screen_erase_picture(i);
    int map = g->start_map > 0 ? g->start_map : 1;
    game_change_map(g, map, g->start_x, g->start_y, 2);
    plat_log("new game: map %d", map);
}

void game_game_over(game *g)
{
    battle_abort();
    script_stop();
    g->msg_active = 0;
    g->choice_active = 0;
    g->menu_active = 0;
    g->shop_active = 0;
    g->name_active = 0;
    g->gameover_active = 1;
    g->gameover_timer = 48;
    audio_stop_bgm();
    if (g->gameover_me[0])
        audio_play_me(g->gameover_me, g->gameover_me_volume);
    plat_log("game over: me '%s'", g->gameover_me);
}

/* --- title -------------------------------------------------------------- */

void game_skip_title(game *g)
{
    g->title_active = 0;
    if (g->title_img) {
        img_free(g->title_img);
        g->title_img = NULL;
    }
    if (g->title_img2) {
        img_free(g->title_img2);
        g->title_img2 = NULL;
    }
    audio_stop_bgm();
    if (g->map.autoplay_bgm && g->map.bgm_name[0])
        audio_play_bgm(g->map.bgm_name, g->map.bgm_volume);
    plat_log("title: skipped");
}

/* Scene_Options rows with the game's own labels (System.json messages). */
#define OPT_ROWS 8
#define OPT_CLOCK 6

/* Title commands */
static void title_update(game *g, int buttons)
{
    int press = buttons & ~g->title_prev;
    g->title_prev = buttons;
    /* Izy_RemoveOption leaves these two commands. */
    if (press & (PB_UP | PB_DOWN)) {
        g->title_sel = !g->title_sel;
        audio_play_sys(SYS_CURSOR);
    }
    if (!(press & (PB_OK | PB_START)))
        return;
    if (g->title_sel == 1 && !g->title_has_save) {
        audio_play_sys(SYS_BUZZER);
        return;
    }
    audio_play_sys(g->title_sel ? SYS_LOAD : SYS_OK);

    g->title_active = 0;
    if (g->title_img) {
        img_free(g->title_img);
        g->title_img = NULL;
    }
    if (g->title_img2) {
        img_free(g->title_img2);
        g->title_img2 = NULL;
    }
    audio_stop_bgm();

    const char *msg = g->title_sel <= 0 ? "Starting new game..." :
                                             "Loading save...";
    plat_gpu_wait();
    img_fill(g->view, 0, 0, g->width, g->height, 0x000000FF);
    int tw = text_width(msg);
    text_draw_line(g->view, (g->width - tw) / 2, g->height / 2, msg,
                   0xFFFFFFFF);
    present(g);
    plat_gpu_wait();            /* show it before the save or map is read */
    plat_log("title: %s", msg);

    if (g->title_sel <= 0) {
        plat_log("title: new game");
        game_new_game(g);
    } else {
        plat_log("title: continue");
        if (game_load(g) < 0)
            game_new_game(g);
    }
}

static void title_draw(game *g)
{
    img_t *v = g->view;
    if (g->title_bg) {
        memcpy(v->px, g_scene_px, (size_t)v->w * v->h * 4);
    } else if (g->title_img) {
        img_blit_scaled(v, g->title_img, 0, 0, g->title_img->w,
                        g->title_img->h, 0, 0, g->width, g->height);
    } else {
        img_fill(v, 0, 0, g->width, g->height, 0x101030FF);
    }
    if (g->title_img2) {
        img_blit_scaled(v, g->title_img2, 0, 0, g->title_img2->w,
                        g->title_img2->h, 0, 0, g->width, g->height);
    }

    static const char *ROWS[2] = {"New Game", "Continue"};
    int pw = 105, ph = 48, px = (g->width - pw) / 2, py = 183;
    window_plate(v, px, py, pw, ph, (unsigned)g->window_color);
    int prev = text_set_size(12);
    for (int i = 0; i < 2; i++) {
        int ry = py + 8 + i * 16;
        if (g->title_sel == i)
            ui_cursor_row(v, px + 8, ry, pw - 16, 16);
        menu_text(v, px + 11, ry + 12, ROWS[i],
                  i && !g->title_has_save ? 0xA0A0A0FF : 0xFFFFFFFF);
    }
    text_set_size(prev);
}

#include "fhmenu.c"

/* --- shop --------------------------------------------------------------- */

#define shop_item_name game_item_name

static int shop_owned(game *g, int type, int id)
{
    if (type == 0)
        return g->items[id];
    if (type == 1)
        return g->weapons[id];
    return g->armors[id];
}

int game_shop_price(game *g, int type, int id)
{
    return db_row(g, type < 0 || type > 2 ? 2 : type, id)->price;
}

static void shop_build(game *g)
{
    img_t *v = g->menu_img;
    if (!v)
        return;
    int prev = text_set_size(MENU_FONT);
    unsigned base = (unsigned)g->window_color;
    char line[128];

    window_clear(v);
    img_fill(v, 0, 0, v->w, v->h, 0x00000070);

    window_plate(v, 0, 0, 480, 28, base);
    menu_text(v, 8, 19, "Buy", 0xFFFFFFFF);
    /* Keep the gold on the left so the debug FPS box (top-right) cannot
     * cover it. */
    snprintf(line, sizeof(line), "%d%s", g->gold, term_currency());
    menu_text(v, 100, 19, line, 0xFFFFFFFF);

    window_plate(v, 0, 34, 480, 238, base);
    for (int i = 0; i < g->shop_n && i < 12; i++) {
        int ry = 52 + i * 14;
        int sel = (i == g->shop_sel);
        if (sel)
            ui_cursor_row(v, 5, ry - 9, 470, 12);
        menu_text(v, 14, ry,
                  shop_item_name(g, g->shop_type[i], g->shop_id[i]),
                  sel ? 0xFFFFFFFF : 0xFFFFFFFF);
        snprintf(line, sizeof(line), "%d%s", g->shop_price[i], term_currency());
        menu_text(v, 390 - text_width(line), ry, line, 0xFFFFFFFF);
        snprintf(line, sizeof(line), "Owned %d",
                 shop_owned(g, g->shop_type[i], g->shop_id[i]));
        menu_text(v, 400, ry, line, 0xCCCCCCFF);
    }
    menu_text(v, 8, 262, "X: Buy   O: Cancel", 0xCCCCCCFF);
    overlay_bake(v, g_scene_px);
    text_set_size(prev);
    g->menu_dirty = 0;
}

void game_open_shop(game *g, int n, const int *types, const int *ids,
                    const int *prices)
{
    if (n > 16)
        n = 16;
    g->shop_n = n;
    for (int i = 0; i < n; i++) {
        g->shop_type[i] = types[i];
        g->shop_id[i] = ids[i];
        int p = prices[i];
        if (p <= 0)
            p = game_shop_price(g, types[i], ids[i]);
        g->shop_price[i] = p;
    }
    g->shop_sel = 0;
    g->shop_prev = ~0;
    g->shop_active = 1;
    if (!g->menu_img)
        g->menu_img = img_new(g->width, g->height);
    if (g->view) {
        backdrop_grab(g);
    }
    shop_build(g);
    plat_log("shop: %d item(s), gold %d", n, g->gold);
}

static void shop_update(game *g, int buttons)
{
    int press = buttons & ~g->shop_prev;
    g->shop_prev = buttons;
    if (press & PB_CANCEL)
        audio_play_sys(SYS_CANCEL);
    else if ((press & PB_OK) && g->shop_n > 0)
        audio_play_sys(g->gold >= g->shop_price[g->shop_sel] ? SYS_SHOP
                                                             : SYS_BUZZER);
    else if (press & (PB_UP | PB_DOWN))
        audio_play_sys(SYS_CURSOR);
    if (press & PB_UP) {
        if (g->shop_sel > 0)
            g->shop_sel--;
        shop_build(g);
    }
    if (press & PB_DOWN) {
        if (g->shop_sel + 1 < g->shop_n)
            g->shop_sel++;
        shop_build(g);
    }
    if (press & PB_CANCEL) {
        g->shop_active = 0;
        return;
    }
    if ((press & PB_OK) && g->shop_n > 0) {
        int t = g->shop_type[g->shop_sel];
        int id = g->shop_id[g->shop_sel];
        if (g->gold >= g->shop_price[g->shop_sel]) {
            g->gold -= g->shop_price[g->shop_sel];
            if (t == 0)
                game_give_item(g, id, 1);
            else if (t == 1)
                game_give_weapon(g, id, 1);
            else
                game_give_armor(g, id, 1);
            plat_log("shop: bought %s for %d, gold %d",
                     shop_item_name(g, t, id), g->shop_price[g->shop_sel],
                     g->gold);
        } else {
            plat_log("shop: not enough gold for %s",
                     shop_item_name(g, t, id));
        }
        shop_build(g);
    }
}

static void shop_draw(game *g)
{
    if (!g->menu_img)
        return;
    memcpy(g->view->px, g->menu_img->px,
           (size_t)g->view->w * g->view->h * 4);
}

void game_free(game *g)
{
    audio_shutdown();
    screen_free();
    anim_free();
    battle_free();
    script_shutdown();
    mv_map_free(&g->map);
    mv_tileset_free(&g->ts);
    mv_char_cache_clear();
    text_free();
    if (g->view)
        img_free(g->view);
    if (g->msg_img)
        img_free(g->msg_img);
    if (g->menu_img)
        img_free(g->menu_img);
    if (g->fps_img)
        img_free(g->fps_img);
    if (g->face_img)
        img_free(g->face_img);
    if (g->balloon_img)
        img_free(g->balloon_img);
    if (g->title_img)
        img_free(g->title_img);
    if (g->title_img2)
        img_free(g->title_img2);
    g->view = NULL;
    g->msg_img = NULL;
    if (g->choice_img)
        img_free(g->choice_img);
    g->choice_img = NULL;
    g->menu_img = NULL;
    g->fps_img = NULL;
    g->face_img = NULL;
    evb_unref(g->ce);
    g->ce = NULL;
}
