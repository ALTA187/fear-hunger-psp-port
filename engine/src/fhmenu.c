/* The game's menu as its plugins make it (YEP_MainMenuManager, GALV_BustMenu,
 * ARP_CommandIcons, YEP_ItemSynthesis, YEP_StatusMenuCore) and the item
 * tables.  Included by game.c. */

#define MENU_FONT 12
#define COL_SEL 0xFFFFFFFFu
#define COL_TXT 0xFFFFFFFFu
#define COL_OFF 0xA0A0A0FFu
#define COL_SYS 0x6580A0FFu
#define COL_UP 0x81FE84FFu
#define COL_DOWN 0xC57F89FFu

enum { DB_ITEM, DB_WEAPON, DB_ARMOR, DB_SKILL, DB_STATE, DB_N };
#define MAX_REC 8
typedef struct {
    short icon, etype, sub;     /* sub: weapon / armor type, item type */
    int price;
    int params[8];
    short rec[MAX_REC][2], ing[4][3];   /* {type, id} and {type, id, quantity} */
    char *name, *desc;
} dbrow;
static struct { dbrow *r; int n; } DB[DB_N];

static char *db_string(const json_doc *doc, int node)
{
    char buf[320] = "";
    json_string(doc, node, buf, sizeof(buf));
    size_t n = strlen(buf) + 1;
    char *s = malloc(n);
    return s ? memcpy(s, buf, n) : NULL;
}

static void db_load(game *g, int kind)
{
    static const char *FILES[DB_N] = {"Items.json", "Weapons.json", "Armors.json",
                                      "Skills.json", "States.json"};
    void *blob = NULL;
    json_doc doc;
    if (DB[kind].r || load_json_file(g->game_dir, FILES[kind], &doc, &blob) < 0)
        return;
    int n = json_count(&doc, 0);
    dbrow *r = calloc((size_t)n + 1, sizeof(*r));
    for (int i = 1; r && i < n; i++) {
        int o = json_at(&doc, 0, i), v = 0;
        if (o < 0)
            continue;
        r[i].name = db_string(&doc, json_get(&doc, o, "name"));
        r[i].desc = db_string(&doc, json_get(&doc, o, "description"));
        json_int(&doc, json_get(&doc, o, "iconIndex"), &v), r[i].icon = (short)v;
        json_int(&doc, json_get(&doc, o, "price"), &r[i].price);
        v = 0;
        json_int(&doc, json_get(&doc, o, "etypeId"), &v), r[i].etype = (short)v;
        static const char *SUB[DB_N] = {"itypeId", "wtypeId", "atypeId", "stypeId", "id"};
        v = 0;
        json_int(&doc, json_get(&doc, o, SUB[kind]), &v), r[i].sub = (short)v;
        int p = json_get(&doc, o, "params");
        for (int k = 0; p >= 0 && k < 8; k++)
            json_int(&doc, json_at(&doc, p, k), &r[i].params[k]);
        for (int pass = 0; pass < 2; pass++) {
            int l = json_get(&doc, o, pass ? "ing" : "rec");
            int c = l < 0 ? 0 : json_count(&doc, l);
            for (int k = 0; k < c && k < (pass ? 4 : MAX_REC); k++)
                for (int j = 0; j < (pass ? 3 : 2); j++) {
                    v = 0;
                    json_int(&doc, json_at(&doc, json_at(&doc, l, k), j), &v);
                    (pass ? r[i].ing[k] : r[i].rec[k])[j] = (short)v;
                }
        }
    }
    json_free(&doc);
    plat_free_file(blob);
    DB[kind].r = r;
    DB[kind].n = r ? n : 0;
}

static const dbrow *db_row(game *g, int kind, int id)
{
    static const dbrow none;
    db_load(g, kind);
    return id > 0 && id < DB[kind].n ? &DB[kind].r[id] : &none;
}

static const char *db_name(game *g, int kind, int id)
{
    const char *s = db_row(g, kind, id)->name;
    return s ? s : "?";
}

/* type: 0 item, 1 weapon, 2 armor */
const char *game_item_name(game *g, int type, int id)
{
    return db_name(g, type < 0 || type > 2 ? 2 : type, id);
}

static int *bag(game *g, int type)
{
    return type == DB_ITEM ? g->items : type == DB_WEAPON ? g->weapons : g->armors;
}

static void bag_add(game *g, int type, int id, int n)
{
    if (type == DB_ITEM)
        game_give_item(g, id, n);
    else if (type == DB_WEAPON)
        game_give_weapon(g, id, n);
    else
        game_give_armor(g, id, n);
}

int game_item_choices(game *g, int itype, int *ids)
{
    int n = 0;
    db_load(g, DB_ITEM);
    for (int id = 1; id < DB[DB_ITEM].n && n < MV_MAX_CHOICES; id++) {
        if (g->items[id] <= 0 || battle_item_type(g, id) != itype)
            continue;
        ids[n] = id;
        snprintf(g->choices[n], sizeof(g->choices[n]), "%s", db_name(g, DB_ITEM, id));
        n++;
    }
    g->choice_count = n;
    memset(g->choice_off, 0, sizeof(g->choice_off));
    g->choice_sel = 0;
    g->choice_drawn = 0;
    g->choice_active = n > 0;
    return n;
}

static void menu_text(img_t *v, int x, int y, const char *s, unsigned col)
{
    text_draw_line(v, x + 1, y + 1, s, 0x00000080);
    text_draw_line(v, x, y, s, col);
}

static void menu_right(img_t *v, int x, int y, const char *s, unsigned col)
{
    menu_text(v, x - text_width(s), y, s, col);
}

static void icon_draw(game *g, img_t *v, int icon, int x, int y, int size)
{
    const img_t *s = battle_icons(g);
    if (s && icon > 0 && (icon / 16 + 1) * 32 <= s->h)
        img_blit_scaled(v, s, icon % 16 * 32, icon / 16 * 32, 32, 32, x, y, size, size);
}

/* The map without clock, name and FPS boxes, for behind the menu windows. */
static void backdrop_grab(game *g)
{
    int menu = g->menu_active, shop = g->shop_active;
    g->menu_active = g->shop_active = 0;
    backdrop_only = 1;
    game_draw(g);
    backdrop_only = 0;
    g->composed = 0;
    g->menu_active = menu;
    g->shop_active = shop;
    memcpy(g_scene_px, g->view->px, (size_t)g->view->w * g->view->h * 4);
}

