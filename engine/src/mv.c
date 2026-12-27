#include "mv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

#include "json.h"
#include "plat.h"

/* Autotile shape number -> quarter-tile source coordinates.
 * Copied verbatim from js/rpg_core.js (FLOOR/WALL/WATERFALL_AUTOTILE_TABLE). */
static const signed char FLOOR_AUTOTILE[48][4][2] = {
    {{2, 4}, {1, 4}, {2, 3}, {1, 3}}, {{2, 0}, {1, 4}, {2, 3}, {1, 3}},
    {{2, 4}, {3, 0}, {2, 3}, {1, 3}}, {{2, 0}, {3, 0}, {2, 3}, {1, 3}},
    {{2, 4}, {1, 4}, {2, 3}, {3, 1}}, {{2, 0}, {1, 4}, {2, 3}, {3, 1}},
    {{2, 4}, {3, 0}, {2, 3}, {3, 1}}, {{2, 0}, {3, 0}, {2, 3}, {3, 1}},
    {{2, 4}, {1, 4}, {2, 1}, {1, 3}}, {{2, 0}, {1, 4}, {2, 1}, {1, 3}},
    {{2, 4}, {3, 0}, {2, 1}, {1, 3}}, {{2, 0}, {3, 0}, {2, 1}, {1, 3}},
    {{2, 4}, {1, 4}, {2, 1}, {3, 1}}, {{2, 0}, {1, 4}, {2, 1}, {3, 1}},
    {{2, 4}, {3, 0}, {2, 1}, {3, 1}}, {{2, 0}, {3, 0}, {2, 1}, {3, 1}},
    {{0, 4}, {1, 4}, {0, 3}, {1, 3}}, {{0, 4}, {3, 0}, {0, 3}, {1, 3}},
    {{0, 4}, {1, 4}, {0, 3}, {3, 1}}, {{0, 4}, {3, 0}, {0, 3}, {3, 1}},
    {{2, 2}, {1, 2}, {2, 3}, {1, 3}}, {{2, 2}, {1, 2}, {2, 3}, {3, 1}},
    {{2, 2}, {1, 2}, {2, 1}, {1, 3}}, {{2, 2}, {1, 2}, {2, 1}, {3, 1}},
    {{2, 4}, {3, 4}, {2, 3}, {3, 3}}, {{2, 4}, {3, 4}, {2, 1}, {3, 3}},
    {{2, 0}, {3, 4}, {2, 3}, {3, 3}}, {{2, 0}, {3, 4}, {2, 1}, {3, 3}},
    {{2, 4}, {1, 4}, {2, 5}, {1, 5}}, {{2, 0}, {1, 4}, {2, 5}, {1, 5}},
    {{2, 4}, {3, 0}, {2, 5}, {1, 5}}, {{2, 0}, {3, 0}, {2, 5}, {1, 5}},
    {{0, 4}, {3, 4}, {0, 3}, {3, 3}}, {{2, 2}, {1, 2}, {2, 5}, {1, 5}},
    {{0, 2}, {1, 2}, {0, 3}, {1, 3}}, {{0, 2}, {1, 2}, {0, 3}, {3, 1}},
    {{2, 2}, {3, 2}, {2, 3}, {3, 3}}, {{2, 2}, {3, 2}, {2, 1}, {3, 3}},
    {{2, 4}, {3, 4}, {2, 5}, {3, 5}}, {{2, 0}, {3, 4}, {2, 5}, {3, 5}},
    {{0, 4}, {1, 4}, {0, 5}, {1, 5}}, {{0, 4}, {3, 0}, {0, 5}, {1, 5}},
    {{0, 2}, {3, 2}, {0, 3}, {3, 3}}, {{0, 2}, {1, 2}, {0, 5}, {1, 5}},
    {{0, 4}, {3, 4}, {0, 5}, {3, 5}}, {{2, 2}, {3, 2}, {2, 5}, {3, 5}},
    {{0, 2}, {3, 2}, {0, 5}, {3, 5}}, {{0, 0}, {1, 0}, {0, 1}, {1, 1}},
};

static const signed char WALL_AUTOTILE[16][4][2] = {
    {{2, 2}, {1, 2}, {2, 1}, {1, 1}}, {{0, 2}, {1, 2}, {0, 1}, {1, 1}},
    {{2, 0}, {1, 0}, {2, 1}, {1, 1}}, {{0, 0}, {1, 0}, {0, 1}, {1, 1}},
    {{2, 2}, {3, 2}, {2, 1}, {3, 1}}, {{0, 2}, {3, 2}, {0, 1}, {3, 1}},
    {{2, 0}, {3, 0}, {2, 1}, {3, 1}}, {{0, 0}, {3, 0}, {0, 1}, {3, 1}},
    {{2, 2}, {1, 2}, {2, 3}, {1, 3}}, {{0, 2}, {1, 2}, {0, 3}, {1, 3}},
    {{2, 0}, {1, 0}, {2, 3}, {1, 3}}, {{0, 0}, {1, 0}, {0, 3}, {1, 3}},
    {{2, 2}, {3, 2}, {2, 3}, {3, 3}}, {{0, 2}, {3, 2}, {0, 3}, {3, 3}},
    {{2, 0}, {3, 0}, {2, 3}, {3, 3}}, {{0, 0}, {3, 0}, {0, 3}, {3, 3}},
};

static const signed char WATERFALL_AUTOTILE[4][4][2] = {
    {{2, 0}, {1, 0}, {2, 1}, {1, 1}}, {{0, 0}, {1, 0}, {0, 1}, {1, 1}},
    {{2, 0}, {3, 0}, {2, 1}, {3, 1}}, {{0, 0}, {3, 0}, {0, 1}, {3, 1}},
};

static int is_visible(int t) { return t > 0 && t < TILE_ID_MAX; }
static int is_autotile(int t) { return t >= TILE_ID_A1; }
static int is_a1(int t) { return t >= TILE_ID_A1 && t < TILE_ID_A2; }
static int is_a2(int t) { return t >= TILE_ID_A2 && t < TILE_ID_A3; }
static int is_a3(int t) { return t >= TILE_ID_A3 && t < TILE_ID_A4; }
static int is_a4(int t) { return t >= TILE_ID_A4 && t < TILE_ID_MAX; }
static int is_a5(int t) { return t >= TILE_ID_A5 && t < TILE_ID_A1; }
static int autokind(int t) { return (t - TILE_ID_A1) / 48; }
static int autoshape(int t) { return (t - TILE_ID_A1) % 48; }

