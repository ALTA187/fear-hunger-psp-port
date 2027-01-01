/* M4: walkable map on the PSP screen.
 *
 * Buttons: D-pad walks, X (or O) talks to an event in front, HOME quits.
 * If demo.txt exists next to the EBOOT the player walks on its own and two
 * screenshots are dumped, which is how the collision path is tested without
 * a human on the pad.
 */
#include <pspkernel.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game.h"
#include "audio.h"
#include "battle.h"
#include "plat.h"
#include "screen.h"
#include "script.h"
#include "anim.h"
#include "text.h"

PSP_MODULE_INFO("MVPSP PoC", PSP_MODULE_USER, 1, 1);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-2048);

/* Test hook: battlehp.txt = "enemy hp", applied when any battle starts. */
static void battlehp_hook(game *g)
{
    static int was;
    int now = battle_active();
    if (now && !was) {
        FILE *eh = fopen("battlehp.txt", "rb");
        int ei = -1, ehp = 0;
        if (eh) {
            while (fscanf(eh, "%d %d", &ei, &ehp) == 2)
                battle_enemy_set_hp(g, ei, ehp);
            fclose(eh);
        }
    }
    was = now;
}

static int button_code(const char *s);
/* Test hook: autowalk.txt = "map button": on that map the button is held
 * instead of the scripted input, and OK is tapped while a message is up. */
static unsigned autowalk(game *g, unsigned buttons)
{
    static int map = -1, btn, tick;
    if (map == -1) {
        FILE *f = fopen("autowalk.txt", "rb");
        char name[24] = "";
        map = 0;
        if (f) {
            if (fscanf(f, "%d %23s", &map, name) == 2)
                btn = button_code(name);
            fclose(f);
        }
    }
    if (!map || g->map_id != map || g->title_active)
        return buttons;
    tick++;
    if (tick % 60 == 1)
        plat_log("autowalk: at %d,%d", g->px / MV_TILE, g->py / MV_TILE);
    if (g->msg_active || battle_active())
        return tick % 24 < 3 ? PB_OK : 0;
    return btn;
}

static int file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    fclose(f);
    return 1;
}

/* Optional input script: lines "frame button" (up/down/left/right/ok/cancel/
 * start), used to drive the menu and battle from an automated test.  A line
 * "first-last button" holds the button on every frame of that range. */
static int s_frame[256], s_last[256], s_btn[256], s_n;

static int button_code(const char *s)
{
    if (!strcmp(s, "up")) return PB_UP;
    if (!strcmp(s, "down")) return PB_DOWN;
    if (!strcmp(s, "left")) return PB_LEFT;
    if (!strcmp(s, "right")) return PB_RIGHT;
    if (!strcmp(s, "ok")) return PB_OK;
    if (!strcmp(s, "cancel")) return PB_CANCEL;
    if (!strcmp(s, "jump")) return PB_JUMP;
    if (!strcmp(s, "fast")) return PB_R;
    if (!strcmp(s, "start")) return PB_START;
    if (!strcmp(s, "menu")) return PB_MENU;
    if (!strcmp(s, "shift")) return PB_SHIFT;
    if (!strcmp(s, "phase")) return PB_L;
    return 0;
}

static void load_input_script(void)
{
    FILE *f = fopen("input.txt", "rb");
    if (!f)
        f = fopen("titleinput.txt", "rb");
    if (!f)
        return;
    char line[64];
    while (s_n < 256 && fgets(line, sizeof(line), f)) {
        int frame = 0, last = 0;
        char name[24];
        int ok = sscanf(line, "%d-%d %23s", &frame, &last, name) == 3;
        if (!ok) {
            ok = sscanf(line, "%d %23s", &frame, name) == 2;
            last = frame;
        }
        if (ok) {
            s_frame[s_n] = frame;
            s_last[s_n] = last;
            s_btn[s_n] = button_code(name);
            if (s_btn[s_n])
                s_n++;
        }
    }
    fclose(f);
    plat_log("input script: %d press(es)", s_n);
}

/* Debug pictures, only with a dumps.txt: encoding a PNG and writing it to the
 * memory stick stops the game for a good part of a second. */
static int debug_dump(game *g, const char *name)
{
    static int on = -1;
    if (on < 0) {
        FILE *f = fopen("dumps.txt", "rb");
        on = f != NULL;
        if (f)
            fclose(f);
    }
    return on ? game_dump_png(g, name) : -1;
}

/* The rights notice before the splash and the title. It fades in, stays seven
 * seconds and fades out; X, O or START ends it after the first second. The names
 * come from the original's CREDITS_README.txt. */