/* --- equipment ------------------------------------------------------------ */

/* Game_Actor.releaseUnequippableItems: two-handed weapons seal the shield. */
static void equip_release(game *g, int m)
{
    int actor = battle_party_actor_id(m);
    for (int e = 1; e <= 5; e++) {
        int id = battle_party_equip_id(m, e);
        if (id > 0 && battle_party_trait(g, m, 54, e)) {
            bag_add(g, e == 1 ? DB_WEAPON : DB_ARMOR, id, 1);
            battle_actor_equip(g, actor, e, 0);
        }
    }
}

static void equip_set(game *g, int m, int e, int id)
{
    int kind = e == 1 ? DB_WEAPON : DB_ARMOR, old = battle_party_equip_id(m, e);
    if (id == old)
        return;
    if (id > 0)
        bag_add(g, kind, id, -1);
    if (old > 0)
        bag_add(g, kind, old, 1);
    battle_actor_equip(g, battle_party_actor_id(m), e, id);
    equip_release(g, m);
}

static int equip_can(game *g, int m, int e, int id)
{
    const dbrow *r = db_row(g, e == 1 ? DB_WEAPON : DB_ARMOR, id);
    return r->name && r->name[0] && r->etype == e &&
           battle_party_trait(g, m, e == 1 ? 51 : 52, r->sub);
}

/* 53: cursed, stays on; 54: no such slot at the moment */
static int slot_fixed(game *g, int m, int e)
{
    return battle_party_trait(g, m, 53, e) || battle_party_trait(g, m, 54, e);
}

static void equip_params(game *g, int m, int *out)
{
    int actor = battle_party_actor_id(m);
    for (int k = 0; k < 8; k++)
        out[k] = battle_actor_value(g, actor, AV_PARAM + k);
}

/* Parameters with another item in the slot; nothing is changed. */
static void equip_preview(game *g, int m, int e, int id, int *out)
{
    int actor = battle_party_actor_id(m), old = battle_party_equip_id(m, e);
    int hp, mp, h2, m2;
    battle_party_get(m, &hp, &mp);
    battle_actor_equip(g, actor, e, id);
    equip_params(g, m, out);
    battle_actor_equip(g, actor, e, old);
    battle_party_get(m, &h2, &m2);
    if (hp != h2)
        battle_party_change_hp(g, actor, hp - h2, 0);
    if (mp != m2)
        battle_party_change_mp(g, actor, mp - m2);
}

static void equip_optimize(game *g, int m, int clear)
{
    for (int e = 1; e <= 5; e++)
        if (!slot_fixed(g, m, e))
            equip_set(g, m, e, 0);
    for (int e = 1; e <= 5 && !clear; e++) {
        int kind = e == 1 ? DB_WEAPON : DB_ARMOR, best = 0, top = -100000;
        db_load(g, kind);
        for (int id = 1; !slot_fixed(g, m, e) && id < DB[kind].n; id++) {
            if (bag(g, kind)[id] <= 0 || !equip_can(g, m, e, id))
                continue;
            const int *p = DB[kind].r[id].params;
            int v = e == 1 ? p[2] + p[4] : p[3] + p[5];     /* calcEquipItemPerformance */
            for (int k = 0; k < 8; k++)
                v += p[k];
            if (v > top)
                top = v, best = id;
        }
        if (best)
            equip_set(g, m, e, best);
    }
}

/* --- synthesis ------------------------------------------------------------ */

static unsigned recipes[3][8];

static int bit_get(const unsigned *b, int id) { return b[id >> 5 & 7] >> (id & 31) & 1; }

/* Recipes lie in the notes of what the party carries or wears. */
static void recipes_collect(game *g)
{
    memset(recipes, 0, sizeof(recipes));
    for (int kind = 0; kind < 3; kind++) {
        db_load(g, kind);
        for (int id = 1; id < DB[kind].n; id++) {
            const dbrow *r = &DB[kind].r[id];
            if (!r->rec[0][1] || (bag(g, kind)[id] <= 0 &&
                                  (!kind || !battle_party_has_equip(kind == 1, id))))
                continue;
            for (int k = 0; k < MAX_REC && r->rec[k][1]; k++)
                recipes[r->rec[k][0]][r->rec[k][1] >> 5 & 7] |= 1u << (r->rec[k][1] & 31);
        }
    }
}

/* How many of the item can be made now. */
static int craft_max(game *g, int kind, int id)
{
    const dbrow *r = db_row(g, kind, id);
    int n = 99 - bag(g, kind)[id];
    for (int k = 0; k < 4 && r->ing[k][1]; k++) {
        int have = bag(g, r->ing[k][0])[r->ing[k][1]] / (r->ing[k][2] ? r->ing[k][2] : 1);
        n = have < n ? have : n;
    }
    return n < 0 ? 0 : n;
}

static void craft(game *g, int kind, int id, int n)
{
    const dbrow *r = db_row(g, kind, id);
    for (int k = 0; k < 4 && r->ing[k][1]; k++)
        bag_add(g, r->ing[k][0], r->ing[k][1], -n * r->ing[k][2]);
    bag_add(g, kind, id, n);
    g->crafted[kind][id >> 5 & 7] |= 1 << (id & 31);
    audio_play_se_pitch("fnh_choice2", 100, 100);
    plat_log("menu: crafted %d x %s", n, r->name);
}

/* --- state ---------------------------------------------------------------- */

enum { M_ROOT, M_WHO, M_CAT, M_ITEMS, M_TARGET, M_EQCMD, M_SLOT, M_EQLIST, M_SYNCMD,
       M_SYNLIST, M_SYNNUM, M_STYPE, M_SKILLS, M_SKTARGET, M_OPTCAT, M_OPTIONS,
       M_QUIT };
enum { C_ITEM, C_EQUIP, C_SYNTH, C_SKILL, C_OPTIONS, C_QUIT, C_N };

typedef struct {
    int id;
    short kind, icon, off;
    char text[48], right[12];
} row_t;