/* --- tileset ----------------------------------------------------------- */

/* Shared clock and owner of the image caches (see mv_tileset_sheet). */
static unsigned g_tick = 1;
static mv_tileset *g_ts;

static int cache_reclaim(int must);

int mv_tileset_load(mv_tileset *ts, const char *game_dir, int tileset_id)
{
    void *data = NULL;
    int size = 0;
    char path[512];
    memset(ts, 0, sizeof(*ts));
    g_ts = ts;
    plat_set_reclaim(cache_reclaim);
    ts->tileset_id = tileset_id;
    snprintf(ts->game_dir, sizeof(ts->game_dir), "%s", game_dir);
    snprintf(path, sizeof(path), "%s/data/tilesets/%d.flg", game_dir, tileset_id);
    if (plat_read_file(path, &data, &size) < 0)
        return -1;
    int ok = size >= (int)(sizeof(ts->flags) + 9 * 80);
    if (ok) {
        memcpy(ts->flags, data, sizeof(ts->flags));
        for (int i = 0; i < 9; i++)
            snprintf(ts->name[i], MV_NAME_MAX, "%.79s",
                     (const char *)data + sizeof(ts->flags) + i * 80);
    }
    plat_free_file(data);
    return ok ? 0 : -1;
}

static int region_opaque(const img_t *im, int x0, int y0, int w, int h)
{
    for (int y = 0; y < h; y++) {
        const unsigned char *p =
            im->px + (size_t)(y0 + y) * im->w * 4 + (size_t)x0 * 4;
        for (int x = 0; x < w; x++, p += 4)
            if (p[3] != 255)
                return 0;
    }
    return 1;
}

static void build_opacity(mv_tileset *ts, int index, const img_t *im)
{
    /* Whole-sheet scan is too slow at map load.  Fully opaque sheets get a
     * cheap all-1 map; mixed sheets are classified per 48/24 cell on first
     * use (0 = unknown, 1 = opaque, 2 = mixed). */
    if (im->opaque) {
        memset(ts->op48[index], 1, 1024);
        memset(ts->op24[index], 1, 1024);
    }
}

static int opaque48(mv_tileset *ts, int set, int idx, const img_t *src, int x,
                    int y)
{
    if (idx < 0 || idx >= 1024)
        return 0;
    unsigned char *o = &ts->op48[set][idx];
    if (*o == 0)
        *o = (unsigned char)(region_opaque(src, x, y, MV_TILE, MV_TILE) ? 1 : 2);
    return *o == 1;
}

static int opaque24(mv_tileset *ts, int set, int idx, const img_t *src, int x,
                    int y)
{
    if (idx < 0 || idx >= 1024)
        return 0;
    unsigned char *o = &ts->op24[set][idx];
    if (*o == 0)
        *o = (unsigned char)(region_opaque(src, x, y, MV_TILE / 2, MV_TILE / 2) ? 1 : 2);
    return *o == 1;
}

/* Blit that already knows the source region is fully opaque. */
static void blit_opaque(img_t *dst, const img_t *src, int sx, int sy, int sw,
                        int sh, int dx, int dy)
{
    img_t tmp = *src;
    tmp.opaque = 1;
    img_blit(dst, &tmp, sx, sy, sw, sh, dx, dy);
}

/* Decoded sheets are 1-2.4 MB each and some maps use more of them than the
 * heap can hold, so sheets and character images form one LRU cache.  g_tick is
 * its clock.  A sheet that cannot be loaded is remembered: retrying the decode
 * for every tile of every frame froze the game. */
#define SHEET_RETRY_TICKS 180

void mv_cache_tick(void)
{
    g_tick++;
}

int mv_tileset_retry_due(mv_tileset *ts)
{
    if (!ts->missing)
        return 0;
    for (int i = 0; i < 9; i++)
        if (ts->retry_at[i] && g_tick < ts->retry_at[i])
            return 0;
    ts->missing = 0;
    return 1;
}

img_t *mv_tileset_sheet(mv_tileset *ts, int index)
{
    if (index < 0 || index > 8)
        return NULL;
    ts->used[index] = g_tick;
    if (ts->sheet[index])
        return ts->sheet[index];
    if (!ts->name[index][0] || g_tick < ts->retry_at[index])
        return NULL;
    char png[512];
    snprintf(png, sizeof(png), "%s/img/tilesets/%s.png", ts->game_dir,
             ts->name[index]);
    img_t *im = NULL;
    uint32_t t0 = plat_time_ms();
    if (img_load_png_rows(&im, png, ts->rows[index]) == 0) {
        ts->sheet[index] = im;
        ts->retry_at[index] = 0;
        build_opacity(ts, index, im);
        plat_log("tileset: loaded sheet %d %s %dx%d (%u ms, heap %d KB)",
                 index, ts->name[index], im->w, im->h,
                 (unsigned)(plat_time_ms() - t0), plat_heap_free_kb());
    } else {
        ts->retry_at[index] = g_tick + SHEET_RETRY_TICKS;
        ts->missing = 1;
        plat_log("tileset: sheet %d %s FAILED, heap %d KB", index,
                 ts->name[index], plat_heap_free_kb());
    }
    return ts->sheet[index];
}

static int sheet_index_of(int tile_id)
{
    if (tile_id <= 0 || tile_id >= TILE_ID_MAX)
        return -1;
    if (tile_id < TILE_ID_A5)
        return 5 + tile_id / 256;          /* B C D E */
    if (tile_id < TILE_ID_A1)
        return 4;                          /* A5 */
    /* A1 has 16 autotile kinds, A2 and A3 have 32, A4 has 48. */
    return tile_id < 2816 ? 0 : tile_id < 4352 ? 1 : tile_id < 5888 ? 2 : 3;
}