static void show_copyright(void)
{
    static const struct { short y, size; unsigned rgba; const char *s; } L[] = {
        { 32, 20, 0xE8E0D0FF, "Fear & Hunger" },
        { 54, 13, 0xE8E0D0FF, "\xC2\xA9 Miro Haverinen / Happy Paintings / orange" },
        { 71, 12, 0xA8A098FF, "Graphics, music, writing and design. All rights reserved." },
        { 96, 12, 0xA8A098FF, "Additional music and sounds: Kevin MacLeod, Taira Komori," },
        { 111, 12, 0xA8A098FF, "Loop Loft and freesound.org. Animation: Jay/Janne." },
        { 134, 12, 0xA8A098FF, "Made with RPG Maker MV, developed by KADOKAWA and Yoji Ojima," },
        { 149, 12, 0xA8A098FF, "published by Degica." },
        { 174, 13, 0xC04038FF, "Unofficial PSP port, for personal use only. Not for sale." },
        { 190, 12, 0xA8A098FF, "Not made or endorsed by the original author." },
        { 205, 12, 0xA8A098FF, "Please support the author by buying the original game." },
        { 230, 12, 0xA8A098FF, "PSP porting reference: universal-ps2-recompiler by SandstoneDev" },
        { 245, 12, 0xA8A098FF, "github.com/SandstoneDev/universal-ps2-recompiler" },
    };
    img_t *im = img_new(480, 272);
    if (!im)
        return;
    img_fill(im, 0, 0, 480, 272, 0x000000FF);
    int prev = text_size();
    for (unsigned i = 0; i < sizeof(L) / sizeof(L[0]); i++) {
        text_set_size(L[i].size);
        int w = text_width_fit(L[i].s, 460);
        text_draw_line_fit(im, (480 - w) / 2, L[i].y, L[i].s, L[i].rgba, 460);
    }
    text_set_size(prev);
    if (file_exists("dumps.txt"))
        img_save_png(im, "shot_copyright.png");
    audio_stop_bgm();           /* the title starts it again */
    plat_log("copyright: shown");
    uint32_t t0 = plat_time_ms(), end = 7400;
    int last = plat_buttons();
    int press = file_exists("copyright.txt");      /* test: X now and then */
    for (;;) {
        uint32_t now = plat_time_ms() - t0;
        int b = plat_buttons() | (press && now > 500 && now % 1000 < 100 ? PB_OK : 0);
        if ((b & ~last & (PB_OK | PB_CANCEL | PB_START)) && now > 1000 && now + 400 < end)
            end = now + 400;
        last = b;
        if (now >= end)
            break;
        unsigned a = now < 400 ? now * 256 / 400 : end - now < 400 ? (end - now) * 256 / 400 : 256;
        int stride = 0;
        uint16_t *dst = plat_begin_frame(&stride);
        for (int y = 0; y < 272; y++)
            for (int x = 0; x < 480; x++) {
                const unsigned char *s = im->px + (y * 480 + x) * 4;
                dst[y * stride + x] = (uint16_t)(((s[2] * a >> 11) << 11) |
                                      ((s[1] * a >> 10) << 5) | (s[0] * a >> 11));
            }
        plat_end_frame();
    }
    img_free(im);
    plat_log("copyright: done after %u ms", (unsigned)(plat_time_ms() - t0));
}