static row_t rows[256];
static int rows_n;
static struct {
    int mode, sel, member, cat, cmd, slot, stype, id, kind, qty, hold, optcat;
    int keep[M_QUIT + 1];       /* cursor of the screens behind this one */
    img_t *bust[4];
} M;

static void row_add(int kind, int id, int icon, const char *text, int off)
{
    if (rows_n >= 256)
        return;
    row_t *r = &rows[rows_n++];
    r->kind = (short)kind;
    r->id = id;
    r->icon = (short)icon;
    r->off = (short)off;
    r->right[0] = 0;
    snprintf(r->text, sizeof(r->text), "%s", text);
}

static void row_right(int n)
{
    if (rows_n)
        snprintf(rows[rows_n - 1].right, sizeof(rows[0].right), "%d", n);
}

static const int STYPES[] = {1, 2, 3, 4};
static const char *STYPE_NAMES[] = {"Skills", "Flower magic", "Skill", "Special"};

/* The rows of the screen that has the cursor. */
static void rows_fill(game *g)
{
    static int ids[256];
    rows_n = 0;
    switch (M.mode) {
    case M_ROOT:
        recipes_collect(g);
        for (int i = 0; i < C_N; i++)
            row_add(0, i, (const int[]){1, 2, 3, 4, 7, 6}[i], "", 0);
        break;
    case M_WHO: case M_TARGET: case M_SKTARGET:
        for (int i = 0; i < battle_party_count() && i < 4; i++)
            row_add(0, i, 0, battle_party_name(i), 0);
        break;
    case M_CAT:
        for (int i = 0; i < 4; i++)
            row_add(0, i, 0, (const char *[]){"Item", "Weapon", "Armor", "Books"}[i], 0);
        break;
    case M_ITEMS: {
        int kind = M.cat == 1 ? DB_WEAPON : M.cat == 2 ? DB_ARMOR : DB_ITEM;
        db_load(g, kind);
        for (int id = 1; id < DB[kind].n; id++) {
            const dbrow *r = &DB[kind].r[id];
            if (bag(g, kind)[id] <= 0 || (kind == DB_ITEM && (r->sub == 2) != (M.cat == 3)))
                continue;
            row_add(kind, id, r->icon, r->name,
                    kind != DB_ITEM || battle_field_item_kind(g, id) == ITEM_UNUSABLE);
            row_right(bag(g, kind)[id]);
        }
        break;
    }
    case M_EQCMD:
        for (int i = 0; i < 3; i++)
            row_add(0, i, 0, (const char *[]){"Equip", "Optimize", "Clear"}[i], 0);
        break;
    case M_SLOT:
        for (int e = 1; e <= 5; e++) {
            int id = battle_party_equip_id(M.member, e);
            const dbrow *r = db_row(g, e == 1 ? DB_WEAPON : DB_ARMOR, id);
            row_add(e == 1 ? DB_WEAPON : DB_ARMOR, id, r->icon, id ? r->name : "",
                    slot_fixed(g, M.member, e));
        }
        break;
    case M_EQLIST: {
        int e = M.slot + 1, kind = e == 1 ? DB_WEAPON : DB_ARMOR;
        db_load(g, kind);
        for (int id = 1; id < DB[kind].n; id++)
            if (bag(g, kind)[id] > 0 && equip_can(g, M.member, e, id)) {
                row_add(kind, id, DB[kind].r[id].icon, DB[kind].r[id].name, 0);
                row_right(bag(g, kind)[id]);
            }
        row_add(kind, 0, 0, "", 0);         /* take off */
        break;
    }
    case M_SYNCMD:
        for (int k = 0; k < 3; k++) {
            unsigned any = 0;
            for (int i = 0; i < 8; i++)
                any |= recipes[k][i];
            if (any)
                row_add(0, k, 0, (const char *[]){"Craft Item", "Craft Weapon",
                                                  "Craft Armor"}[k], 0);
        }
        row_add(0, 3, 0, "Finish", 0);
        break;
    case M_SYNLIST:
        for (int id = 1; id < DB[M.kind].n && id < 256; id++) {
            char name[48];
            if (!bit_get(recipes[M.kind], id))
                continue;
            const dbrow *r = &DB[M.kind].r[id];
            snprintf(name, sizeof(name), "%s", r->name);
            if (!bit_get((const unsigned *)g->crafted[M.kind], id))
                memset(name, '?', strlen(name));
            row_add(M.kind, id, r->icon, name, !craft_max(g, M.kind, id));
        }
        break;
    case M_STYPE: {
        int n = battle_field_skills(g, M.member, ids, 256);
        for (int t = 0; t < 4; t++)
            for (int i = 0; i < n; i++)
                if (db_row(g, DB_SKILL, ids[i])->sub == STYPES[t]) {
                    row_add(0, STYPES[t], 0, STYPE_NAMES[t], 0);
                    break;
                }
        if (!rows_n)
            row_add(0, 1, 0, STYPE_NAMES[0], 0);
        break;
    }
    case M_SKILLS: {
        int n = battle_field_skills(g, M.member, ids, 256);
        for (int i = 0; i < n; i++) {
            const dbrow *r = db_row(g, DB_SKILL, ids[i]);
            if (r->sub != M.stype)
                continue;
            row_add(DB_SKILL, ids[i], r->icon, battle_skill_name(g, ids[i]),
                    battle_field_skill_kind(g, M.member, ids[i]) == ITEM_UNUSABLE);
            if (battle_skill_cost(g, ids[i]) > 0)
                row_right(battle_skill_cost(g, ids[i]));
        }
        break;
    }
    case M_OPTCAT:
        for (int i = 0; i < 4; i++)
            row_add(0, i, 0, (const char *[]){"All", "General", "Audio", "Exit"}[i], 0);
        break;
    case M_OPTIONS: {
        static const char *OPT[] = {"Command Remember", "BGM Volume", "BGS Volume",
                                    "ME Volume", "SE Volume"};
        for (int i = 0; i < 5; i++)
            if (M.optcat == 0 || (M.optcat == 1) == (i == 0))
                row_add(0, i, 0, OPT[i], 0);
        break;
    }
    case M_QUIT:
        row_add(0, 0, 0, "To Title", 0);
        row_add(0, 1, 0, "Cancel", 0);
        break;
    }
    if (M.sel >= rows_n)
        M.sel = rows_n ? rows_n - 1 : 0;
    if (M.sel < 0)
        M.sel = 0;
}