static void crop_note_tile(mv_tileset *ts, int id)
{
    int set = sheet_index_of(id), rows;
    if (set < 0)
        return;
    if (set >= 4) {                             /* A5, B..E */
        rows = (id % 256 / 8 % 16 + 1) * MV_TILE;
    } else {
        int ty = autokind(id) / 8;
        if (set == 0)
            rows = 12 * MV_TILE;                /* A1 animates over the sheet */
        else if (set == 1)
            rows = (ty - 2 + 1) * 3 * MV_TILE;
        else if (set == 2)
            rows = (ty - 6 + 1) * 2 * MV_TILE;
        else                                    /* A4: 3 + 2 tiles in turn */
            rows = ((ty - 10) / 2 * 5 + (ty % 2 ? 5 : 3)) * MV_TILE;
    }
    if (rows > ts->rows[set])
        ts->rows[set] = rows;
}

void mv_tileset_crop_to_map(mv_tileset *ts, const mv_map *m)
{
    memset(ts->rows, 0, sizeof(ts->rows));
    int n = m->width * m->height * 4;
    for (int i = 0; i < n; i++)
        crop_note_tile(ts, m->data[i]);
    for (int i = 0; i < m->event_count; i++) {
        const mv_event *ev = &m->events[i];
        for (int p = 0; p < ev->page_count; p++) {
            int tile = 0;
            if (mv_page_graphics(m, ev, p, NULL, 0, NULL, NULL, &tile) == 0)
                crop_note_tile(ts, tile);
        }
    }
}

int mv_tileset_load_used(mv_tileset *ts, const mv_map *m)
{
    unsigned used = 0;
    int total = m->width * m->height * 6;
    for (int i = 0; i < total; i++) {
        int idx = sheet_index_of(m->data[i]);
        if (idx >= 0)
            used |= 1u << idx;
    }
    for (int i = 0; i < m->event_count; i++) {
        int idx = sheet_index_of(m->events[i].tile_id);
        if (idx >= 0)
            used |= 1u << idx;
    }
    /* An A2 table tile draws its edge from the A2 sheet only; nothing extra. */
    int loaded = 0;
    for (int i = 0; i < 9; i++) {
        if (used & (1u << i)) {
            if (mv_tileset_sheet(ts, i))
                loaded++;
        }
    }
    plat_log("tileset: %d sheet(s) needed, %d loaded", __builtin_popcount(used),
             loaded);
    return loaded > 0 || !used ? 0 : -1;    /* some maps have no tiles */
}

int mv_tileset_load_area(mv_tileset *ts, const mv_map *m, int x0, int y0,
                         int x1, int y1)
{
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 >= m->width)
        x1 = m->width - 1;
    if (y1 >= m->height)
        y1 = m->height - 1;
    if (x1 < x0 || y1 < y0)
        return -1;
    unsigned used = 0;
    for (int z = 0; z < 6; z++) {
        for (int y = y0; y <= y1; y++) {
            for (int x = x0; x <= x1; x++) {
                int idx = sheet_index_of(
                    m->data[(z * m->height + y) * m->width + x]);
                if (idx >= 0)
                    used |= 1u << idx;
            }
        }
    }
    for (int i = 0; i < m->event_count; i++) {
        const mv_event *ev = &m->events[i];
        if (ev->x < x0 || ev->x > x1 || ev->y < y0 || ev->y > y1)
            continue;
        int idx = sheet_index_of(ev->tile_id);
        if (idx >= 0)
            used |= 1u << idx;
    }
    int loaded = 0;
    for (int i = 0; i < 9; i++) {
        if ((used & (1u << i)) && mv_tileset_sheet(ts, i))
            loaded++;
    }
    plat_log("tileset: area %d..%d,%d..%d needs %d, loaded %d", x0, x1, y0,
             y1, __builtin_popcount(used), loaded);
    return loaded > 0 || !used ? 0 : -1;    /* some maps have no tiles */
}

void mv_tileset_free(mv_tileset *ts)
{
    for (int i = 0; i < 9; i++) {
        if (ts->sheet[i]) {
            img_free(ts->sheet[i]);
            ts->sheet[i] = NULL;
        }
    }
}

/* --- map ---------------------------------------------------------------- */

