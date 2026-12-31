/* MV tile semantics in C: the same constants and quarter-tile tables as the
 * game's js/rpg_core.js (Tilemap._drawNormalTile / _drawAutotile /
 * _drawTableEdge / _paintTiles).
 */
#ifndef MVPSP_MV_H
#define MVPSP_MV_H

#include "image.h"
#include "json.h"
#include "evb.h"

#define MV_TILE 32     /* the art is converted to 2/3 of its size */

#define TILE_ID_B 0
#define TILE_ID_C 256
#define TILE_ID_D 512
#define TILE_ID_E 768
#define TILE_ID_A5 1536
#define TILE_ID_A1 2048
#define TILE_ID_A2 2816
#define TILE_ID_A3 4352
#define TILE_ID_A4 5888
#define TILE_ID_MAX 8192

#define MV_MAX_EVENTS 640
#define MV_MAX_TEXT 512
#define MV_NAME_MAX 80

typedef struct {
    img_t *sheet[9];   /* A1 A2 A3 A4 A5 B C D E, loaded on demand */
    int flags[8192];   /* collision/passage bitfield per tile id */
    /* 1 when a 48x48 cell / 24x24 quadrant of a sheet is fully opaque, so the
     * renderer can use a memcpy instead of per-pixel alpha blending. */
    unsigned char op48[9][1024];
    unsigned char op24[9][1024];
    unsigned used[9];      /* mv_cache_tick() value of the last draw */
    unsigned retry_at[9];  /* a failed load is not retried before this tick */
    int rows[9];           /* pixel rows the map uses (0 = whole sheet) */
    int missing;           /* a needed sheet could not be loaded */
    int tileset_id;
    char game_dir[256];
    char name[9][MV_NAME_MAX];
} mv_tileset;

/* The loops over all events (up to 328, every tick) read the first fields:
 * they and the first letters of sheet[] share one 64 byte cache line. */
typedef struct {
    int erased;        /* command 214: gone until the map reloads */
    int moving;
    int stop_count, rt_forced;
    int chase, hunt, ret;               /* see below */
    int page_index;    /* page chosen for the current game state */
    int move_type, freq;
    int mpx, mpy;      /* pixel position while a move route animates */
    int priority;      /* 0 below, 1 same, 2 above the characters */
    int tile_id;
    char sheet[MV_NAME_MAX];
    int id;
    int x, y;
    int index;
    int direction;
    int first_page;    /* index into the .evb page table */
    int page_count;
    int applied;       /* page_index + 1 whose graphics are in use */
    int page_dir;      /* direction of the last page image */
    int pattern;       /* standing pattern of the page image */
    int step_anime, walk_anime, dir_fix, speed;
    int through;
    /* Current move route: [code, params...] arrays in rt_evb. */
    evb_t *rt_evb;
    const uint32_t *rt;
    int rt_n, rt_i, rt_repeat, rt_skip, rt_wait;
    int opacity, transparent;
    /* YEP_EventChasePlayer: range, sight lock, alert and way back. */
    int alert, alert_witch, ret_wait, sx, sy, sdir, path_wait;
    int follower_touch, no_steps, save_loc, moved;
} __attribute__((aligned(64))) mv_event;

typedef struct {
    int width, height;
    int tileset_id;
    char display_name[64];
    int *data;         /* width*height*6, layer z: (z*h + y)*w + x */
    int scroll_type;
    int event_count;
    char parallax[MV_NAME_MAX];     /* "" = none; fixed to the screen */
    int fog_n, fog_battle;          /* additive fog layers, see draw_fog() */
    int fog_opacity[4], fog_zoom[4];
    char battleback1[MV_NAME_MAX], battleback2[MV_NAME_MAX];
    int light_n;       /* events with a light */
    int no_dash;
    struct { char name[32]; int volume, pitch; } steps[8];  /* by terrain tag */
    mv_event events[MV_MAX_EVENTS];

    int encounter_count;
    int encounters[16];
    int encounter_step;

    /* Map audio (Scene_Map autoplay). */
    int autoplay_bgm, autoplay_bgs;
    char bgm_name[64], bgs_name[64];
    int bgm_volume, bgs_volume;

    evb_t *evb;        /* pages and command lists of the events */
} mv_map;


/* Loads the flags and sheet names of a tileset (no images yet). */
int mv_tileset_load(mv_tileset *ts, const char *game_dir, int tileset_id);

/* Loads the sheets referenced by the map's tiles and events. */
int mv_tileset_load_used(mv_tileset *ts, const mv_map *m);