static void menu_go(game *g, int mode, int sel)
{
    M.keep[M.mode] = M.sel;
    M.mode = mode;
    M.sel = sel;
    rows_fill(g);
}

/* --- drawing -------------------------------------------------------------- */

static void help_draw(img_t *v, unsigned base, const char *s)
{
    window_plate(v, 0, 0, 480, 47, base);
    char line[160];
    for (int y = 20; s && *s && y <= 36; y += 16) {
        const char *e = strchr(s, '\n');
        int n = e ? (int)(e - s) : (int)strlen(s);
        snprintf(line, sizeof(line), "%.*s", n, s);
        draw_coded_line(v, 10, y, line, COL_TXT);
        s = e ? e + 1 : NULL;
    }
}

static int row_cols(int mode)
{
    return mode == M_ITEMS || mode == M_EQLIST || mode == M_SKILLS ? 2 : 1;
}

/* The current rows in a window; `lines` rows are visible. */
static void rows_draw(game *g, img_t *v, int x, int y, int w, int lines, int cols,
                      int cursor)
{
    int cw = (w - 16) / cols, top = M.sel / cols - lines + 1;
    if (top < 0)
        top = 0;
    for (int i = top * cols; i < rows_n && i < (top + lines) * cols; i++) {
        const row_t *r = &rows[i];
        int rx = x + 8 + i % cols * cw, ry = y + 7 + (i / cols - top) * 16;
        unsigned col = r->off ? COL_OFF : COL_TXT;
        if (cursor && i == M.sel)
            ui_cursor_row(v, rx, ry, cw - (cols > 1 ? 6 : 0), 16);
        icon_draw(g, v, r->icon, rx + 2, ry + 1, 14);
        menu_text(v, rx + (r->icon ? 19 : 3), ry + 12, r->text, col);
        if (r->right[0]) {
            menu_right(v, rx + cw - 9, ry + 12, r->right, col);
            if (M.mode == M_ITEMS || M.mode == M_EQLIST)
                menu_text(v, rx + cw - 30, ry + 12, ":", col);
        }
    }
}

static void gauge(img_t *v, int x, int y, int w, const char *label, int value, int max,
                  int shown, unsigned c1, unsigned c2)
{
    char s[24];
    ui_gauge(v, x, y + 1, w, 3, value, max, c1, c2);
    menu_text(v, x, y, label, COL_SYS);
    snprintf(s, sizeof(s), "%d", shown);
    menu_right(v, x + w, y, s, COL_TXT);
}

/* drawCurrentAndMax with room for both numbers */
static void gauge2(img_t *v, int x, int y, int w, const char *label, int value, int max,
                   unsigned c1, unsigned c2)
{
    char s[24];
    ui_gauge(v, x, y + 1, w, 3, value, max, c1, c2);
    menu_text(v, x, y, label, COL_SYS);
    snprintf(s, sizeof(s), "%d/ %d", value, max);
    menu_right(v, x + w, y, s, COL_TXT);
}

/* Window_SynthesisStatus */
static void recipe_counts(game *g, img_t *v, int x, int y)
{
    static const char *L[4] = {"Collected Recipes", "Crafted Items", "Crafted Weapons",
                               "Crafted Armors"};
    int have[4] = {0}, all[4] = {0};
    for (int k = DB_ITEM; k <= DB_ARMOR; k++) {
        db_load(g, k);
        for (int id = 1; id < DB[k].n; id++) {
            const dbrow *r = &DB[k].r[id];
            for (int i = 0; i < MAX_REC && r->rec[i][1]; i++) {
                all[0]++;
                have[0] += bag(g, k)[id] > 0;
            }
            all[k + 1] += r->name && r->name[0] && r->ing[0][1];
            have[k + 1] += id < 256 && bit_get((const unsigned *)g->crafted[k], id);
        }
    }
    for (int i = 0; i < 4; i++) {
        char s[24];
        menu_text(v, x, y + i * 16, L[i], COL_SYS);
        snprintf(s, sizeof(s), "%d/%d", have[i], all[i]);
        menu_right(v, x + 255, y + i * 16, s, COL_TXT);
        snprintf(s, sizeof(s), "%d%%", have[i] * 100 / (all[i] ? all[i] : 1));
        menu_right(v, x + 312, y + i * 16, s, COL_TXT);
    }
}

/* One party member the way GALV_BustMenu shows them. */
static void member_draw(game *g, img_t *v, int i, int x)
{
    int hp, mp, mhp, mmp, left = 0, span = 1, n = 0;
    battle_party_stats(i, &hp, &mp, &mhp, &mmp);
    battle_party_hunger(g, i, &left, &span);
    if (i < 4 && M.bust[i])
        img_blit_scaled(v, M.bust[i], 0, 0, M.bust[i]->w, M.bust[i]->h,
                        x + (92 - M.bust[i]->w) / 2, 53, M.bust[i]->w, M.bust[i]->h);
    menu_text(v, x + 4, 36, battle_party_name(i), hp > 0 ? COL_TXT : COL_DOWN);
    const char *nick = battle_party_nick(i);
    if (nick)
        menu_text(v, x + 4, 52, nick, COL_TXT);
    for (int s = 2; s < 200 && n < 6; s++) {
        int icon = battle_party_state_icon(g, i, s);
        if (icon > 0)
            icon_draw(g, v, icon, x + 4 + n++ * 15, 12, 14);
    }
    gauge(v, x + 4, 209, 84, "Hunger", left, span, left, text_color(22), text_color(22));
    gauge(v, x + 4, 225, 84, "Body", hp, mhp, hp, text_color(20), text_color(21));
    gauge(v, x + 4, 241, 84, "Mind", mp, mmp, mp, text_color(22), text_color(23));
}