int mv_map_load(mv_map *m, const char *path)
{
    void *data = NULL;
    int size = 0;
    memset(m, 0, sizeof(*m));

    if (plat_read_file(path, &data, &size) < 0)
        return -1;

    json_doc doc;
    if (json_parse(&doc, (const char *)data, size) < 0) {
        plat_log("map: json parse failed: %s", path);
        plat_free_file(data);
        return -1;
    }

    json_int(&doc, json_get(&doc, 0, "width"), &m->width);
    json_int(&doc, json_get(&doc, 0, "height"), &m->height);
    json_int(&doc, json_get(&doc, 0, "tilesetId"), &m->tileset_id);
    m->parallax[0] = 0;
    json_string(&doc, json_get(&doc, 0, "parallaxName"), m->parallax,
                sizeof(m->parallax));
    int fog = json_get(&doc, 0, "fog");
    m->fog_battle = 0;
    m->fog_n = fog >= 0 ? (json_count(&doc, fog) - 1) / 2 : 0;
    if (m->fog_n > 4)
        m->fog_n = 4;
    if (m->fog_n > 0)
        json_int(&doc, json_at(&doc, fog, 0), &m->fog_battle);
    for (int i = 0; i < m->fog_n; i++) {
        json_int(&doc, json_at(&doc, fog, 1 + i * 2), &m->fog_opacity[i]);
        json_int(&doc, json_at(&doc, fog, 2 + i * 2), &m->fog_zoom[i]);
    }
    int own_back = 0;
    json_int(&doc, json_get(&doc, 0, "specifyBattleback"), &own_back);
    if (own_back) {
        json_string(&doc, json_get(&doc, 0, "battleback1Name"), m->battleback1,
                    sizeof(m->battleback1));
        json_string(&doc, json_get(&doc, 0, "battleback2Name"), m->battleback2,
                    sizeof(m->battleback2));
    }
    json_int(&doc, json_get(&doc, 0, "scrollType"), &m->scroll_type);
    json_string(&doc, json_get(&doc, 0, "displayName"), m->display_name,
                sizeof(m->display_name));

    char epath[512];
    snprintf(epath, sizeof(epath), "%.*s.evb", (int)strlen(path) - 5, path);
    m->evb = evb_load(epath);
    int n = m->width * m->height * 6;
    if (!m->evb || n <= 0 || m->evb->ntiles < n ||
        !(m->data = (int *)calloc((size_t)n, sizeof(int)))) {
        plat_log("map: bad event file or out of memory (%d tiles)", n);
        evb_unref(m->evb);
        m->evb = NULL;
        json_free(&doc);
        plat_free_file(data);
        return -1;
    }
    for (int i = 0; i < n; i++)
        m->data[i] = m->evb->tiles[i];
    for (int i = 0; i < m->evb->nevents && i < MV_MAX_EVENTS; i++) {
        const int32_t *r = m->evb->events[i];
        mv_event *me = &m->events[m->event_count++];
        me->id = r[0];
        me->x = r[1];
        me->y = r[2];
        me->page_count = r[3];
        me->first_page = r[4];
        me->page_index = -1;
        me->mpx = me->x * MV_TILE;
        me->mpy = me->y * MV_TILE;
        me->direction = me->page_dir = 2;
        me->speed = 4;
        me->freq = 6;
        me->opacity = 255;
        m->light_n += m->evb->lights[i][0] > 0;
        int fl = r[3] > 0 ? m->evb->pages[r[4]][PG_FLAGS] : 0;
        me->no_steps = fl >> 5 & 1;
        me->save_loc = fl >> 6 & 1;
    }

    json_int(&doc, json_get(&doc, 0, "disableDashing"), &m->no_dash);
    int steps = json_get(&doc, 0, "steps");
    for (int i = 0; i < 8; i++) {
        int s = json_at(&doc, steps, i);
        m->steps[i].name[0] = 0;
        if (s < 0)
            continue;
        json_string(&doc, json_at(&doc, s, 0), m->steps[i].name,
                    sizeof(m->steps[i].name));
        json_int(&doc, json_at(&doc, s, 1), &m->steps[i].volume);
        json_int(&doc, json_at(&doc, s, 2), &m->steps[i].pitch);
    }

    /* Random-encounter troops (a 301 with troop id 0 uses one of these). */
    int enc = json_get(&doc, 0, "encounterList");
    int en = json_count(&doc, enc);
    m->encounter_count = 0;
    json_int(&doc, json_get(&doc, 0, "encounterStep"), &m->encounter_step);
    for (int i = 0; i < en && m->encounter_count < 16; i++) {
        int o = json_at(&doc, enc, i);
        int t = 0;
        json_int(&doc, json_get(&doc, o, "troopId"), &t);
        if (t > 0)
            m->encounters[m->encounter_count++] = t;
    }

    /* Map autoplay audio. */
    m->bgm_name[0] = 0;
    m->bgs_name[0] = 0;
    json_int(&doc, json_get(&doc, 0, "autoplayBgm"), &m->autoplay_bgm);
    json_int(&doc, json_get(&doc, 0, "autoplayBgs"), &m->autoplay_bgs);
    m->bgm_volume = 90;
    m->bgs_volume = 90;
    int bgm = json_get(&doc, 0, "bgm");
    if (bgm >= 0) {
        json_string(&doc, json_get(&doc, bgm, "name"), m->bgm_name,
                    sizeof(m->bgm_name));
        json_int(&doc, json_get(&doc, bgm, "volume"), &m->bgm_volume);
    }
    int bgs = json_get(&doc, 0, "bgs");
    if (bgs >= 0) {
        json_string(&doc, json_get(&doc, bgs, "name"), m->bgs_name,
                    sizeof(m->bgs_name));
        json_int(&doc, json_get(&doc, bgs, "volume"), &m->bgs_volume);
    }

    json_free(&doc);
    plat_free_file(data);
    return 0;
}

static const int32_t *page_row(const mv_map *m, const mv_event *ev, int page)
{
    return page < 0 || page >= ev->page_count
               ? NULL : m->evb->pages[ev->first_page + page];
}

int mv_page_list(const mv_map *m, const mv_event *ev, int page)
{
    const int32_t *p = page_row(m, ev, page);
    return p ? p[PG_LIST] : -1;
}


int mv_page_info(const mv_map *m, const mv_event *ev, int page, int *trigger,
                 int *priority)
{
    const int32_t *p = page_row(m, ev, page);
    if (!p)
        return -1;
    *trigger = p[PG_TRIGGER];
    *priority = p[PG_PRIO];
    return 0;
}

void mv_page_motion(const mv_map *m, mv_event *ev)
{
    const int32_t *p = page_row(m, ev, ev->page_index);
    if (!ev->rt_forced)
        ev->chase = ev->hunt = ev->ret = ev->alert_witch = 0;
    ev->follower_touch = p ? p[PG_FLAGS] >> 4 & 1 : 0;
    if (!p) {                       /* no page: invisible and passable */
        ev->priority = 0;
        ev->through = 1;
        ev->rt = NULL;
        ev->move_type = 0;
        return;
    }
    ev->priority = p[PG_PRIO];
    ev->pattern = p[PG_PATTERN];
    ev->walk_anime = p[PG_FLAGS] & 1;
    ev->step_anime = p[PG_FLAGS] >> 1 & 1;
    ev->dir_fix = p[PG_FLAGS] >> 2 & 1;
    ev->through = p[PG_FLAGS] >> 3 & 1;
    ev->speed = p[PG_SPEED];
    ev->freq = p[PG_FREQ];
    ev->move_type = p[PG_MOVETYPE];
    ev->stop_count = 0;
    ev->opacity = 255;
    ev->transparent = 0;
    if (ev->rt_forced)
        return;
    ev->rt = NULL;
    ev->rt_i = ev->rt_wait = 0;
    int n = 0;
    const uint32_t *r = p[PG_ROUTE]
        ? evb_arr(m->evb, (uint32_t)p[PG_ROUTE] << 2 | 2, &n) : NULL;
    if (r && n >= 4) {
        ev->rt_repeat = evb_int(r[0]);
        ev->rt_skip = evb_int(r[1]);
        ev->rt = evb_arr(m->evb, r[3], &ev->rt_n);
    }
}


