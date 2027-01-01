/* Game state for the PoC: map, walkable player, event interpreter state. */
#ifndef MVPSP_GAME_H
#define MVPSP_GAME_H

#include <stdint.h>

#include "json.h"
#include "mv.h"

#define MV_SWITCHES 5000
#define MV_VARIABLES 5000
#define MV_MAX_CHOICES 24      /* HIME_LargeChoices: the Hexen has 19 */
#define MV_MAX_ITEMS 2000
#define MV_MSG_VLINES 64
#define MV_MSG_VLINE_LEN 256
#define MV_SELFSW 4096

typedef struct {
    int map_id;
    int ev_id;
    unsigned char bits;   /* self switches A..D */
} selfsw_t;

typedef struct game {
    mv_map map;
    mv_tileset ts;
    img_t *view;
    int width, height;

    int map_id;
    int px, py;       /* player position in map pixels (tile origin) */
    int tx, ty;       /* target tile while walking */
    int dir;          /* 2 down, 4 left, 6 right, 8 up */
    int pattern;      /* 0..2 walk frame */
    int walk;
    int moving;

    int camx, camy;
    int scroll_x, scroll_y;     /* command 204: camera offset, tile/256 */
    int scroll_dir, scroll_rest, scroll_speed;
    int frame;
    int autorun_cd;
    int enc_steps, enc_target;
    int enc_effect, enc_troop;
    int route_active;           /* the player follows a forced route */
    int ok_wait;            /* ticks an OK press outlives a forced route */
    int step_dash;              /* the step under way is a run */
    mv_event plr;               /* route state and flags of the player */
    int pages_dirty;            /* switches etc. changed: pick pages again */
    int no_dash, no_menu, no_save, no_followers;
    int light_radius, light_fire;
    unsigned char light_on[256];
    char gab[8][128], gab_next[128];
    int gab_n, gab_timer;
    /* GameTime plugin: one game minute per second, tints the map. */
    int time_min, time_hour, time_day, time_week, time_month, time_year;
    int tint_paused;            /* a story tint (223) stops the clock's tint */
    int opt_clock;
    img_t *clock_img;
    int clock_drawn;

    /* Party members walking behind the player (map pixels). */
    struct {
        int fx, fy, tx, ty, dir;
    } fol[3];

    int name_count, name_alpha; /* map name window */
    img_t *mapname_img;
    int icon_key, icon_event, icon_id, icon_loaded;  /* GALV_ActionIndicators */
    img_t *icon_img, *shadow_img, *vis_img;
    char vis_name[32];          /* GALV_VisibilityRange, "" = off */
    char vis_loaded[32];
    int bump_wait;
    /* GALV_JumpAbility: ticks left / in total, start, peak height. */
    int jump_count, jump_total, jump_x, jump_y, jump_peak;
    int names_off;              /* command 281: no map names */
    int completed, ngp_count;   /* GALV_NewGamePlus */
    int title_ngp, title_ngp_gold;
    char msg_name[48];          /* \\n<...> name box */

    int balloon_active, balloon_id, balloon_px, balloon_py, balloon_timer;
    img_t *balloon_img;
    int balloon_img_id;

    int name_active, name_actor, name_len, name_sel, name_prev, name_max;
    char name_buf[32];

    int number_active, number_var, number_digits, number_pos, number_prev;
    int number_digit[8];

    int gameover_active, gameover_timer;
    int timer_on, timer_frames;     /* Game_Timer */
    int credits_n;                  /* lines of the scrolling text, 0 none */
    int start_map, start_x, start_y;

    int title_active, title_sel, title_prev, title_has_save;
    int title_options;          /* PENGATURAN sub-screen on the title */
    int opt_sel, opt_bgm, opt_se;
    int opt_bgs, opt_me;
    int opt_dash;               /* "Lari Cepat": always dash */
    int opt_remember;           /* battle command remember */
    int walk_idle;
    img_t *title_img;
    img_t *title_img2;
    int title_bg;
    char title1_name[64];
    char title2_name[64];
    char title_bgm[64];
    int title_bgm_volume;
    char gameover_me[64];
    int gameover_me_volume;

    char sheet[MV_NAME_MAX];
    int sheet_index;
    char actor_names[48][48];  /* by actor id, for \N[n] */

    int msg_active;
    int msg_page;
    /* Letter by letter output of the page: next line and byte, pen position. */
    int msg_done, msg_line, msg_pos, msg_x, msg_size, msg_pause, msg_fast;
    unsigned msg_color;
    char msg[MV_MAX_TEXT];
    char vlines[MV_MSG_VLINES][MV_MSG_VLINE_LEN];
    int vline_count;
    img_t *msg_img, *choice_img;
    int msg_bg, msg_pos_type, msg_y;    /* command 101: background, position */
    int choice_bg, choice_pos;          /* command 102 */

    /* Message face: 101 parameters plus CustomFaceVariable's \CF[n]. */
    char face_name[MV_NAME_MAX];
    int face_index;
    img_t *face_img;
    char face_img_name[MV_NAME_MAX];
    int face_img_index;
    int choice_active;
    int choice_count;
    int choice_sel;
    int choice_drawn;
    char choices[MV_MAX_CHOICES][64];
    unsigned char choice_off[MV_MAX_CHOICES];   /* HIME_DisabledChoiceConditions */
    int crafted[3][8];          /* YEP_ItemSynthesis: bit per item/weapon/armor */

    int switches[MV_SWITCHES];
    int variables[MV_VARIABLES];
    int self_sw[MV_MAX_EVENTS * 4];
    int gold;

    selfsw_t selfsw[MV_SELFSW];
    int selfsw_n;
    int items[MV_MAX_ITEMS];
    int weapons[MV_MAX_ITEMS];
    int armors[MV_MAX_ITEMS];

    int menu_active;
    int menu_sel;
    int menu_mode;      /* 0 root, 1 items, 2 equip party, 3 equip slot, 4 equip list,
                         * 5 choose who gets the item, 6 skill user, 7 skills,
                         * 8 choose the skill's target */
    int menu_items_sel, menu_item_id, menu_skill_user;
    int menu_equip_party;
    int menu_equip_slot;
    int menu_equip_sel;
    int menu_list[64];
    int menu_list_n;
    int menu_dirty;
    int menu_prev;

    int shop_active;
    int shop_sel;
    int shop_prev;
    int shop_n;
    int shop_type[16];
    int shop_id[16];
    int shop_price[16];
    int window_color;   /* RGBA, follows System.json windowTone and command 138 */
    int fade_alpha;
    int fade_target;
    img_t *menu_img;
    int playtime;
    int play_ticks;             /* 1/60 s towards the next playtime second */

    img_t *fps_img;
    int fps_value;
    int fps_frames;
    uint32_t fps_last;
    int show_fps;
    int fps_prev_buttons;
    int btn_press, btn_repeat;  /* MV Input.isTriggered / isRepeated */
    int call_keys;              /* menu, torch, phase pressed during a step */
    int btn_hold;
    int composed;

    evb_t *ce;                  /* CommonEvents.evb: {id, trigger, switch, 0, list} */

    const char *game_dir;
} game;