static void params_draw(game *g, img_t *v, int x, int y, const int *next)
{
    static const char *P[8] = {"Max Body", "Max Mind", "Attack", "Defense", "M.Attack",
                               "M.Defense", "Agility", "Luck"};
    int now[8];
    char s[16];
    equip_params(g, M.member, now);
    for (int k = 2; k < 8; k++) {
        int ry = y + (k - 2) * 16;
        menu_text(v, x, ry, P[k], COL_SYS);
        snprintf(s, sizeof(s), "%d", now[k]);
        menu_right(v, x + 107, ry, s, COL_TXT);
        img_fill(v, x + 111, ry - 4, 9, 1, COL_SYS);        /* the arrow */
        for (int i = 0; i < 3; i++)
            img_fill(v, x + 119 - i, ry - 4 - i, 1, 1 + 2 * i, COL_SYS);
        if (!next)
            continue;
        snprintf(s, sizeof(s), "%d", next[k]);
        menu_right(v, x + 150, ry, s,
                   next[k] > now[k] ? COL_UP : next[k] < now[k] ? COL_DOWN : COL_TXT);
    }
}

static const char *SLOTS[5] = {"Weapon", "Shield", "Head", "Body", "Accessory"};

static void menu_build(game *g)
{
    img_t *v = g->menu_img;
    static const int ICONS[] = {1, 2, 3, 4, 7, 6};
    unsigned base = (unsigned)g->window_color;
    int prev = text_set_size(MENU_FONT);

    const row_t *cur = rows_n ? &rows[M.sel] : NULL;
    const char *help = cur && cur->kind + cur->icon && cur->id
                           ? db_row(g, cur->kind, cur->id)->desc : NULL;
    char s[64];

    memcpy(v->px, g_scene_px, (size_t)v->w * v->h * 4);
    if (M.mode == M_QUIT)               /* Scene_GameEnd dims the map */
        img_fill(v, 0, 0, v->w, v->h, 0x00000080);
    switch (M.mode) {
    case M_ROOT: case M_WHO: {
        int hi = M.mode == M_ROOT ? M.sel : M.cmd;
        window_plate(v, 0, 0, 40, C_N * 18 + 16, base);
        for (int i = 0; i < C_N; i++) {
            if (i == hi)
                ui_cursor_row(v, 9, 8 + i * 18, 22, 18);
            icon_draw(g, v, ICONS[i], 12, 9 + i * 18, 16);
        }
        window_plate(v, 40, 0, 440, 272, base);
        for (int i = 0; i < battle_party_count() && i < 4; i++) {
            if (M.mode == M_WHO && i == M.sel)
                ui_cursor_row(v, 48 + i * 106, 8, 92, 256);
            member_draw(g, v, i, 48 + i * 106);
        }
        break;
    }
    case M_QUIT:
        window_plate(v, 187, 112, 106, 47, base);
        rows_draw(g, v, 187, 112, 106, 2, 1, 1);
        break;
    case M_CAT: case M_ITEMS: case M_TARGET: {
        if (M.mode == M_TARGET)
            help = db_row(g, DB_ITEM, M.id)->desc;
        help_draw(v, base, help);
        window_plate(v, 0, 47, 480, 31, base);
        int cat = M.mode == M_CAT ? M.sel : M.cat;
        static const char *CAT[] = {"Item", "Weapon", "Armor", "Books"};
        for (int i = 0; i < 4; i++) {
            if (i == cat)
                ui_cursor_row(v, 8 + i * 116, 54, 114, 17);
            menu_text(v, 8 + i * 116 + (114 - text_width(CAT[i])) / 2, 67, CAT[i], COL_TXT);
        }
        window_plate(v, 0, 78, 480, 194, base);
        int mode = M.mode, sel = M.sel;
        if (mode != M_ITEMS) {
            M.mode = M_ITEMS;
            M.cat = cat;
            M.sel = mode == M_TARGET ? M.keep[M_ITEMS] : 0;
            rows_fill(g);
        }
        rows_draw(g, v, 0, 78, 480, 11, 2, mode != M_CAT);
        M.mode = mode;
        M.sel = sel;
        rows_fill(g);
        break;
    }
    case M_EQCMD: case M_SLOT: case M_EQLIST: {
        int mode = M.mode, sel = M.sel, next[8], *np = NULL;
        if (mode == M_EQLIST && cur) {
            equip_preview(g, M.member, M.slot + 1, cur->id, next);
            np = next;
        }
        help_draw(v, base, help);
        window_plate(v, 0, 47, 184, 125, base);
        menu_text(v, 14, 67, battle_party_name(M.member), COL_TXT);
        params_draw(g, v, 14, 83, np);
        window_plate(v, 184, 47, 296, 31, base);
        for (int i = 0; i < 3; i++) {
            static const char *CMD[] = {"Equip", "Optimize", "Clear"};
            if (i == (mode == M_EQCMD ? sel : 0))
                ui_cursor_row(v, 192 + i * 93, 54, 91, 17);
            menu_text(v, 192 + i * 93 + (91 - text_width(CMD[i])) / 2, 67, CMD[i], COL_TXT);
        }
        window_plate(v, 184, 78, 296, 94, base);
        M.mode = M_SLOT;
        M.sel = mode == M_EQLIST ? M.slot : sel;
        rows_fill(g);
        rows_draw(g, v, 270, 78, 210, 5, 1, mode != M_EQCMD);
        for (int e = 0; e < 5; e++)
            menu_text(v, 197, 97 + e * 16, SLOTS[e], COL_SYS);
        window_plate(v, 0, 172, 480, 100, base);
        M.mode = mode;
        M.sel = sel;
        rows_fill(g);
        if (mode == M_EQLIST)
            rows_draw(g, v, 0, 172, 480, 5, 2, 1);
        break;
    }
    case M_SYNCMD: case M_SYNLIST: case M_SYNNUM: {
        int mode = M.mode, sel = M.sel;
        if (mode == M_SYNNUM)
            help = db_row(g, M.kind, M.id)->desc;
        int id = mode == M_SYNNUM ? M.id : mode == M_SYNLIST && cur ? cur->id : 0;
        if (id && !bit_get((const unsigned *)g->crafted[M.kind], id))
            help = "This item has not been crafted yet.";
        help_draw(v, base, id ? help : "");
        window_plate(v, 0, 47, 141, 78, base);
        M.mode = M_SYNCMD;
        M.sel = mode == M_SYNCMD ? sel : M.keep[M_SYNCMD];
        rows_fill(g);
        int shown = rows[M.sel].id;             /* the list follows the command */
        rows_draw(g, v, 0, 47, 141, 4, 1, 1);
        window_plate(v, 141, 47, 339, 78, base);
        recipe_counts(g, v, 155, 67);
        window_plate(v, 0, 125, 240, 147, base);
        window_plate(v, 240, 125, 240, 115, base);
        window_plate(v, 240, 240, 240, 32, base);
        snprintf(s, sizeof(s), "%d", g->gold);
        menu_right(v, 466, 260, s, COL_TXT);
        if (shown < 3) {
            int kind = M.kind;
            M.mode = M_SYNLIST;
            M.kind = shown;
            M.sel = mode == M_SYNLIST ? sel : mode == M_SYNCMD ? 0 : M.keep[M_SYNLIST];
            rows_fill(g);
            rows_draw(g, v, 0, 125, 240, 8, 1, mode != M_SYNCMD);
            M.kind = mode == M_SYNCMD ? kind : M.kind;
        }
        if (id) {
            const dbrow *r = db_row(g, M.kind, id);
            menu_text(v, 360 - text_width("Ingredients") / 2, 145, "Ingredients", COL_SYS);
            for (int k = 0; k < 4 && r->ing[k][1]; k++) {
                const dbrow *n = db_row(g, r->ing[k][0], r->ing[k][1]);
                int have = bag(g, r->ing[k][0])[r->ing[k][1]];
                icon_draw(g, v, n->icon, 250, 150 + k * 16, 14);
                menu_text(v, 267, 161 + k * 16, n->name ? n->name : "?", COL_TXT);
                snprintf(s, sizeof(s), "/%d", have);
                menu_right(v, 468, 161 + k * 16, s, COL_TXT);
                int w = text_width(s);
                snprintf(s, sizeof(s), "%d", r->ing[k][2]);
                menu_right(v, 468 - w, 161 + k * 16, s,
                           have >= r->ing[k][2] ? COL_UP : COL_DOWN);
            }
        }
        if (mode == M_SYNNUM) {
            snprintf(s, sizeof(s), "Quantity   < %d >", M.qty);
            menu_text(v, 360 - text_width(s) / 2, 230, s, COL_SEL);
        }
        M.mode = mode;
        M.sel = sel;
        rows_fill(g);
        break;
    }
    case M_STYPE: case M_SKILLS: case M_SKTARGET: {
        int mode = M.mode, sel = M.sel;
        if (mode == M_SKTARGET)
            help = db_row(g, DB_SKILL, M.id)->desc;
        help_draw(v, base, help);
        window_plate(v, 0, 47, 141, 78, base);
        M.mode = M_STYPE;
        M.sel = mode == M_STYPE ? sel : M.keep[M_STYPE];
        rows_fill(g);
        if (mode == M_STYPE)
            M.stype = rows[M.sel].id;
        rows_draw(g, v, 0, 47, 141, 4, 1, 1);
        window_plate(v, 141, 47, 339, 78, base);
        int hp, mp, mhp, mmp;
        battle_party_stats(M.member, &hp, &mp, &mhp, &mmp);
        if (M.member < 4 && M.bust[M.member])
            img_blit_scaled(v, M.bust[M.member], 0, 0, M.bust[M.member]->w, 62, 152, 55,
                            M.bust[M.member]->w, 62);
        menu_text(v, 245, 76, battle_party_name(M.member), COL_TXT);
        gauge2(v, 355, 92, 110, "Body", hp, mhp, text_color(20), text_color(21));
        gauge2(v, 355, 108, 110, "Mind", mp, mmp, text_color(22), text_color(23));
        window_plate(v, 0, 125, 480, 147, base);
        M.mode = M_SKILLS;
        M.sel = mode == M_SKILLS ? sel : mode == M_SKTARGET ? M.keep[M_SKILLS] : 0;
        rows_fill(g);
        rows_draw(g, v, 0, 125, 480, 8, 2, mode != M_STYPE);
        M.mode = mode;
        M.sel = sel;
        rows_fill(g);
        break;
    }
    case M_OPTCAT: case M_OPTIONS: {
        static const char *HELP[] = {"A list of all of the game's settings.",
                                     "General settings that alter the way the game behaves.",
                                     "Adjust the audio settings for the game.",
                                     "Exit the Options Menu."};
        int mode = M.mode, sel = M.sel;
        M.mode = M_OPTCAT;
        M.sel = mode == M_OPTCAT ? sel : M.keep[M_OPTCAT];
        rows_fill(g);
        help_draw(v, base, HELP[M.sel]);
        window_plate(v, 0, 47, 141, 225, base);
        rows_draw(g, v, 0, 47, 141, 13, 1, 1);
        window_plate(v, 141, 47, 339, 225, base);
        int cat = M.optcat;
        M.optcat = M.sel;
        M.mode = M_OPTIONS;
        M.sel = mode == M_OPTIONS ? sel : 0;
        if (M.optcat < 3) {
            int vol[] = {g->opt_remember, g->opt_bgm, g->opt_bgs, g->opt_me, g->opt_se};
            rows_fill(g);
            rows_draw(g, v, 141, 47, 339, 13, 1, mode == M_OPTIONS);
            for (int i = 0; i < rows_n; i++) {
                int y = 66 + i * 16, o = rows[i].id;
                if (o == 0) {
                    menu_text(v, 330, y, "OFF", vol[0] ? COL_OFF : COL_TXT);
                    menu_text(v, 412, y, "ON", vol[0] ? COL_TXT : COL_OFF);
                    continue;
                }
                ui_gauge(v, 304, y + 1, 158, 3, vol[o], 100, 0xA262E0FF, 0xC681FFFF);
                snprintf(s, sizeof(s), "%d%%", vol[o]);
                menu_text(v, 383 - text_width(s) / 2, y, s, COL_TXT);
            }
        }
        M.optcat = cat;
        M.mode = mode;
        M.sel = sel;
        rows_fill(g);
        break;
    }
    }
    if (M.mode == M_TARGET || M.mode == M_SKTARGET) {
        /* Window_MenuActor covers the screen. */
        memcpy(v->px, g_scene_px, (size_t)v->w * v->h * 4);
        window_plate(v, 0, 0, 480, 272, base);
        for (int i = 0; i < rows_n; i++) {
            if (i == M.sel)
                ui_cursor_row(v, 8 + i * 116, 8, 92, 256);
            member_draw(g, v, i, 8 + i * 116);
        }
    }
    text_set_size(prev);
    g->menu_dirty = 0;
}