int mv_page_graphics(const mv_map *m, const mv_event *ev, int page,
                     char *sheet, int cap, int *index, int *dir,
                     int *tile_id)
{
    const int32_t *p = page_row(m, ev, page);
    if (!p)
        return -1;
    if (sheet)
        snprintf(sheet, (size_t)cap, "%s", m->evb->strs + p[PG_SHEET]);
    if (index)
        *index = p[PG_INDEX];
    if (dir)
        *dir = p[PG_DIR];
    if (tile_id)
        *tile_id = p[PG_TILE];
    return 0;
}

int mv_page_pick(const mv_map *m, const mv_event *ev, const int *switches,
                 const int *variables, const int *self_switches,
                 const int *items, int (*in_party)(int actor))
{
    const int *self = self_switches + (ev - m->events) * 4;
    for (int page = ev->page_count - 1; page >= 0; page--) {
        const int32_t *p = m->evb->pages[ev->first_page + page];
        if ((!p[PG_SW1] || switches[p[PG_SW1]]) &&
            (!p[PG_SW2] || switches[p[PG_SW2]]) &&
            (!p[PG_VAR] || variables[p[PG_VAR]] >= p[PG_VARVAL]) &&
            (!p[PG_SELF] || self[p[PG_SELF] - 1]) &&
            (!p[PG_ITEM] || items[p[PG_ITEM]] > 0) &&
            (!p[PG_ACTOR] || in_party(p[PG_ACTOR])))
            return page;
    }
    return -1;
}

void mv_map_free(mv_map *m)
{
    free(m->data);
    m->data = NULL;
    m->width = m->height = 0;
    for (int i = 0; i < m->event_count; i++) {
        evb_unref(m->events[i].rt_evb);
        m->events[i].rt_evb = NULL;
    }
    m->event_count = 0;
    evb_unref(m->evb);
    m->evb = NULL;
}



int mv_tile_holes;

/* The tile cache of a map with a parallax starts transparent, so tiles have
 * to be combined with the alpha that is already there. */
static void tile_blit(img_t *dst, const img_t *src, int sx, int sy, int w, int h,
                      int dx, int dy)
{
    if (!mv_tile_holes) {
        img_blit(dst, src, sx, sy, w, h, dx, dy);
        return;
    }
    for (int y = 0; y < h; y++) {
        if (dy + y < 0 || dy + y >= dst->h || sy + y < 0 || sy + y >= src->h)
            continue;
        const uint32_t *s = (const uint32_t *)(const void *)src->px +
                            (size_t)(sy + y) * src->w;
        uint32_t *d = (uint32_t *)(void *)dst->px + (size_t)(dy + y) * dst->w;
        for (int x = 0; x < w; x++) {
            if (dx + x < 0 || dx + x >= dst->w || sx + x < 0 || sx + x >= src->w)
                continue;
            uint32_t c = s[sx + x], o = d[dx + x];
            unsigned a = c >> 24, b = o >> 24;
            if (!a)
                continue;
            if (a == 255 || !b) {
                d[dx + x] = c;
                continue;
            }
            unsigned keep = b * (255 - a) / 255, all = a + keep;
            uint32_t v = (uint32_t)all << 24;
            for (int k = 0; k < 24; k += 8)
                v |= (((c >> k & 255) * a + (o >> k & 255) * keep) / all) << k;
            d[dx + x] = v;
        }
    }
}

static void draw_normal(img_t *dst, mv_tileset *ts, int id, int dx, int dy)
{
    int set = is_a5(id) ? 4 : 5 + id / 256;
    int sx = ((id / 128) % 2 * 8 + id % 8) * MV_TILE;
    int sy = ((id % 256 / 8) % 16) * MV_TILE;
    img_t *src = mv_tileset_sheet(ts, set);
    if (!src)
        return;
    int oi = -1;
    if (sx >= 0 && sy >= 0 && sx + MV_TILE <= src->w &&
        sy + MV_TILE <= src->h)
        oi = (sy / MV_TILE) * 32 + sx / MV_TILE;
    if (opaque48(ts, set, oi, src, sx, sy))
        blit_opaque(dst, src, sx, sy, MV_TILE, MV_TILE, dx, dy);
    else
        tile_blit(dst, src, sx, sy, MV_TILE, MV_TILE, dx, dy);
}