int game_init(game *g, const char *game_dir);
void game_update(game *g, int buttons);
void game_draw(game *g);
void game_free(game *g);

extern int gpu_off;
void game_lit_rect(game *g, int x0, int y0, int x1, int y1);
/* Window pixels kept from an earlier frame go there, as they are. */
void game_kept_rect(game *g, int x0, int y0, int x1, int y1);
/* 480x272 pixels, then KEEP_MORE rows, for what does not change between frames;
 * the map's pictures and the battle take turns.  NULL: no memory, no GE. */
#define KEEP_MORE 68
uint32_t *game_keep_page(void);
int game_scene_plain(game *g);          /* only a tone lies over the scene */
extern int keep_check;                  /* test: compare with a new drawing */
void game_perf_update(unsigned us);
void game_gpu_compare(game *g, const char *name);
int game_dump_png(game *g, const char *path);

/* Test helper: renders the visible lower layer from scratch and returns how
 * many pixels differ from the incrementally scrolled tile cache. */
int game_check_tile_cache(game *g);
/* Test helper: writes audit_<map>.bin for the loaded map, 4 bytes per cell:
 * mean R, G, B of the rendered tiles and the passage bits.  tools/audit_maps.py
 * compares it with the original data. */
int game_audit_map(game *g);

/* CustomFaceVariable: variable 1 picks the body, variable 4 the outfit. */
void game_player_refresh(game *g);
void game_player_face_name(game *g, char *out, int cap);
void game_set_face(game *g, const char *name, int index);