/* --- control -------------------------------------------------------------- */

static void menu_open(game *g)
{
    g->menu_active = 1;
    g->menu_dirty = 1;
    g->menu_prev = ~0;
    memset(M.keep, 0, sizeof(M.keep));
    if (!g->menu_img)
        g->menu_img = img_new(g->width, g->height);
    if (g->view)
        backdrop_grab(g);
    for (int i = 0; i < 4; i++) {
        int index = 0;
        const char *face = i < battle_party_count() ? battle_party_face(i, &index) : NULL;
        char path[256];
        if (M.bust[i])
            img_free(M.bust[i]);
        M.bust[i] = NULL;
        if (!face || !face[0])
            continue;
        snprintf(path, sizeof(path), "%s/img/pictures/%s_%d.png", g->game_dir, face,
                 index + 1);
        if (img_load_png(&M.bust[i], path) != 0)
            M.bust[i] = NULL;
    }
    M.mode = M_ROOT;
    M.sel = 0;
    M.cmd = M.member = M.hold = 0;
    rows_fill(g);
}

static void menu_close(game *g)
{
    g->menu_active = 0;
    for (int i = 0; i < 4; i++) {
        if (M.bust[i])
            img_free(M.bust[i]);
        M.bust[i] = NULL;
    }
}

/* A used item or skill may start a common event: back to the map. */
static void menu_event(game *g, int event)
{
    menu_close(g);
    script_start_common(g, event);
}