static void draw_autotile(img_t *dst, mv_tileset *ts, int id, int dx,
                          int dy, int frame)
{
    const signed char (*table)[4][2] = FLOOR_AUTOTILE;
    int kind = autokind(id);
    int shape = autoshape(id);
    int tx = kind % 8;
    int ty = kind / 8;
    int bx = 0, by = 0, set = 0, is_table = 0;

    if (is_a1(id)) {
        int water = (int[]){0, 1, 2, 1}[frame % 4];
        set = 0;
        if (kind == 0) {
            bx = water * 2;
            by = 0;
        } else if (kind == 1) {
            bx = water * 2;
            by = 3;
        } else if (kind == 2) {
            bx = 6;
            by = 0;
        } else if (kind == 3) {
            bx = 6;
            by = 3;
        } else {
            bx = (tx / 4) * 8;
            by = ty * 6 + (tx / 2) % 2 * 3;
            if (kind % 2 == 0) {
                bx += water * 2;
            } else {
                bx += 6;
                table = WATERFALL_AUTOTILE;
                by += frame % 3;
            }
        }
    } else if (is_a2(id)) {
        set = 1;
        bx = tx * 2;
        by = (ty - 2) * 3;
        is_table = (ts->flags[id] & 0x80) != 0;
    } else if (is_a3(id)) {
        set = 2;
        bx = tx * 2;
        by = (ty - 6) * 2;
        table = WALL_AUTOTILE;
    } else if (is_a4(id)) {
        set = 3;
        bx = tx * 2;
        by = (int)((ty - 10) * 2.5 + (ty % 2 == 1 ? 0.5 : 0));
        if (ty % 2 == 1)
            table = WALL_AUTOTILE;
    } else {
        return;
    }

    const img_t *src = mv_tileset_sheet(ts, set);
    if (!src || shape < 0 || shape >= 48)
        return;
    int lim = (table == WALL_AUTOTILE) ? 16 : (table == WATERFALL_AUTOTILE) ? 4 : 48;
    if (shape >= lim)
        return;

    int w1 = MV_TILE / 2;
    for (int i = 0; i < 4; i++) {
        int qsx = table[shape][i][0];
        int qsy = table[shape][i][1];
        int sx1 = (bx * 2 + qsx) * w1;
        int sy1 = (by * 2 + qsy) * w1;
        int dx1 = dx + (i % 2) * w1;
        int dy1 = dy + (i / 2) * w1;
        int q1 = -1;
        if (sx1 >= 0 && sy1 >= 0 && sx1 + w1 <= src->w &&
            sy1 + w1 <= src->h)
            q1 = (sy1 / (MV_TILE / 2)) * 32 + sx1 / (MV_TILE / 2);
        if (is_table && (qsy == 1 || qsy == 5)) {
            int qsx2 = qsx, qsy2 = 3;
            if (qsy == 1)
                qsx2 = (int[]){0, 3, 2, 1}[qsx];
            int sx2 = (bx * 2 + qsx2) * w1;
            int sy2 = (by * 2 + qsy2) * w1;
            int q2 = -1;
            if (sx2 >= 0 && sy2 >= 0 && sx2 + w1 <= src->w &&
                sy2 + w1 <= src->h)
                q2 = (sy2 / (MV_TILE / 2)) * 32 + sx2 / (MV_TILE / 2);
            if (opaque24(ts, set, q2, src, sx2, sy2))
                blit_opaque(dst, src, sx2, sy2, w1, w1, dx1, dy1);
            else
                tile_blit(dst, src, sx2, sy2, w1, w1, dx1, dy1);
            if (opaque24(ts, set, q1, src, sx1, sy1))
                blit_opaque(dst, src, sx1, sy1, w1, w1 / 2, dx1,
                            dy1 + w1 / 2);
            else
                tile_blit(dst, src, sx1, sy1, w1, w1 / 2, dx1,
                         dy1 + w1 / 2);
        } else {
            if (opaque24(ts, set, q1, src, sx1, sy1))
                blit_opaque(dst, src, sx1, sy1, w1, w1, dx1, dy1);
            else
                tile_blit(dst, src, sx1, sy1, w1, w1, dx1, dy1);
        }
    }
}

static void draw_table_edge(img_t *dst, mv_tileset *ts, int id, int dx,
                            int dy)
{
    if (!is_a2(id))
        return;
    int kind = autokind(id);
    int shape = autoshape(id);
    if (shape < 0 || shape >= 48)
        return;
    int bx = (kind % 8) * 2;
    int by = (kind / 8 - 2) * 3;
    const img_t *src = mv_tileset_sheet(ts, 1);
    if (!src)
        return;
    int w1 = MV_TILE / 2;
    for (int i = 0; i < 2; i++) {
        int qsx = FLOOR_AUTOTILE[shape][2 + i][0];
        int qsy = FLOOR_AUTOTILE[shape][2 + i][1];
        int sx1 = (bx * 2 + qsx) * w1;
        int sy1 = (by * 2 + qsy) * w1 + w1 / 2;
        int q = -1;
        if (sx1 >= 0 && sy1 >= 0 && sx1 + w1 <= src->w &&
            sy1 + w1 / 2 <= src->h)
            q = (sy1 / (MV_TILE / 2)) * 32 + sx1 / (MV_TILE / 2);
        if (opaque24(ts, 1, q, src, sx1, sy1))
            blit_opaque(dst, src, sx1, sy1, w1, w1 / 2, dx + (i % 2) * w1, dy);
        else
            tile_blit(dst, src, sx1, sy1, w1, w1 / 2, dx + (i % 2) * w1, dy);
    }
}

void mv_draw_tile(img_t *dst, mv_tileset *ts, int id, int dx, int dy,
                  int frame)
{
    if (!is_visible(id))
        return;
    if (is_autotile(id))
        draw_autotile(dst, ts, id, dx, dy, frame);
    else
        draw_normal(dst, ts, id, dx, dy);
}

int mv_map_tile(const mv_map *m, int x, int y, int z)
{
    if (x < 0 || x >= m->width || y < 0 || y >= m->height)
        return 0;
    return m->data[(z * m->height + y) * m->width + x];
}

/* Draws the lower (z<4) or upper (z>=4) pass of one map cell at screen dx,dy. */
static void cell_lower(img_t *dst, const mv_map *m, mv_tileset *ts, int x,
                       int y, int dx, int dy, int frame)
{
    int t0 = mv_map_tile(m, x, y, 0);
    int t1 = mv_map_tile(m, x, y, 1);
    int t2 = mv_map_tile(m, x, y, 2);
    int t3 = mv_map_tile(m, x, y, 3);
    int shadow = mv_map_tile(m, x, y, 4);
    int above = mv_map_tile(m, x, y - 1, 1);

    if (!(ts->flags[t0 & 8191] & 0x10))
        mv_draw_tile(dst, ts, t0, dx, dy, frame);
    if (!(ts->flags[t1 & 8191] & 0x10))
        mv_draw_tile(dst, ts, t1, dx, dy, frame);
    if (shadow & 0x0F) {
        for (int q = 0; q < 4; q++) {
            if (shadow & (1 << q))
                img_fill(dst, dx + (q % 2) * (MV_TILE / 2),
                         dy + (q / 2) * (MV_TILE / 2), MV_TILE / 2, MV_TILE / 2,
                         0x00000080);
        }
    }
    if (is_a2(above) && (ts->flags[above & 8191] & 0x80) &&
        !(is_a2(t1) && (ts->flags[t1 & 8191] & 0x80)) &&
        !(is_a3(t0) || is_a4(t0)))
        draw_table_edge(dst, ts, above, dx, dy);
    if (!(ts->flags[t2 & 8191] & 0x10))
        mv_draw_tile(dst, ts, t2, dx, dy, frame);
    if (!(ts->flags[t3 & 8191] & 0x10))
        mv_draw_tile(dst, ts, t3, dx, dy, frame);
}