/* Loads only the sheets used by the cells/events in a tile rectangle.  The
 * rest stay unloaded and are fetched lazily by mv_tileset_sheet() when the
 * camera reaches them, which keeps map-entry decode time proportional to the
 * area around the player instead of the whole map. */
int mv_tileset_load_area(mv_tileset *ts, const mv_map *m, int x0, int y0,
                         int x1, int y1);

/* Finds how many pixel rows of each sheet the map's tiles and events use, so
 * the rest is neither decoded nor kept in memory.  Call before loading. */
void mv_tileset_crop_to_map(mv_tileset *ts, const mv_map *m);

/* Loads one sheet index (0..8) on demand. Returns its image or NULL. */
img_t *mv_tileset_sheet(mv_tileset *ts, int index);

void mv_tileset_free(mv_tileset *ts);

/* Loads a map file (data/MapNNN.json). Returns 0 ok. */
int mv_map_load(mv_map *m, const char *path);

void mv_map_free(mv_map *m);

int mv_map_tile(const mv_map *m, int x, int y, int z);

void mv_draw_tile(img_t *dst, mv_tileset *ts, int tile_id, int dx, int dy,
                  int frame);

/* Draws the lower pass, then the upper pass, like Tilemap._paintTiles. */
void mv_render_map(img_t *dst, const mv_map *m, mv_tileset *ts, int frame);

/* Same, but only the tiles visible in dst at camera (camx,camy). Characters go
 * between the two passes, like MV's z=0 / z=4 layers. */
extern int mv_tile_holes;   /* 1: the lower layer is drawn on transparency */
void mv_render_view_lower(img_t *dst, const mv_map *m, mv_tileset *ts,
                          int camx, int camy, int frame);
void mv_render_view_upper(img_t *dst, const mv_map *m, mv_tileset *ts,
                          int camx, int camy, int frame);

/* MVP passage test for a direction (2 down, 4 left, 6 right, 8 up). */
/* Fills priority, pattern and the animation flags from the event's page. */
void mv_page_motion(const mv_map *m, mv_event *ev);
/* Decodes a character before it is first drawn (map load). */
void mv_char_preload(const char *game_dir, const char *sheet, int index);
int mv_is_counter(const mv_map *m, mv_tileset *ts, int x, int y);
int mv_is_passable(const mv_map *m, mv_tileset *ts, int x, int y, int d);

/* Incremental lower-layer cache helpers: animated (A1) cells and redrawing a
 * single cell at an arbitrary cache offset. */
int mv_map_cell_has_anim(const mv_map *m, int x, int y);
void mv_render_cell_lower(img_t *dst, const mv_map *m, mv_tileset *ts,
                          int tx, int ty, int dx, int dy, int frame);

/* Draws one event graphic (character sheet or tileset graphic). */
void mv_draw_event(img_t *dst, const char *game_dir, mv_tileset *ts,
                   const mv_event *ev);

/* Page access for the interpreter. */
int mv_page_list(const mv_map *m, const mv_event *ev, int page);
int mv_page_info(const mv_map *m, const mv_event *ev, int page, int *trigger,
                 int *priority);
int mv_page_graphics(const mv_map *m, const mv_event *ev, int page,
                     char *sheet, int cap, int *index, int *dir,
                     int *tile_id);
/* Highest page whose conditions are met, -1 when there is none. */
int mv_page_pick(const mv_map *m, const mv_event *ev, const int *switches,
                 const int *variables, const int *self_switches,
                 const int *items, int (*in_party)(int actor));

/* Draws every event graphic, sorted by map y then x (MV sprite order). */
void mv_draw_events(img_t *dst, const char *game_dir, mv_tileset *ts,
                    const mv_map *m);

void mv_draw_actor(img_t *dst, const char *game_dir, const char *sheet, int index,
                   int mx, int my, int direction, int pattern);

/* Frees all cached character sheets (called on map change). */
void mv_char_cache_clear(void);

/* Advances the image caches' clock; call once per drawn frame. */
void mv_cache_tick(void);

/* 1 when a sheet failed to load earlier and its retry time has come: the
 * cached tile layer has holes and should be rendered again. */
int mv_tileset_retry_due(mv_tileset *ts);

/* Same, but with the character's pixel position instead of a tile. */
void mv_draw_actor_px(img_t *dst, const char *game_dir, const char *sheet,
                      int index, int px, int py, int direction, int pattern);

#endif