static void menu_option(game *g, int i, int step)
{
    int *v[] = {&g->opt_remember, &g->opt_bgm, &g->opt_bgs, &g->opt_me, &g->opt_se};
    void (*set[])(int) = {NULL, audio_set_bgm_master, audio_set_bgs_master,
                          audio_set_me_master, audio_set_se_master};
    if (!i) {
        *v[0] = !*v[0];
    } else {
        *v[i] += step;
        if (*v[i] > 100)
            *v[i] = step == 20 ? 0 : 100;
        if (*v[i] < 0)
            *v[i] = 0;
        set[i](*v[i]);
    }
    audio_play_sys(SYS_CURSOR);
}

static void menu_cancel(game *g);

static void menu_ok(game *g)
{
    const row_t *cur = rows_n ? &rows[M.sel] : NULL;
    int id = cur ? cur->id : 0;
    if (!cur || (cur->off && M.mode != M_ITEMS)) {
        audio_play_sys(SYS_BUZZER);
        return;
    }
    switch (M.mode) {
    case M_ROOT:
        audio_play_sys(SYS_OK);
        M.cmd = M.sel;
        switch (M.sel) {
        case C_ITEM: menu_go(g, M_CAT, 0); break;
        case C_SYNTH: menu_go(g, M_SYNCMD, 0); break;
        case C_OPTIONS: M.optcat = 0; menu_go(g, M_OPTCAT, 0); break;
        case C_QUIT: menu_go(g, M_QUIT, 0); break;
        default: menu_go(g, M_WHO, M.member);
        }
        return;
    case M_WHO:
        audio_play_sys(SYS_OK);
        M.member = id;
        menu_go(g, M.cmd == C_EQUIP ? M_EQCMD : M_STYPE, 0);
        return;
    case M_CAT:
        audio_play_sys(SYS_OK);
        M.cat = M.sel;
        menu_go(g, M_ITEMS, 0);
        return;
    case M_ITEMS: {
        int kind = cur->kind == DB_ITEM ? battle_field_item_kind(g, id) : ITEM_UNUSABLE;
        if (kind == ITEM_ONE) {
            audio_play_sys(SYS_OK);
            M.id = id;
            menu_go(g, M_TARGET, 0);
        } else if (kind == ITEM_COMMON_EVENT) {
            audio_play_sys(SYS_USE_ITEM);
            menu_event(g, battle_field_item_event(g, id));
        } else {
            audio_play_sys(kind == ITEM_ALL && battle_field_use_item(g, id, -1)
                               ? SYS_USE_ITEM : SYS_BUZZER);
            rows_fill(g);
        }
        return;
    }
    case M_TARGET: {
        int ok = battle_field_use_item(g, M.id, id);
        audio_play_sys(ok ? SYS_USE_ITEM : SYS_BUZZER);
        int event = ok ? battle_field_item_event(g, M.id) : 0;
        if (event > 0)
            menu_event(g, event);
        else if (g->items[M.id] <= 0)
            menu_go(g, M_ITEMS, M.keep[M_ITEMS]);
        return;
    }
    case M_EQCMD:
        if (id == 0) {
            audio_play_sys(SYS_OK);
            menu_go(g, M_SLOT, 0);
        } else {
            audio_play_sys(SYS_EQUIP);
            equip_optimize(g, M.member, id == 2);
        }
        return;
    case M_SLOT:
        audio_play_sys(SYS_OK);
        M.slot = M.sel;
        menu_go(g, M_EQLIST, 0);
        return;
    case M_EQLIST:
        audio_play_sys(SYS_EQUIP);
        equip_set(g, M.member, M.slot + 1, id);
        menu_go(g, M_SLOT, M.slot);
        return;
    case M_SYNCMD:
        if (id == 3) {
            audio_play_sys(SYS_CANCEL);
            menu_go(g, M_ROOT, C_SYNTH);
            return;
        }
        audio_play_sys(SYS_OK);
        M.kind = id;
        menu_go(g, M_SYNLIST, 0);
        return;
    case M_SYNLIST:
        audio_play_sys(SYS_OK);
        M.id = id;
        M.qty = 1;
        M.keep[M_SYNLIST] = M.sel;
        M.mode = M_SYNNUM;
        return;
    case M_STYPE:
        audio_play_sys(SYS_OK);
        M.stype = id;
        menu_go(g, M_SKILLS, 0);
        return;
    case M_SKILLS: case M_SKTARGET: {
        int skill = M.mode == M_SKILLS ? id : M.id, target = M.mode == M_SKILLS ? -1 : id;
        if (M.mode == M_SKILLS &&
            battle_field_skill_kind(g, M.member, skill) == ITEM_ONE) {
            audio_play_sys(SYS_OK);
            M.id = skill;
            menu_go(g, M_SKTARGET, 0);
            return;
        }
        int event = battle_field_use_skill(g, M.member, skill, target);
        audio_play_sys(event < 0 ? SYS_BUZZER : SYS_USE_SKILL);
        if (event > 0)
            menu_event(g, event);
        else
            rows_fill(g);
        return;
    }
    case M_OPTCAT:
        if (id == 3) {
            menu_cancel(g);
            return;
        }
        audio_play_sys(SYS_OK);
        M.optcat = id;
        menu_go(g, M_OPTIONS, 0);
        return;
    case M_OPTIONS:
        menu_option(g, id, 20);
        rows_fill(g);
        return;
    case M_QUIT:
        if (id == 0) {
            audio_play_sys(SYS_OK);
            menu_close(g);
            game_return_to_title(g);
        } else {
            audio_play_sys(SYS_CANCEL);
            menu_go(g, M_ROOT, C_QUIT);
        }
        return;
    }
}