static void cell_upper(img_t *dst, const mv_map *m, mv_tileset *ts, int x,
                       int y, int dx, int dy, int frame)
{
    int t0 = mv_map_tile(m, x, y, 0);
    int t1 = mv_map_tile(m, x, y, 1);
    int t2 = mv_map_tile(m, x, y, 2);
    int t3 = mv_map_tile(m, x, y, 3);
    if (ts->flags[t0 & 8191] & 0x10)
        mv_draw_tile(dst, ts, t0, dx, dy, frame);
    if (ts->flags[t1 & 8191] & 0x10)
        mv_draw_tile(dst, ts, t1, dx, dy, frame);
    if (ts->flags[t2 & 8191] & 0x10)
        mv_draw_tile(dst, ts, t2, dx, dy, frame);
    if (ts->flags[t3 & 8191] & 0x10)
        mv_draw_tile(dst, ts, t3, dx, dy, frame);
}

int mv_map_cell_has_anim(const mv_map *m, int x, int y)
{
    for (int z = 0; z < 4; z++)
        if (is_a1(mv_map_tile(m, x, y, z)))
            return 1;
    return 0;
}

void mv_render_cell_lower(img_t *dst, const mv_map *m, mv_tileset *ts,
                          int tx, int ty, int dx, int dy, int frame)
{
    cell_lower(dst, m, ts, tx, ty, dx, dy, frame);
}

void mv_render_map(img_t *dst, const mv_map *m, mv_tileset *ts, int frame)
{
    for (int y = 0; y < m->height; y++)
        for (int x = 0; x < m->width; x++)
            cell_lower(dst, m, ts, x, y, x * MV_TILE, y * MV_TILE, frame);
    for (int y = 0; y < m->height; y++)
        for (int x = 0; x < m->width; x++)
            cell_upper(dst, m, ts, x, y, x * MV_TILE, y * MV_TILE, frame);
}

void mv_render_view_lower(img_t *dst, const mv_map *m, mv_tileset *ts,
                          int camx, int camy, int frame)
{
    int x0 = camx / MV_TILE;
    int y0 = camy / MV_TILE;
    int x1 = (camx + dst->w - 1) / MV_TILE;
    int y1 = (camy + dst->h - 1) / MV_TILE;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            cell_lower(dst, m, ts, x, y, x * MV_TILE - camx, y * MV_TILE - camy,
                       frame);
}

void mv_render_view_upper(img_t *dst, const mv_map *m, mv_tileset *ts,
                          int camx, int camy, int frame)
{
    int x0 = camx / MV_TILE;
    int y0 = camy / MV_TILE;
    int x1 = (camx + dst->w - 1) / MV_TILE;
    int y1 = (camy + dst->h - 1) / MV_TILE;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            cell_upper(dst, m, ts, x, y, x * MV_TILE - camx, y * MV_TILE - camy,
                       frame);
}

int mv_is_counter(const mv_map *m, mv_tileset *ts, int x, int y)
{
    if (x < 0 || y < 0 || x >= m->width || y >= m->height)
        return 0;
    for (int z = 0; z < 4; z++) {
        int t = mv_map_tile(m, x, y, z);
        if (t > 0 && t < 8192 && (ts->flags[t] & 0x80))
            return 1;
    }
    return 0;
}

/* MVP passage test, from Game_Map.checkPassage + Game_Character.isMapPassable. */
int mv_is_passable(const mv_map *m, mv_tileset *ts, int x, int y, int d)
{
    int bit = 1 << (d / 2 - 1);
    /* Tile events first, then the layers from the TOP one down: a wall on
     * layer 3 must win over the walkable floor below it. */
    for (int i = 0; i < m->event_count; i++) {
        const mv_event *ev = &m->events[i];
        if (ev->erased || ev->x != x || ev->y != y || ev->sheet[0] ||
            ev->tile_id <= 0 || ev->tile_id >= 8192 || ev->priority != 0 ||
            ev->through)                /* tileEventsXy: posNt */
            continue;
        int flag = ts->flags[ev->tile_id];
        if (flag & 0x10)
            continue;
        return (flag & bit) == 0;
    }
    for (int z = 3; z >= 0; z--) {
        int t = mv_map_tile(m, x, y, z);
        int flag = (t >= 0 && t < 8192) ? ts->flags[t] : 0;
        if (flag & 0x10)
            continue;
        if ((flag & bit) == 0)
            return 1;
        if ((flag & bit) == bit)
            return 0;
    }
    return 0;
}

/* --- character sheets --------------------------------------------------- */

typedef struct {
    char name[MV_NAME_MAX];
    img_t *img;
    int index;
    unsigned used;
    unsigned retry;   /* tick to try again after running out of memory */
} char_cache_entry;

/* Room for a busy screen plus the party that follows the player. */
#define CHAR_CACHE 20
static char_cache_entry g_chars[CHAR_CACHE];
static int g_char_count;

void mv_char_cache_clear(void)
{
    for (int i = 0; i < g_char_count; i++) {
        if (g_chars[i].img)
            img_free(g_chars[i].img);
        g_chars[i].img = NULL;
        g_chars[i].name[0] = 0;
    }
    g_char_count = 0;
}

/* Drops the image that has not been drawn for the longest time.  Images of the
 * current frame normally stay: evicting those would only decode them again at
 * once.  But the free heap can be split into pieces that are all too small for
 * a sheet; then (must) they go too, which joins the pieces.  That is limited to
 * one round per retry period, so a view that really does not fit cannot make
 * the game decode sheets forever. */
static int cache_reclaim(int must)
{
    static unsigned force_next;
    static int force_left;
    unsigned best = g_tick;
    int sheet = -1, chr = -1;
    for (int i = 0; g_ts && i < 9; i++) {
        if (g_ts->sheet[i] && g_ts->used[i] < best) {
            best = g_ts->used[i];
            sheet = i;
        }
    }
    for (int i = 0; i < g_char_count; i++) {
        if (g_chars[i].img && g_chars[i].used < best) {
            best = g_chars[i].used;
            chr = i;
        }
    }
    if (chr < 0 && sheet < 0 && must && g_ts) {
        if (g_tick >= force_next) {
            force_next = g_tick + SHEET_RETRY_TICKS;
            force_left = 9;
        }
        for (int i = 0; force_left > 0 && sheet < 0 && i < 9; i++)
            if (g_ts->sheet[i])
                sheet = i;
        if (sheet >= 0)
            force_left--;
    }
    if (chr >= 0) {
        plat_log("cache: drop character %s", g_chars[chr].name);
        img_free(g_chars[chr].img);
        memmove(&g_chars[chr], &g_chars[chr + 1],
                sizeof(g_chars[0]) * (size_t)(g_char_count - chr - 1));
        g_char_count--;
        return 1;
    }
    if (sheet >= 0) {
        plat_log("cache: drop sheet %d %s", sheet, g_ts->name[sheet]);
        img_free(g_ts->sheet[sheet]);
        g_ts->sheet[sheet] = NULL;
        return 1;
    }
    return 0;
}