int main(void)
{
    static game g;

    plat_init();
    plat_log("== mvpsp M4 walk ==");

    if (game_init(&g, ".") < 0) {
        plat_log("init FAILED");
        goto wait;
    }

    /* titlerun.txt keeps the title screen (and allows input.txt to drive it),
     * so the real title commands can be smoke-tested. */
    int titlerun = file_exists("titlerun.txt"), hooked = titlerun;

    /* Automation hooks bypass the title so existing smoke tests keep their
     * deterministic start.  notitle.txt forces the same for manual tests. */
    if (!titlerun) {
        static const char *AUTO[] = {
            "notitle.txt", "demo.txt", "input.txt", "start.txt", "battle.txt",
            "party.txt", "mapcycle.txt", "audiotest.txt", "bench.txt",
            "weather.txt", "gold.txt", "shop.txt", "name.txt", "balloon.txt",
            "anim.txt", "route.txt", "gameover.txt", "skipname.txt",
            "number.txt", "ffwd.txt", "troopcycle.txt",
            "mapfuzz.txt", "mapview.txt", "evdiff.txt",
        "evtime.txt"
        };
        for (unsigned i = 0; i < sizeof(AUTO) / sizeof(AUTO[0]); i++) {
            if (file_exists(AUTO[i])) {
                game_load(&g);        /* AUTO hooks keep the old boot-load behaviour */
                game_skip_title(&g);
                hooked = 1;
                break;
            }
        }
    }
    if (!hooked || file_exists("copyright.txt"))
        show_copyright();
    if (!hooked || file_exists("splash.txt"))
        game_pretitle(&g);
    int demo = file_exists("demo.txt");
    gpu_off = file_exists("nogpu.txt");
    keep_check = file_exists("keepcheck.txt");
    int menu_demo = 0;
    int fx_demo = 0;
    int color_demo = 0;
    {
        FILE *df = fopen("demo.txt", "rb");
        if (df) {
            int ch = fgetc(df);
            menu_demo = (ch == 'm' || ch == 'M');
            fx_demo = (ch == 'p' || ch == 'P');
            color_demo = (ch == 'c' || ch == 'C');
            fclose(df);
        }
    }
    plat_log("demo mode: %s", demo ? (menu_demo ? "menu" :
             (fx_demo ? "fx" : (color_demo ? "color" : "on"))) : "off");
    load_input_script();

    /* Test hook: ffwd.txt = "ticks [choices to the right]" plays the opening
     * without drawing: OK every 12 ticks, START in the name entry. */
    FILE *fw = fopen("ffwd.txt", "rb");
    if (fw) {
        int ticks = 0, right = 0;
        if (fscanf(fw, "%d %d", &ticks, &right) < 1)
            ticks = 0;
        fclose(fw);
        game_new_game(&g);
        for (int t = 0; t < ticks && g.map_id != 74; t++) {
            int b = t % 12 ? 0 : g.name_active ? PB_START : PB_OK;
            if (t < 90)
                b = t == 60 && right ? PB_RIGHT : 0;
            game_update(&g, b);
        }
        plat_log("ffwd: map %d at (%d,%d)", g.map_id, g.px / MV_TILE,
                 g.py / MV_TILE);
    }

    /* Test hook: troopcycle.txt = "first last ticks" fights the troops without
     * drawing, with random buttons, and logs how each battle ends. */
    FILE *tc = fopen("troopcycle.txt", "rb");
    if (tc) {
        static int sw[MV_SWITCHES], va[MV_VARIABLES];
        int first = 0, last = 0, ticks = 4000, hero = 0, seed = 0;
        fscanf(tc, "%d %d %d %d %d", &first, &last, &ticks, &hero, &seed);
        fclose(tc);
        memcpy(sw, g.switches, sizeof(sw));
        memcpy(va, g.variables, sizeof(va));
        for (int t = first; t <= last; t++) {
            memcpy(g.switches, sw, sizeof(sw));
            memcpy(g.variables, va, sizeof(va));
            /* hero 0: actors 1 to 4 in turn (2 is the girl, who hardly fights) */
            battle_set_party_ids(&g, (int[]){hero ? hero : 1 + t % 4}, 1);
            battle_actor_recover(&g, 0);
            srand((unsigned)(t + seed * 1000));
            if (battle_start(&g, t) < 0)
                continue;
            int n = 0;
            for (; n < ticks && battle_active(); n++) {
                static const int KEYS[] = {PB_OK, PB_OK, PB_OK, PB_OK, PB_DOWN,
                                           PB_LEFT, PB_RIGHT, PB_CANCEL};
                game_update(&g, n % 4 ? 0 : KEYS[rand() % 8]);
            }
            plat_log("troopcycle: %d %s after %d ticks, turn %d, result %d%s, "
                     "mem %d KB", t, battle_active() ? "STILL RUNNING" : "done", n,
                     battle_turn(), battle_last_result(),
                     g.gameover_active ? " game over" : "", plat_heap_free_kb());
            if (battle_active())
                battle_dump();
            battle_abort();
            g.gameover_active = g.title_active = 0;
            g.msg_active = g.choice_active = 0;
        }
        plat_log("troopcycle: end");
    }

    /* Optional debug start: "map x y dir" in start.txt */
    FILE *sf = fopen("start.txt", "rb");
    if (sf) {
        int m = 0, x = 0, y = 0, d = 2;
        if (fscanf(sf, "%d %d %d %d", &m, &x, &y, &d) == 4) {
            plat_log("start.txt: map %d (%d,%d) dir %d", m, x, y, d);
            game_change_map(&g, m, x, y, d);
        }
        fclose(sf);
    }

    /* Test hook: mapfuzz.txt = "first last events": on every map, stands next
     * to that many events and presses random buttons, drawing now and then. */
    FILE *mf = fopen("mapfuzz.txt", "rb");
    if (mf) {
        static int sw[MV_SWITCHES], va[MV_VARIABLES];
        int first = 0, last = 0, tries = 10;
        fscanf(mf, "%d %d %d", &first, &last, &tries);
        fclose(mf);
        memcpy(sw, g.switches, sizeof(sw));
        memcpy(va, g.variables, sizeof(va));
        for (int id = first; id <= last; id++) {
            char path[64];
            snprintf(path, sizeof(path), "data/Map%03d.json", id);
            if (!file_exists(path))
                continue;
            srand((unsigned)id);
            int moved = 0, fights = 0, overs = 0, events = 0;
            uint32_t slow = 0;
            for (int t = 0; t < tries; t++) {
                if (t == 0 || g.map_id != id || g.gameover_active || g.title_active) {
                    battle_abort();
                    script_stop();
                    g.gameover_active = g.title_active = g.menu_active = 0;
                    g.shop_active = g.name_active = g.number_active = 0;
                    g.msg_active = g.choice_active = 0;
                    memcpy(g.switches, sw, sizeof(sw));
                    memcpy(g.variables, va, sizeof(va));
                    battle_set_party_ids(&g, (int[]){1 + id % 4}, 1);
                    if (game_change_map(&g, id, 1, 1, 2) < 0) {
                        plat_log("mapfuzz: %d CANNOT LOAD", id);
                        break;
                    }
                    events = g.map.event_count;
                }
                if (events && !script_active() && !battle_active()) {
                    const mv_event *e = &g.map.events[rand() % events];
                    g.px = e->x * MV_TILE;
                    g.py = (e->y + 1 < g.map.height ? e->y + 1 : e->y) * MV_TILE;
                    g.moving = 0;
                    g.dir = 8;
                }
                for (int n = 0; n < 150; n++) {
                    static const int KEYS[] = {PB_OK, PB_OK, PB_UP, PB_DOWN,
                                               PB_LEFT, PB_RIGHT, PB_OK, PB_CANCEL};
                    int was = battle_active();
                    game_update(&g, n % 6 > 2 ? 0 : KEYS[(rand() >> 4) % 8]);
                    fights += !was && battle_active();
                    if (g.gameover_active || g.title_active) {
                        overs++;
                        break;
                    }
                    if (n == 100) {
                        uint32_t t1 = plat_time_ms();
                        game_draw(&g);
                        if (plat_time_ms() - t1 > slow)
                            slow = plat_time_ms() - t1;
                    }
                }
                moved += g.map_id != id;
            }
            plat_log("mapfuzz: %d ok, %d events, left %d, fights %d, over %d, "
                     "draw max %u ms, mem %d KB", id, events, moved, fights, overs,
                     (unsigned)slow, plat_heap_free_kb());
        }
        plat_log("mapfuzz: end");
    }

    if (file_exists("evtime.txt"))
        script_evtime(&g);
    if (file_exists("fight.txt"))
        battle_fight_test(&g);
    if (file_exists("ai.txt"))
        battle_ai_test(&g);
    if (file_exists("status.txt"))
        battle_status_test(&g);
    if (file_exists("damage.txt"))
        battle_damage_test(&g);
    if (file_exists("doors.txt"))
        script_doors(&g);
    if (file_exists("evdiff.txt"))
        script_evdiff(&g);

    /* Test hook: event.txt = "id frame" starts that event of the map. */
    int ev_id = 0, ev_frame = 0;
    FILE *evf = fopen("event.txt", "rb");
    if (evf) {
        fscanf(evf, "%d %d", &ev_id, &ev_frame);
        fclose(evf);
    }

    if (demo) {
        if (menu_demo) {
            /* nothing */
        }
    }

    if (file_exists("audiotest.txt")) {
        plat_log("audio test: bgm Theme1 + se Chest1 + bgs Storm2");
        audio_play_bgm("Theme1", 80);
        audio_play_se("Chest1", 90);
        audio_play_bgs("Storm2", 90);
    }

    /* Test hook: switches.txt = "ids ..." turned on before the first frame. */
    FILE *swf = fopen("switches.txt", "rb");
    if (swf) {
        int id;
        while (fscanf(swf, "%d", &id) == 1)
            if (id > 0 && id < MV_SWITCHES)
                g.switches[id] = 1;
        fclose(swf);
        game_refresh_pages(&g);
    }

    /* Test hook: party.txt = "actor ids..." builds the party without a battle. */
    FILE *pt = fopen("party.txt", "rb");
    if (pt) {
        int ids[8], n = 0;
        while (n < 8 && fscanf(pt, "%d", &ids[n]) == 1)
            n++;
        fclose(pt);
        if (n > 0) {
            battle_set_party_ids(&g, ids, n);
            plat_log("party.txt: %d actor(s)", n);
        }
    }

    if (color_demo) {
        snprintf(g.msg, sizeof(g.msg),
                 "\\C[1]Biru tetap biru sampai kode berikut. "
                 "\\C[2]Merah tetap merah.\\C[0] Putih lagi, "
                 "\\C[6]kuning \\C[10]merah tua.");
        g.msg_active = 1;
        game_show_message(&g);
        plat_log("color demo: message with \\C[] codes");
    }

    /* Test hook: weather.txt = "type power" sets the weather immediately. */
    FILE *wf = fopen("weather.txt", "rb");
    if (wf) {
        char type[16];
        int power = 0;
        if (fscanf(wf, "%15s %d", type, &power) == 2) {
            screen_change_weather(type, power, 0);
            plat_log("weather.txt: %s power %d", type, power);
        }
        fclose(wf);
    }

    /* Test hook: gold.txt = starting gold. */
    FILE *gf = fopen("gold.txt", "rb");
    if (gf) {
        int gold = 0;
        if (fscanf(gf, "%d", &gold) == 1) {
            g.gold = gold;
            plat_log("gold.txt: %d", gold);
        }
        fclose(gf);
    }

    /* Test hook: shop.txt = type id price groups, opens a shop at boot. */
    FILE *shf = fopen("shop.txt", "rb");
    if (shf) {
        int types[16], ids[16], prices[16], n = 0;
        int t, id, price;
        while (n < 16 && fscanf(shf, "%d %d %d", &t, &id, &price) == 3) {
            types[n] = t;
            ids[n] = id;
            prices[n] = price;
            n++;
        }
        fclose(shf);
        if (n > 0) {
            game_open_shop(&g, n, types, ids, prices);
            plat_log("shop.txt: %d goods", n);
        }
    }

    /* Test hook: name.txt = "actor maxlen" opens the name entry screen. */
    FILE *nf = fopen("name.txt", "rb");
    if (nf) {
        int actor = 1, max_len = 14;
        if (fscanf(nf, "%d %d", &actor, &max_len) >= 1) {
            game_open_name_input(&g, actor, max_len);
            plat_log("name.txt: actor %d max %d", actor, max_len);
        }
        fclose(nf);
    }

    /* Test hook: number.txt = "variable digits" opens the number entry. */
    FILE *numf = fopen("number.txt", "rb");
    if (numf) {
        int var = 1, digits = 1;
        if (fscanf(numf, "%d %d", &var, &digits) >= 1) {
            game_open_number_input(&g, var, digits);
            plat_log("number.txt: var %d digits %d", var, digits);
        }
        fclose(numf);
    }

    /* Test hook: balloon.txt = balloon id (1..8) above the player. */
    FILE *bf = fopen("balloon.txt", "rb");
    if (bf) {
        int id = 0;
        if (fscanf(bf, "%d", &id) == 1) {
            game_start_balloon(&g, g.px, g.py, id);
            plat_log("balloon.txt: id %d", id);
        }
        fclose(bf);
    }

    /* Test hook: tint.txt = "r g b gray frame duration". */
    int tint[6] = { 0 };
    FILE *tnf = fopen("tint.txt", "rb");
    if (tnf) {
        if (fscanf(tnf, "%d %d %d %d %d %d", &tint[0], &tint[1], &tint[2], &tint[3],
                   &tint[4], &tint[5]) != 6)
            tint[4] = 0;
        fclose(tnf);
    }

    /* Test hook: anim.txt = "id [start_frame]", played above the player. */
    int anim_test_id = 0, anim_test_frame = 0, anim_played = 0;
    FILE *af = fopen("anim.txt", "rb");
    if (af) {
        if (fscanf(af, "%d %d", &anim_test_id, &anim_test_frame) >= 1)
            plat_log("anim.txt: id %d at frame %d", anim_test_id,
                     anim_test_frame);
        fclose(af);
    }

    /* Test hook: items.txt = "id count ..." put in the bag; hurt.txt = HP lost
     * by the whole party (never below 1). */
    FILE *itf = fopen("items.txt", "rb");
    if (itf) {
        int id = 0, count = 0;
        while (fscanf(itf, "%d %d", &id, &count) == 2)
            game_give_item(&g, id, count);
        fclose(itf);
    }
    itf = fopen("hurt.txt", "rb");
    if (itf) {
        int lost = 0;
        if (fscanf(itf, "%d", &lost) == 1)
            battle_party_change_hp(&g, 0, -lost, 0);
        fclose(itf);
    }

    /* Test hook: clock.txt = "hour minute" of the day/night clock. */
    itf = fopen("clock.txt", "rb");
    if (itf) {
        int hour = 0, min = 0;
        if (fscanf(itf, "%d %d", &hour, &min) >= 1)
            game_time_set(&g, hour, min);
        fclose(itf);
    }

    /* Test hook: audit.txt = map ids to write as audit_<map>.bin. */
    itf = fopen("audit.txt", "rb");
    if (itf) {
        int id = 0;
        while (fscanf(itf, "%d", &id) == 1)
            if (game_change_map(&g, id, 0, 0, 2) < 0 || game_audit_map(&g) < 0)
                plat_log("audit: map %d FAILED", id);
        fclose(itf);
        plat_log("audit: complete");
    }

    /* Test hook: torch.txt = "radius" lights the player's torch. */
    FILE *tof = fopen("torch.txt", "rb");
    if (tof) {
        if (fscanf(tof, "%d", &g.light_radius) == 1)
            g.light_fire = 1;
        g.plr.transparent = 0;
        g.plr.opacity = 255;
        fclose(tof);
    }

    /* Test hook: rec.txt = "first last" saves every drawn frame as rec_<n>.png with
     * exactly four updates between two, i.e. a steady 15 pictures a second. */
    int rec_a = 0, rec_b = -1;
    FILE *rcf = fopen("rec.txt", "rb");
    if (rcf) {
        if (fscanf(rcf, "%d %d", &rec_a, &rec_b) != 2)
            rec_b = -1;
        fclose(rcf);
    }
    /* Test hook: shots.txt = frame numbers to save as shot_<frame>.png. */
    int shot_at[16], shot_n = 0;
    FILE *shots = fopen("shots.txt", "rb");
    if (shots) {
        while (shot_n < 16 && fscanf(shots, "%d", &shot_at[shot_n]) == 1)
            shot_n++;
        fclose(shots);
    }

    /* Test hook: gameover.txt triggers the Game Over screen at boot. */
    if (file_exists("gameover.txt")) {
        plat_log("gameover.txt: forcing game over");
        game_game_over(&g);
    }

    /* Test hook: battle.txt = "troop [actor ids...]" starts a battle at once. */
    FILE *bt = fopen("battle.txt", "rb");
    if (bt) {
        int troop = 0, ids[8], n = 0;
        if (fscanf(bt, "%d", &troop) == 1) {
            while (n < 8 && fscanf(bt, "%d", &ids[n]) == 1)
                n++;
        }
        fclose(bt);
        if (n > 0)
            battle_set_party_ids(&g, ids, n);
        /* Test stock so the Item command can be exercised. */
        g.items[1] = 5;
        g.items[4] = 2;
        if (troop > 0) {
            plat_log("battle.txt: troop %d party %d", troop, n);
            battle_start(&g, troop);
            if (file_exists("lowhp.txt")) {
                battle_party_change_hp(&g, 0, -9999, 0);
                plat_log("lowhp.txt: party at 1 HP");
            }
        }
    }

    /* Test hook: encounter.txt = optional troop id; plays the encounter
     * transition and then starts that random battle. */
    FILE *ef = fopen("encounter.txt", "rb");
    if (ef) {
        int troop = 0;
        if (fscanf(ef, "%d", &troop) != 1)
            troop = 0;
        fclose(ef);
        if (troop <= 0 && g.map.encounter_count > 0)
            troop = g.map.encounters[0];
        if (troop > 0) {
            g.enc_effect = 60;
            g.enc_troop = troop;
            audio_play_sys(SYS_BATTLE_START);
            /* map BGM keeps playing until battle_play_bgm() at frame 30 */
            plat_log("encounter.txt: troop %d, transition start", troop);
        }
    }

    /* Test hook: shop.txt opens a small sample shop. */
    if (file_exists("shop.txt")) {
        int types[4] = {0, 0, 1, 2};
        int ids[4] = {1, 2, 1, 1};
        int prices[4] = {0, 0, 0, 0};
        game_open_shop(&g, 4, types, ids, prices);
        plat_log("shop.txt: sample shop opened");
    }

    /* Test hook: mapcycle.txt = map ids to load every 90 frames. */
    int cycle_ids[80], cycle_n = 0, cycle_i = 0, cycle_last = -1;
    FILE *cf = fopen("mapcycle.txt", "rb");
    if (cf) {
        while (cycle_n < 80 && fscanf(cf, "%d", &cycle_ids[cycle_n]) == 1)
            cycle_n++;
        fclose(cf);
        plat_log("mapcycle: %d map(s)", cycle_n);
    }

    /* Test hook: mapview.txt = "map x y" lines: shows each place for 40 frames
     * while the camera drifts, checks the tile cache, times the drawing and
     * dumps shot_<n>.png. */
    int mvw[48][3], mvw_n = 0;
    unsigned mvw_us = 0, mvw_v = 0;
    FILE *vf = fopen("mapview.txt", "rb");
    if (vf) {
        while (mvw_n < 48 && fscanf(vf, "%d %d %d", &mvw[mvw_n][0],
                                    &mvw[mvw_n][1], &mvw[mvw_n][2]) == 3)
            mvw_n++;
        fclose(vf);
    }

    /* Test hook: tour.txt = "first_frame interval step [row0 row1]" moves the player over
     * the whole map on a grid (no collision, no reload), so every tile sheet
     * gets drawn and the tile cache scrolls/rebuilds everywhere.  Each stop
     * is compared with a from-scratch render. */
    int tour_first = 0, tour_every = 0, tour_step = 0, tour_i = -1;
    int tour_r0 = 0, tour_r1 = 9999, tour_bad = 0;
    unsigned tour_max = 0, tour_slow = 0;
    FILE *tf = fopen("tour.txt", "rb");
    if (tf) {
        if (fscanf(tf, "%d %d %d %d %d", &tour_first, &tour_every, &tour_step,
                   &tour_r0, &tour_r1) < 3 ||
            tour_every < 1 || tour_step < 1)
            tour_every = 0;
        fclose(tf);
        plat_log("tour.txt: from %d every %d step %d", tour_first, tour_every,
                 tour_step);
    }

    uint32_t t0 = plat_time_ms();
    uint32_t last = t0;
    int acc = 0;
    int pending_press = 0;
    int frames = 0;
    int dumped = 0, dumped2 = 0;
    int msg_dumped = 0, battle_dumped = 0, action_dumped = 0, enc_dumped = 0;
    int bench = file_exists("bench.txt");
    extern int pages_check, pages_wrong, pages_kept;
    pages_check = file_exists("pagecheck.txt");

    for (;;) {
        if (ev_id && frames >= ev_frame && !script_active()) {
            int at = game_event_by_id(&g, ev_id);
            if (at >= 0 && g.map.events[at].page_index < 0)
                g.map.events[at].page_index = 0;    /* whatever its conditions */
            plat_log("event.txt: %d -> %d", ev_id, script_start_event(&g, at));
            ev_id = 0;
        }
        int phys = plat_buttons();
        if (s_n && phys) {              /* a scripted test must run undisturbed */
            static int said;
            if (said++ < 20)
                plat_log("TEST DISTURBED: pad %x at frame %d", (unsigned)phys, frames);
        }
        /* SELECT does nothing: HOME leaves the game, and nothing is saved here. */

        int press_bits = 0;
        int scripted = 0;
        for (int i = 0; i < s_n; i++) {
            if (frames >= s_frame[i] && frames <= s_last[i]) {
                if (s_last[i] > s_frame[i])
                    phys |= s_btn[i];           /* held, like a finger */
                else
                    press_bits |= s_btn[i];
                scripted = 1;
            }
        }

        if (titlerun && s_n == 0 && g.title_active && frames == 60) {
            press_bits = PB_OK;
        } else if (color_demo) {
            press_bits = 0;
        } else if (fx_demo) {
            if (frames == 20) {
                screen_show_picture(1, "Medieval", 1, 240, 136, 44, 44, 255, 0);
                screen_change_weather("snow", 9, 0);
                plat_log("fx demo: picture + snow");
            }
            if (frames == 30) {
                screen_start_flash(255, 255, 255, 170, 30);
                screen_start_shake(6, 6, 30);
                plat_log("fx demo: flash + shake");
            }
            if (frames == 60) {
                mv_tone t = {40, -20, 30, 60};
                g.tint_paused = 1;
                screen_start_tint(&t, 60);
                plat_log("fx demo: tint");
            }
            press_bits = 0;
        } else if (!scripted && demo && menu_demo) {
            if (frames == 30)
                press_bits = PB_START;  /* open the menu */
            else if (frames == 60 || frames == 70)
                press_bits = PB_DOWN;   /* Items -> Equip -> Save */
            else if (frames == 100)
                press_bits = PB_OK;     /* save */
        } else if (!scripted && demo) {
            if (frames == 30)
                press_bits = PB_OK;     /* talk to the event in front */
            else if (frames > 40 && (frames % 25) == 0)
                press_bits = PB_OK;     /* messages, commands, battle */
        }

        /* Fixed 60 Hz game logic: MV waits are in 1/60 s, so a slow renderer
         * must not stretch a 300-frame wait into half a minute of black screen.
         * Physical buttons apply to every tick; scripted/demo presses only to
         * the first tick, so edge-triggered menus still see one press. */
        pending_press |= press_bits;
        if (tint[4] && frames == tint[4]) {
            mv_tone to = { tint[0], tint[1], tint[2], tint[3] };
            screen_start_tint(&to, tint[5]);
        }
        if (anim_test_id && !anim_played && frames == anim_test_frame) {
            anim_start(&g, anim_test_id, g.px + MV_TILE / 2, g.py + MV_TILE);
            anim_played = 1;
            plat_log("anim.txt: started id %d", anim_test_id);
        }
        if (cycle_n && cycle_i < cycle_n && frames > 30 &&
            frames % 30 == 0) {
            script_stop();
            game_change_map(&g, cycle_ids[cycle_i++ % cycle_n], 10, 10, 2);
            cycle_last = frames;
        }
        if (cycle_n && cycle_i >= cycle_n && cycle_last >= 0 &&
            frames > cycle_last + 60)
            break;
        if (mvw_n) {
            int i = frames / 40, k = frames % 40;
            if (i >= mvw_n)
                break;
            script_stop();
            if (k == 0) {
                game_change_map(&g, mvw[i][0], mvw[i][1], mvw[i][2], 2);
                mvw_us = 0;
            } else if (k > 14) {
                g.px += i & 1 ? 0 : 3;
                g.py += i & 1 ? 3 : 0;
            }
            mv_tone none = {0, 0, 0, 0};
            if (k == 0)
                screen_start_tint(&none, 0);
            screen_change_weather("none", 0, 0);
            for (int p = 1; p <= 100; p++)
                screen_erase_picture(p);
            g.fade_alpha = 0;
        }
        if (tour_every && frames >= tour_first && !g.title_active &&
            !battle_active() && !g.moving &&
            (frames - tour_first) % tour_every == 0) {
            int cols = (g.map.width + tour_step - 1) / tour_step;
            int rows = (g.map.height + tour_step - 1) / tour_step;
            if (tour_i < 0)
                tour_i = tour_r0 * cols;
            else {
                int bad = game_check_tile_cache(&g);
                if (bad && tour_bad++ < 10)
                    plat_log("tour: CACHE MISMATCH %d px at stop %d", bad,
                             tour_i - 1);
            }
            if (tour_i < cols * rows && tour_i / cols <= tour_r1) {
                int row = tour_i / cols, col = tour_i % cols;
                if (row & 1)
                    col = cols - 1 - col;   /* snake: mostly 1-step scrolls */
                g.px = col * tour_step * MV_TILE;
                g.py = row * tour_step * MV_TILE;
                if (tour_i % cols == 0)
                    plat_log("tour: row %d/%d at %d,%d frame %d", row + 1, rows,
                             col * tour_step, row * tour_step, frames);
                tour_i++;
            } else {
                plat_log("tour: complete, frame %d, mismatches %d, worst draw"
                         " %u ms, %u draws over 100 ms", frames, tour_bad,
                         tour_max / 1000, tour_slow);
                break;
            }
        }
        uint32_t now = plat_time_ms();
        uint32_t dt = now - last;
        last = now;
        if (dt > 200)
            dt = 200;
        acc += (int)dt;
        if (frames <= rec_b)
            acc = 64;

        int steps = 0;
        uint32_t u0 = plat_time_us();
        while (acc >= 16 && steps < 8) {
            game_update(&g, autowalk(&g, phys | pending_press));
            pending_press = 0;
            acc -= 16;
            steps++;
        }
        if (steps == 8 && acc > 16)
            acc = 16;   /* do not spiral if the renderer is very slow */
        uint32_t u1 = plat_time_us();
        game_perf_update(u1 - u0);

        battlehp_hook(&g);
        int early = frames < 3 || (frames < 1800 && frames % 60 == 0);
        if (early)
            plat_log("frame %d: updated, heap %d KB", frames, plat_heap_free_kb());
        game_draw(&g);
        if (early)
            plat_log("frame %d: drawn", frames);
        uint32_t u2 = plat_time_us();
        if (tour_i >= 0) {
            if (u2 - u1 > tour_max)
                tour_max = u2 - u1;
            if (u2 - u1 > 100000)
                tour_slow++;
        }
        if (mvw_n && frames % 40 > 14)
            mvw_us += u2 - u1;
        if (mvw_n && frames % 40 == 39) {
            char name[32];
            snprintf(name, sizeof(name), "shot_%d.png", frames / 40);
            plat_log("mapview: map %d, fog %d, parallax '%s', cache diff %d, draw %u us",
                     g.map_id, g.map.fog_n, g.map.parallax,
                     game_check_tile_cache(&g), mvw_us / 25);
            plat_log("mapview: work %u us", (mvw_us - (plat_vblank_us() - mvw_v)) / 25);
            debug_dump(&g, name);
            if (file_exists("gpucmp.txt")) {
                snprintf(name, sizeof(name), "m%d", frames / 40);
                game_gpu_compare(&g, name);
            }
        }
        if (mvw_n && frames % 40 == 14)
            mvw_v = plat_vblank_us();
        frames++;
        if (pages_check && frames % 300 == 0)
            plat_log("pagecheck: map %d, %d refreshes kept, %d pages wrong", g.map_id,
                     pages_kept, pages_wrong);

        static unsigned b_upd, b_draw, b_n, b_wait;
        b_upd += u1 - u0;
        b_draw += u2 - u1;
        b_n++;

        if (bench && frames % 60 == 0) {
            uint32_t el = plat_time_ms() - t0;
            if (el) {
                int f100 = (int)((unsigned)frames * 100000u / el);
                plat_log("bench: %d frames, %u ms, %d.%02d fps, update %u us, draw %u us, work %u us",
                         frames, (unsigned)el, f100 / 100, f100 % 100,
                         b_upd / b_n, b_draw / b_n,
                         (b_draw - (plat_vblank_us() - b_wait)) / b_n);
                b_wait = plat_vblank_us();
                b_upd = b_draw = b_n = 0;
            }
        }

        if (anim_test_id && anim_played &&
            frames == anim_test_frame + 2) {
            if (debug_dump(&g, "view_anim.png") == 0)
                plat_log("dumped view_anim.png");
        }
        if (frames >= rec_a && frames <= rec_b) {
            char name[32];
            snprintf(name, sizeof(name), "rec_%04d.png", frames);
            game_dump_png(&g, name);
            if (frames == rec_b)
                plat_log("rec: end");
        }
        for (int i = 0; i < shot_n; i++) {
            if (frames == shot_at[i]) {
                char name[32];
                if (file_exists("gpucmp.txt")) {
                    snprintf(name, sizeof(name), "f%d", frames);
                    game_gpu_compare(&g, name);
                    continue;
                }
                snprintf(name, sizeof(name), "shot_%d.png", frames);
                game_dump_png(&g, name);
                plat_log("shots: %d", frames);
            }
        }
        if (!dumped && frames == 40) {
            if (debug_dump(&g, "view.png") == 0)
                plat_log("dumped view.png");
            dumped = 1;
        }
        if (!msg_dumped && frames > 50 && g.msg_active) {
            if (debug_dump(&g, "view_msg.png") == 0)
                plat_log("dumped view_msg.png");
            msg_dumped = 1;
        }
        if (frames == 300) {
            if (debug_dump(&g, "view_late.png") == 0)
                plat_log("dumped view_late.png");
        }
        if (s_n && frames == 25) {
            if (debug_dump(&g, "view_skill.png") == 0)
                plat_log("dumped view_skill.png");
        }
        if (battle_active() && !battle_dumped && frames > 90) {
            if (debug_dump(&g, "view_battle.png") == 0)
                plat_log("dumped view_battle.png");
            battle_dumped = 1;
        }
        if (battle_active() && battle_phase() != 0 && !action_dumped) {
            if (debug_dump(&g, "view_action.png") == 0)
                plat_log("dumped view_action.png");
            action_dumped = 1;
        }
        if (g.enc_effect > 0 && !enc_dumped && frames >= 10) {
            if (debug_dump(&g, "view_enc.png") == 0)
                plat_log("dumped view_enc.png");
            enc_dumped = 1;
        }
        if (demo && frames == 90) {
            if (debug_dump(&g, "view2.png") == 0)
                plat_log("dumped view2.png");
        }
        if (demo && frames == 200) {
            if (debug_dump(&g, "view3.png") == 0)
                plat_log("dumped view3.png");
        }
        if (fx_demo && frames == 130) {
            if (debug_dump(&g, "view3.png") == 0)
                plat_log("dumped view3.png");
        }
        if (demo && frames == (menu_demo ? 110 : (fx_demo ? 150 : (color_demo ? 80 : 420)))) {
            if (debug_dump(&g, "view4.png") == 0)
                plat_log("dumped view4.png");
            dumped2 = 1;
            break;
        }
        if (hooked && plat_time_ms() - t0 > 900000)      /* tests only */
            break;
    }

    plat_log("frames %d in %u ms (player %d,%d)", frames,
             (unsigned)(plat_time_ms() - t0), g.px / MV_TILE, g.py / MV_TILE);
    (void)dumped2;

    game_free(&g);

wait:
    plat_log("done; X to exit");
    uint32_t tw = plat_time_ms();
    for (;;) {
        if (plat_buttons() & PB_OK)
            break;
        if (plat_time_ms() - tw > 5000)
            break;
        plat_vblank();
    }
    plat_exit();
    return 0;
}