static void menu_cancel(game *g)
{
    static const signed char BACK[] = {
        [M_ROOT] = -1, [M_WHO] = M_ROOT, [M_CAT] = M_ROOT, [M_ITEMS] = M_CAT,
        [M_TARGET] = M_ITEMS, [M_EQCMD] = M_WHO, [M_SLOT] = M_EQCMD, [M_EQLIST] = M_SLOT,
        [M_SYNCMD] = M_ROOT, [M_SYNLIST] = M_SYNCMD, [M_SYNNUM] = M_SYNLIST,
        [M_STYPE] = M_WHO, [M_SKILLS] = M_STYPE, [M_SKTARGET] = M_SKILLS,
        [M_OPTCAT] = M_ROOT, [M_OPTIONS] = M_OPTCAT, [M_QUIT] = M_ROOT};
    audio_play_sys(SYS_CANCEL);
    if (M.mode == M_OPTIONS)
        options_save(g);
    int to = BACK[M.mode];
    if (to < 0)
        menu_close(g);
    else
        menu_go(g, to, M.keep[to]);
}

static void menu_update(game *g, int buttons)
{
    int press = buttons & ~g->menu_prev, dirs = PB_UP | PB_DOWN | PB_LEFT | PB_RIGHT;
    if (!g->menu_img) {
        menu_close(g);
        return;
    }
    M.hold = buttons == g->menu_prev && (buttons & dirs) ? M.hold + 1 : 0;
    g->menu_prev = buttons;
    if (M.hold > 20 && M.hold % 5 == 0)
        press |= buttons & dirs;
    if (!press)
        return;
    g->menu_dirty = 1;
    if (press & PB_CANCEL) {
        menu_cancel(g);
        return;
    }
    if (M.mode == M_SYNNUM) {
        int max = craft_max(g, M.kind, M.id), old = M.qty;
        M.qty += !!(press & PB_RIGHT) - !!(press & PB_LEFT) + 10 * !!(press & PB_UP) -
                 10 * !!(press & PB_DOWN);
        M.qty = M.qty > max ? max : M.qty < 1 ? 1 : M.qty;
        if (M.qty != old)
            audio_play_sys(SYS_CURSOR);
        if (press & PB_OK) {
            craft(g, M.kind, M.id, M.qty);
            recipes_collect(g);
            menu_go(g, M_SYNLIST, M.keep[M_SYNLIST]);
        }
        return;
    }
    if (press & PB_OK) {
        menu_ok(g);
        return;
    }
    if (M.mode == M_OPTIONS && (press & (PB_LEFT | PB_RIGHT))) {
        menu_option(g, rows[M.sel].id, press & PB_LEFT ? -20 : 21);
        if (g->opt_bgm % 20 || g->opt_bgs % 20 || g->opt_me % 20 || g->opt_se % 20) {
            int *v[] = {&g->opt_bgm, &g->opt_bgs, &g->opt_me, &g->opt_se};
            for (int i = 0; i < 4; i++)
                *v[i] = *v[i] / 20 * 20;
        }
        rows_fill(g);
        return;
    }
    /* L and R: the next member, on the screens of one member */
    int n = battle_party_count() > 4 ? 4 : battle_party_count();
    if ((press & (PB_L | PB_R)) && n > 1 &&
        (M.mode == M_EQCMD || M.mode == M_SLOT || M.mode == M_STYPE ||
         M.mode == M_SKILLS)) {
        M.member = (M.member + (press & PB_L ? n - 1 : 1)) % n;
        M.keep[M_WHO] = M.member;
        if (M.mode == M_SKILLS)
            M.mode = M_STYPE;
        audio_play_sys(SYS_CURSOR);
        rows_fill(g);
        return;
    }
    if (!rows_n)
        return;
    int cols = row_cols(M.mode), old = M.sel;
    int flat = M.mode == M_WHO || M.mode == M_CAT || M.mode == M_EQCMD;
    if (press & (flat ? PB_LEFT | PB_UP : PB_UP))
        M.sel -= flat ? 1 : cols;
    if (press & (flat ? PB_RIGHT | PB_DOWN : PB_DOWN))
        M.sel += flat ? 1 : cols;
    if (cols > 1 && (press & PB_LEFT))
        M.sel--;
    if (cols > 1 && (press & PB_RIGHT))
        M.sel++;
    if (M.sel < 0)
        M.sel = cols > 1 ? old : rows_n - 1;
    if (M.sel >= rows_n)
        M.sel = cols > 1 ? (old / cols < (rows_n - 1) / cols ? rows_n - 1 : old) : 0;
    if (M.sel != old)
        audio_play_sys(SYS_CURSOR);
}

static void menu_draw(game *g)
{
    if (g->menu_dirty)
        menu_build(g);
    memcpy(g->view->px, g->menu_img->px, (size_t)g->view->w * g->view->h * 4);
}