static void char_make_room(void)
{
    if (g_char_count < CHAR_CACHE)
        return;
    int old = 0;
    for (int i = 1; i < g_char_count; i++)
        if (g_chars[i].used < g_chars[old].used)
            old = i;
    if (g_chars[old].img)
        img_free(g_chars[old].img);
    memmove(&g_chars[old], &g_chars[old + 1],
            sizeof(g_chars[0]) * (size_t)(g_char_count - old - 1));
    g_char_count--;
}

/* One character (3 patterns x 4 directions) of a sheet.  A full 8-character
 * sheet takes 0.9 MB decoded, one character 0.1 MB, so prep_psp_assets.py cuts
 * them into img/chars/<sheet>_<index>.png; uncut sheets are cropped here. */
static const img_t *char_sheet(const char *game_dir, const char *name,
                               int index)
{
    int big = 0;
    for (const char *p = name; *p == '!' || *p == '$'; p++)
        big |= *p == '$';
    if (big || index < 0 || index > 7)
        index = 0;
    for (int i = 0; i < g_char_count; i++) {
        char_cache_entry *e = &g_chars[i];
        if (e->index != index || strcmp(e->name, name) != 0)
            continue;
        e->used = g_tick;
        if (e->img || !e->retry || g_tick < e->retry)
            return e->img;
        memmove(e, e + 1, sizeof(*e) * (size_t)(g_char_count - i - 1));
        g_char_count--;      /* there was no memory for it: try again */
        break;
    }
    char path[512];
    img_t *im = NULL;
    int found = 0;
    for (int pass = big; pass < 2 && !im; pass++) {
        if (pass == 0)
            snprintf(path, sizeof(path), "%s/img/chars/%s_%d.png", game_dir,
                     name, index);
        else
            snprintf(path, sizeof(path), "%s/img/characters/%s.png", game_dir,
                     name);
        FILE *f = fopen(path, "rb");
        if (!f)
            continue;
        fclose(f);
        found = 1;
        if (img_load_png(&im, path) < 0)
            im = NULL;
        if (im && pass == 1 && !big) {
            int w = im->w / 4, h = im->h / 2;
            img_t *cut = img_new(w, h);
            for (int y = 0; cut && y < h; y++)
                memcpy(cut->px + (size_t)y * w * 4,
                       im->px + ((size_t)(index / 4 * h + y) * im->w +
                                 index % 4 * w) * 4, (size_t)w * 4);
            img_free(im);
            im = cut;
        }
    }
    if (!im)
        plat_log("character '%s' %d %s", name, index,
                 found ? "FAILED (memory)" : "has no image");
    char_make_room();
    char_cache_entry *e = &g_chars[g_char_count++];
    snprintf(e->name, sizeof(e->name), "%s", name);
    e->img = im;
    e->index = index;
    e->used = g_tick;
    e->retry = !im && found ? g_tick + SHEET_RETRY_TICKS : 0;
    return im;
}

void mv_char_preload(const char *game_dir, const char *sheet, int index)
{
    if (sheet && sheet[0] && g_char_count < CHAR_CACHE)
        char_sheet(game_dir, sheet, index);
}

void mv_draw_actor_px(img_t *dst, const char *game_dir, const char *sheet,
                      int index, int px, int py, int direction, int pattern)
{
    if (!sheet || !sheet[0])
        return;
    const img_t *im = char_sheet(game_dir, sheet, index);
    if (!im)
        return;
    int fw = im->w / 3;
    int fh = im->h / 4;
    int row = direction == 4 ? 1 : direction == 6 ? 2 : direction == 8 ? 3 : 0;
    int dx = px + MV_TILE / 2 - fw / 2;
    /* Game_CharacterBase.shiftY: 6 px up unless it is an object ("!"). */
    int object = sheet[0] == '!' || (sheet[0] == '$' && sheet[1] == '!');
    int dy = py + MV_TILE - fh - (object ? 0 : 4);
    img_blit(dst, im, (pattern % 3) * fw, row * fh, fw, fh, dx, dy);
}

void mv_draw_actor(img_t *dst, const char *game_dir, const char *sheet, int index,
                   int mx, int my, int direction, int pattern)
{
    mv_draw_actor_px(dst, game_dir, sheet, index, mx * MV_TILE, my * MV_TILE,
                     direction, pattern);
}

void mv_draw_event(img_t *dst, const char *game_dir, mv_tileset *ts,
                   const mv_event *ev)
{
    if (ev->sheet[0]) {
        mv_draw_actor(dst, game_dir, ev->sheet, ev->index, ev->x, ev->y,
                      ev->direction, 0);
    } else if (ev->tile_id) {
        mv_draw_tile(dst, ts, ev->tile_id, ev->x * MV_TILE, ev->y * MV_TILE, 0);
    }
}

void mv_draw_events(img_t *dst, const char *game_dir, mv_tileset *ts,
                    const mv_map *m)
{
    int order[MV_MAX_EVENTS];
    int n = m->event_count;
    for (int i = 0; i < n; i++)
        order[i] = i;
    /* insertion sort: at most a few hundred events, and MV only orders by y,x */
    for (int i = 1; i < n; i++) {
        int key = order[i];
        int j = i - 1;
        while (j >= 0) {
            const mv_event *a = &m->events[order[j]];
            const mv_event *b = &m->events[key];
            if (a->y < b->y || (a->y == b->y && a->x <= b->x))
                break;
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }
    for (int i = 0; i < n; i++)
        mv_draw_event(dst, game_dir, ts, &m->events[order[i]]);
}