/* Used by the event interpreter. */
int game_change_map(game *g, int map_id, int x, int y, int dir);
extern int evt_only;            /* test: the only event with a page, -2 off */
void game_timer_set(game *g, int frames);       /* < 0 stops it */
void game_credits_start(game *g, int speed, int no_fast);
void game_credits_line(game *g, const char *text);
void game_relocate(game *g, int x, int y, int dir);
int game_event_by_id(game *g, int id);
/* GameTime plugin commands. */
void game_time_add(game *g, const char *unit, int n);
void game_time_set(game *g, int hour, int min);
void game_return_to_title(game *g);
/* HIME_PreTitleEvents: map 72 shows the splash and opens the title. */
void game_pretitle(game *g);
/* Command 104: choices from the bag's items of one type; 0 when it is empty.
 * ids[] gets the item of each choice. */
int game_item_choices(game *g, int itype, int *ids);
const char *game_item_name(game *g, int type, int id);
void game_start_balloon(game *g, int px, int py, int id);
/* Forces a move route (parameter word of command 205) on an event or on
 * &g->plr.  Returns 1 when the command waits for it. */
int game_force_route(game *g, mv_event *ev, evb_t *e, uint32_t route);
void game_place_event(game *g, mv_event *ev, int x, int y, int dir);
int game_button_pressed(game *g, const char *name);
void game_change_equip(game *g, int actor, int etype, int id);
void game_open_menu(game *g);
void game_show_gab(game *g);
void game_change_tileset(game *g, int id);
void game_open_name_input(game *g, int actor_id, int max_len);
void game_open_number_input(game *g, int variable_id, int digits);
void game_game_over(game *g);
void game_new_game(game *g);
void game_skip_title(game *g);
void game_refresh_pages(game *g);
void game_pages_forget(void);           /* the next refresh looks at every event */
/* Events of the map that have a parallel page, in order. */
extern short ev_par[MV_MAX_EVENTS];
extern int ev_par_n;
void game_show_message(game *g);
/* Next page of the current message; returns 0 when it is the last page. */
int game_message_advance(game *g);
int game_message_more(game *g);     /* the text has another page */
/* Shows the rest of the page at once. */
void game_message_reveal(game *g);

/* Self switches are stored per map and event, like MV. */
int game_self_switch(game *g, int map_id, int ev_id, int ch);
void game_set_self_switch(game *g, int map_id, int ev_id, int ch, int value);

void game_give_item(game *g, int item_id, int n);
int game_item_count(game *g, int item_id);
void game_give_weapon(game *g, int id, int n);
void game_give_armor(game *g, int id, int n);
int game_weapon_count(game *g, int id);
int game_armor_count(game *g, int id);

/* Command 302: a small buy-only shop. */
void game_open_shop(game *g, int n, const int *types, const int *ids,
                    const int *prices);
int game_shop_price(game *g, int type, int id);

/* Slot 1 on the memory stick next to the EBOOT. */
int game_save(game *g);
int game_load(game *g);

#endif
