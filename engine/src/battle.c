#include "battle.h"
#include "terms.h"
#include "screen.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "game.h"
#include "json.h"
#include "plat.h"
#include "text.h"
#include "ui.h"
#include "anim.h"
#include "audio.h"
#include "evb.h"
#include "script.h"

#define MAX_ENEMIES 8
#define MAX_ACTIONS 360
#define MAX_SKILLS 96
#define MAX_STATES 128
#define VISIBLE 5

typedef struct {
    int id;
    char name[48];
    int mp;
    int scope;
    int type;        /* 0 none, 1 HP dmg, 2 MP dmg, 3 HP rec, 4 MP rec */
    int variance;
    char formula[96];
    int hp_rate, hp_flat;   /* effect 11, rate in percent */
    int mp_rate, mp_flat;   /* effect 12 */
    int escape;             /* effect 41 */
    int element, learn, wtype, bypass_taunt;
    int consumable;
    int repeats;            /* MV repeats */
    int hits;               /* "action effect" lines of its <Target Action> */
    int hit_type;           /* 0 certain, 1 physical, 2 magical */
    int stype;              /* skill type (System.json magicSkills) */
    int success;            /* successRate % */
    int critical;
    int anim;               /* animationId; -1 = the attacker's own */
    int speed;              /* MV speed: shortens the ATB charge gauge */
    int add_state[8], add_state_n;
    double add_chance[8];   /* 0..1 */
    int occasion;           /* 0 always, 1 battle, 2 menu, 3 never */
    int common_event;       /* effect 44 */
    int grow_param, grow_value;   /* effect 42 */
    int del_state[8], del_state_n;
    int itype;              /* Items.json itypeId */
    char msg1[48];          /* Skills.json message1 */
} action_t;

typedef struct { int kind, id, target; } choice_t;   /* 1 skill, 2 item */

typedef struct {
    int atk, def, mat, mdf, agi, mhp, mmp, hp, mp, luk, level;
    double cri, cev;
} stats_t;

typedef struct {
    int id;
    char name[48];
    int level, class_id;
    int mhp, mmp, atk, def, mat, mdf, agi, luk;
    int hp, mp;
    double cri, cev;
    int exp;
    int extra[8];    /* command 317 permanent parameter changes */
    int skills[MAX_SKILLS];
    int skill_n;
    int equips[5];   /* item id per etype slot: 1 weapon .. 5 accessory */
    char battler[64];
    char sheet[64];  /* map character sheet and index */
    int sheet_index;
    char face[64], nick[48];
    int face_index;
    img_t *sv;
    char sv_name[64];
    choice_t c;      /* the action chosen for this turn */
    int ex;          /* moves in the extra turn */
    int states[MAX_STATES];
    int state_turns[MAX_STATES];
    int sv_motion, sv_pattern, sv_count, sv_hold;
    int weapon_anim; /* animation of the equipped weapon (1 = bare hands) */
    int wtype;       /* equipped weapon type (attackMotions index) */
} actor_t;

typedef struct {
    int id, hidden;
    int hp, mp;
    int32_t prm[8];
    char name[48], battler[64];
    img_t *img;
    int states[MAX_STATES], state_turns[MAX_STATES];
    int slot;               /* this turn's action is not taken yet */
    int hold;               /* target of the action that is ending */
    int last;               /* index of the last target, for forced actions */
    int action_n;
    int32_t acts[4][5];     /* skill, rating, condition, two parameters */
    int sx, sy;             /* Troops.json position (816x624 space) */
    choice_t c;
    int ex, white, fade;
} enemy_t;

#define MAX_TARGETS 40
#define MAX_LIST 220
typedef struct { const char *name; int mode, stype; } cmd_t;

/* The running battle, see fhbattle.c. */
static struct {
    int active, phase, back, step, wait, frame;
    int turn, ex;           /* ex: -1 before the first turn, 1 extra turn */
    int result, abort, can_escape, can_lose, escape_fails;
    int prev_buttons;
    evb_t *troop;
    int enemy_n;
    enemy_t enemies[MAX_ENEMIES];
    unsigned char page_done[32];
    int reserved;           /* common event of the last action */
    int forced;             /* battler of a forced action (command 339) */
    choice_t forced_choice;
    int order[2 * MAX_ENEMIES], order_n, order_i;
    int user, counter[8], counter_n, ended, targets[MAX_TARGETS], target_n;
    const action_t *act;
    int cur;                /* actor choosing a command */
    int mode, sel, scroll, cmd_sel, from, from_sel, from_scroll, last_target;
    cmd_t cmd[8];
    int cmd_n, list[MAX_LIST], list_n;
    choice_t pick;
    char title[128];
    struct { int x, y, ttl; unsigned col; char s[12]; } popups[16];
    int popup_n;
    img_t *bb1;
} B;
static img_t *g_icons;      /* IconSet, kept after the first battle */

enum { P_START, P_INPUT, P_TURN, P_ACTION, P_TURNEND, P_OVER };
enum { M_PARTY, M_CMD, M_SKILL, M_ITEM, M_ENEMY, M_ALLY };
enum { K_ACTOR, K_CLASS, K_WEAPON, K_ARMOR, K_STATE, K_ENEMY, K_COUNT };
enum { ST_RESTR, ST_AUTO, ST_MIN, ST_MAX, ST_BYDMG, ST_CHANCE, ST_BATTLEEND,
       ST_BYRESTR, ST_MOTION, ST_ICON, ST_FLAGS, ST_PRIORITY };
#define FL_HP_LEFT_1 1
#define FL_TAUNT 2
#define FL_FORCE_CRIT 4

#define SX(x) ((x) * 272 / 624 + 62)
#define SY(y) ((y) * 272 / 624)
#define ACTOR_FEET SY(444)
#define ACTOR_X(i) SX(102 + 204 * (i))

typedef struct { short code, data; float value; } trait_t;

static struct {
    void *blob;
    int n[K_COUNT];
    const int32_t (*rows[K_COUNT])[2];
    const int32_t (*states)[12];
    const int32_t (*enemies)[32];
    const int32_t (*weapons)[2];
    const trait_t *traits;
    const char *strs;
} R;


static int load_rules(struct game *g);
static actor_t A[MV_MAX_PARTY];
static int party_n;

/* Actors outside the party, by id (NULL: still as in the database). */
static actor_t *roster[BATTLE_LOOKS];
static int actor_load(struct game *g, int id, actor_t *a);

static actor_t *actor_ptr(struct game *g, int id)
{
    for (int i = 0; i < party_n; i++)
        if (A[i].id == id)
            return &A[i];
    if (id <= 0 || id >= BATTLE_LOOKS)
        return NULL;
    if (!roster[id] && (roster[id] = malloc(sizeof(actor_t))) != NULL &&
        actor_load(g, id, roster[id]) < 0) {
        free(roster[id]);
        roster[id] = NULL;
    }
    return roster[id];
}

void battle_roster_reset(void)
{
    for (int i = 0; i < BATTLE_LOOKS; i++) {
        free(roster[i]);
        roster[i] = NULL;
    }
}

int battle_in_party(int actor)
{
    for (int i = 0; i < party_n; i++)
        if (A[i].id == actor)
            return 1;
    return 0;
}

const char *battle_actor_name(struct game *g, int actor)
{
    actor_t *a = actor_ptr(g, actor);
    return a ? a->name : "";
}

int battle_actor_value(struct game *g, int actor, int what)
{
    actor_t *a = actor_ptr(g, actor);
    if (!a)
        return 0;
    switch (what) {
    case AV_LEVEL: return a->level;
    case AV_EXP: return a->exp;
    case AV_HP: return a->hp;
    case AV_MP: return a->mp;
    case AV_PARAM: return a->mhp;
    case AV_PARAM + 1: return a->mmp;
    case AV_PARAM + 2: return a->atk;
    case AV_PARAM + 3: return a->def;
    case AV_PARAM + 4: return a->mat;
    case AV_PARAM + 5: return a->mdf;
    case AV_PARAM + 6: return a->agi;
    case AV_PARAM + 7: return a->luk;
    case AV_CLASS: return a->class_id;
    }
    return 0;
}

int battle_actor_has_skill(struct game *g, int actor, int skill)
{
    actor_t *a = actor_ptr(g, actor);
    for (int i = 0; a && i < a->skill_n; i++)
        if (a->skills[i] == skill)
            return 1;
    return 0;
}

int battle_actor_has_state(struct game *g, int actor, int state)
{
    actor_t *a = actor_ptr(g, actor);
    if (!a || state <= 0 || state >= MAX_STATES)
        return 0;
    return state == 1 ? a->hp <= 0 : a->states[state] != 0;
}

int battle_actor_has_equip(struct game *g, int actor, int weapon, int id)
{
    actor_t *a = actor_ptr(g, actor);
    for (int i = weapon ? 0 : 1; a && i < (weapon ? 1 : 5); i++)
        if (a->equips[i] == id)
            return 1;
    return 0;
}

int battle_actor_equip_id(struct game *g, int actor, int etype)
{
    actor_t *a = actor_ptr(g, actor);
    return a && etype >= 1 && etype <= 5 ? a->equips[etype - 1] : 0;
}

int battle_party_has_equip(int weapon, int id)
{
    for (int i = 0; i < party_n; i++)
        for (int k = weapon ? 0 : 1; k < (weapon ? 1 : 5); k++)
            if (A[i].equips[k] == id)
                return 1;
    return 0;
}

/* Runs over one actor, or over the party for id 0. */
#define EACH_ACTOR(g, id, a) \
    for (int i_ = 0; i_ < ((id) ? 1 : party_n); i_++) \
        for (actor_t *a = (id) ? actor_ptr(g, id) : &A[i_]; a; a = NULL)

static void battle_bind(struct game *g);
static void add_state(int b, int s);
static void remove_state(int b, int s);
static void clear_result(int b);

void battle_actor_state(struct game *g, int actor, int state, int add)
{
    if (state <= 0 || state >= MAX_STATES)
        return;
    EACH_ACTOR(g, actor, a) {
        if (state == 1) {
            if (add) {
                a->hp = 0;
                memset(a->states, 0, sizeof(a->states));
            } else if (a->hp <= 0) {
                a->hp = 1;
            }
        } else {
            int was = a->states[state] != 0;
            battle_bind(g);
            if (add && state < R.n[K_STATE])
                add_state(a->id, state);        /* resistances, turns, restriction */
            else if (!add)
                remove_state(a->id, state);
            clear_result(a->id);
            if (was != (a->states[state] != 0))
                plat_log("actor %d: state %d %s", a->id, state, add ? "on" : "off");
        }
    }
}

void battle_actor_recover(struct game *g, int actor)
{
    EACH_ACTOR(g, actor, a) {
        a->hp = a->mhp;
        a->mp = a->mmp;
        memset(a->states, 0, sizeof(a->states));
    }
}

void battle_actor_set_maxhp(struct game *g, int actor, int value)
{
    battle_actor_add_param(g, actor, 0,
                           value - battle_actor_value(g, actor, AV_PARAM));
}

static struct {
    int loaded;
    json_doc skill_doc, item_doc;
    void *skill_blob, *item_blob;
    action_t skills[MAX_ACTIONS];
    action_t items[MAX_ACTIONS];
    char battle_bgm[64];
    int battle_bgm_vol;
    char victory_me[64];
    int victory_me_vol;
    char defeat_me[64];
    int defeat_me_vol;
    /* System.json attackMotions: weapon type -> SV motion/weapon image. */
    int atk_n;
    int atk_type[16];
    int atk_wid[16];
    int magic_n;
    int magic[16];      /* System.json magicSkills skill-type ids */
} D;

static int battle_bgm_on;

/* --- database ----------------------------------------------------------- */

static int load_json(const char *dir, const char *name, json_doc *doc,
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

static int stat_row(json_doc *doc, int obj, int row, int level)
{
    int params = json_get(doc, obj, "params");
    int r = json_at(doc, params, row);
    int v = 0;
    json_int(doc, json_at(doc, r, level), &v);
    return v;
}

static void add_skill(actor_t *a, int id)
{
    if (id <= 0 || id >= MAX_ACTIONS || a->skill_n >= MAX_SKILLS)
        return;
    for (int i = 0; i < a->skill_n; i++)
        if (a->skills[i] == id)
            return;
    a->skills[a->skill_n++] = id;
}

/* Adds an equipped weapon/armor's params to the actor. */
static void add_equip_params(json_doc *doc, int obj, actor_t *a)
{
    if (obj < 0)
        return;
    int params = json_get(doc, obj, "params");
    int v[8] = {0};
    for (int i = 0; i < 8; i++)
        json_int(doc, json_at(doc, params, i), &v[i]);
    a->mhp += v[0];
    a->mmp += v[1];
    a->atk += v[2];
    a->def += v[3];
    a->mat += v[4];
    a->mdf += v[5];
    a->agi += v[6];
    a->luk += v[7];
}

static void apply_extra(actor_t *a)
{
    a->mhp += a->extra[0];
    a->mmp += a->extra[1];
    a->atk += a->extra[2];
    a->def += a->extra[3];
    a->mat += a->extra[4];
    a->mdf += a->extra[5];
    a->agi += a->extra[6];
    a->luk += a->extra[7];
}

static void apply_equips(struct game *g, actor_t *a)
{
    void *wblob = NULL, *ablob = NULL;
    json_doc wdoc, adoc;
    int wok = load_json(g->game_dir, "Weapons.json", &wdoc, &wblob) == 0;
    int aok = load_json(g->game_dir, "Armors.json", &adoc, &ablob) == 0;
    a->wtype = 0;
    a->weapon_anim = 1;   /* Game_Actor.bareHandsAnimationId */
    for (int slot = 0; slot < 5; slot++) {
        int id = a->equips[slot];
        if (id <= 0)
            continue;
        int etype = slot + 1;
        if (etype == 1) {
            if (wok) {
                int wobj = json_at(&wdoc, 0, id);
                add_equip_params(&wdoc, wobj, a);
                json_int(&wdoc, json_get(&wdoc, wobj, "wtypeId"),
                         &a->wtype);
                json_int(&wdoc, json_get(&wdoc, wobj, "animationId"),
                         &a->weapon_anim);
            }
        } else if (aok) {
            add_equip_params(&adoc, json_at(&adoc, 0, id), a);
        }
    }
    if (wok) {
        json_free(&wdoc);
        plat_free_file(wblob);
    }
    if (aok) {
        json_free(&adoc);
        plat_free_file(ablob);
    }
}

static void load_class_stats(struct game *g, actor_t *a)
{
    if (a->class_id <= 0)
        return;
    void *blob = NULL;
    json_doc cdoc;
    if (load_json(g->game_dir, "Classes.json", &cdoc, &blob) != 0)
        return;
    int cls = json_at(&cdoc, 0, a->class_id);
    if (cls >= 0) {
        int lv = a->level;   /* MV indexes params[param][level] */
        a->mhp = stat_row(&cdoc, cls, 0, lv);
        a->mmp = stat_row(&cdoc, cls, 1, lv);
        a->atk = stat_row(&cdoc, cls, 2, lv);
        a->def = stat_row(&cdoc, cls, 3, lv);
        a->mat = stat_row(&cdoc, cls, 4, lv);
        a->mdf = stat_row(&cdoc, cls, 5, lv);
        a->agi = stat_row(&cdoc, cls, 6, lv);
        a->luk = stat_row(&cdoc, cls, 7, lv);
        int learn = json_get(&cdoc, cls, "learnings");
        int n = json_count(&cdoc, learn);
        for (int i = 0; i < n; i++) {
            int lt = json_at(&cdoc, learn, i);
            if (lt < 0)
                continue;
            int lvl = 1, sid = 0;
            json_int(&cdoc, json_get(&cdoc, lt, "level"), &lvl);
            json_int(&cdoc, json_get(&cdoc, lt, "skillId"), &sid);
            if (lvl <= a->level)
                add_skill(a, sid);
        }
        a->cri = 0;
        a->cev = 0;
        int traits = json_get(&cdoc, cls, "traits");
        int tn = json_count(&cdoc, traits);
        for (int i = 0; i < tn; i++) {
            int t = json_at(&cdoc, traits, i);
            if (t < 0)
                continue;
            int code = 0, data = 0;
            double value = 0;
            json_int(&cdoc, json_get(&cdoc, t, "code"), &code);
            json_int(&cdoc, json_get(&cdoc, t, "dataId"), &data);
            json_double(&cdoc, json_get(&cdoc, t, "value"), &value);
            if (code == 22 && data == 2)
                a->cri += value;
            else if (code == 22 && data == 3)
                a->cev += value;
        }
    }
    json_free(&cdoc);
    plat_free_file(blob);
}

/* Game_Actor.expForLevel; the class table is read once. */
static int exp_for_level(struct game *g, int class_id, int level)
{
    static int (*params)[4], count;
    void *blob = NULL;
    json_doc doc;
    if (!params && load_json(g->game_dir, "Classes.json", &doc, &blob) == 0) {
        count = json_count(&doc, 0);
        params = calloc((size_t)count, sizeof(*params));
        for (int c = 1; params && c < count; c++)
            for (int k = 0; k < 4; k++)
                json_int(&doc, json_at(&doc, json_get(&doc, json_at(&doc, 0, c),
                                                      "expParams"), k),
                         &params[c][k]);
        json_free(&doc);
        plat_free_file(blob);
    }
    if (!params || class_id <= 0 || class_id >= count || level < 2)
        return 0;
    const int *p = params[class_id];
    return (int)(p[0] * pow(level - 1, 0.9 + p[2] / 250.0) * level * (level + 1) /
                 (6 + level * level / 50.0 / p[3]) + (level - 1) * p[1] + 0.5);
}

static void refresh_stats(struct game *g, actor_t *a);

/* Game_Actor.changeExp: the level follows, up and down.  Experience is this
 * game's hunger meter. */
static void actor_set_exp(struct game *g, actor_t *a, int exp)
{
    int old = a->level;
    a->exp = exp < 0 ? 0 : exp;
    while (a->level < 99 && a->exp >= exp_for_level(g, a->class_id, a->level + 1))
        a->level++;
    while (a->level > 1 && a->exp < exp_for_level(g, a->class_id, a->level))
        a->level--;
    if (a->level != old)
        refresh_stats(g, a);
}

/* Command 322: actor images changed by the story, kept in the save file. */
static battle_look g_looks[BATTLE_LOOKS];

static battle_face g_faces[BATTLE_LOOKS];
static battle_music g_music[3];

battle_face *battle_faces(void)
{
    return g_faces;
}

battle_music *battle_musics(void)
{
    return g_music;
}

const char *battle_party_sheet(int i, int *index)
{
    if (i < 0 || i >= party_n || !A[i].sheet[0])
        return NULL;
    *index = A[i].sheet_index;
    return A[i].sheet;
}

const char *battle_party_face(int i, int *index)
{
    if (i < 0 || i >= party_n)
        return NULL;
    int id = A[i].id;
    if (id > 0 && id < BATTLE_LOOKS && g_faces[id].set) {
        *index = g_faces[id].index;
        return g_faces[id].name;
    }
    *index = A[i].face_index;
    return A[i].face;
}

const char *battle_party_nick(int i)
{
    return i >= 0 && i < party_n ? A[i].nick : NULL;
}

void battle_actor_set_face(int actor_id, const char *name, int index)
{
    if (actor_id <= 0 || actor_id >= BATTLE_LOOKS)
        return;
    g_faces[actor_id].set = 1;
    g_faces[actor_id].index = index;
    snprintf(g_faces[actor_id].name, sizeof(g_faces[actor_id].name), "%s",
             name);
}

battle_look *battle_looks(void)
{
    return g_looks;
}

static void apply_look(actor_t *a)
{
    if (a->id <= 0 || a->id >= BATTLE_LOOKS)
        return;
    const battle_look *l = &g_looks[a->id];
    if (l->set & 1) {
        snprintf(a->sheet, sizeof(a->sheet), "%s", l->sheet);
        a->sheet_index = l->sheet_index;
    }
    if (l->set & 2)
        snprintf(a->battler, sizeof(a->battler), "%s", l->battler);
}

void battle_actor_set_look(int actor_id, const char *sheet, int index,
                           const char *battler)
{
    if (actor_id <= 0 || actor_id >= BATTLE_LOOKS)
        return;
    battle_look *l = &g_looks[actor_id];
    if (sheet) {
        l->set |= 1;
        snprintf(l->sheet, sizeof(l->sheet), "%s", sheet);
        l->sheet_index = index;
    }
    if (battler) {
        l->set |= 2;
        snprintf(l->battler, sizeof(l->battler), "%s", battler);
    }
    for (int i = 0; i < party_n; i++)
        if (A[i].id == actor_id)
            apply_look(&A[i]);
    if (roster[actor_id])
        apply_look(roster[actor_id]);
}

const char *battle_leader_sheet(int *index)
{
    if (party_n <= 0 || !A[0].sheet[0])
        return NULL;
    *index = A[0].sheet_index;
    return A[0].sheet;
}

static int actor_load(struct game *g, int id, actor_t *a)
{
    memset(a, 0, sizeof(*a));
    a->id = id;

    void *blob = NULL;
    json_doc doc;
    if (load_json(g->game_dir, "Actors.json", &doc, &blob) < 0)
        return -1;
    int obj = json_at(&doc, 0, id);
    if (obj < 0) {
        json_free(&doc);
        plat_free_file(blob);
        return -1;
    }
    json_string(&doc, json_get(&doc, obj, "name"), a->name, sizeof(a->name));
    json_string(&doc, json_get(&doc, obj, "battlerName"), a->battler,
                sizeof(a->battler));
    json_string(&doc, json_get(&doc, obj, "characterName"), a->sheet,
                sizeof(a->sheet));
    json_int(&doc, json_get(&doc, obj, "characterIndex"), &a->sheet_index);
    json_string(&doc, json_get(&doc, obj, "faceName"), a->face,
                sizeof(a->face));
    json_int(&doc, json_get(&doc, obj, "faceIndex"), &a->face_index);
    json_string(&doc, json_get(&doc, obj, "nickname"), a->nick,
                sizeof(a->nick));
    apply_look(a);
    json_int(&doc, json_get(&doc, obj, "classId"), &a->class_id);
    json_int(&doc, json_get(&doc, obj, "initialLevel"), &a->level);
    int eq = json_get(&doc, obj, "equips");
    for (int i = 0; i < 5; i++)
        json_int(&doc, json_at(&doc, eq, i), &a->equips[i]);
    if (a->level < 1)
        a->level = 1;
    json_free(&doc);
    plat_free_file(blob);

    load_class_stats(g, a);
    if (a->mhp <= 0)
        a->mhp = 100;
    apply_equips(g, a);
    apply_extra(a);
    a->hp = a->mhp;
    a->mp = a->mmp;
    a->exp = exp_for_level(g, a->class_id, a->level);
    plat_log("battle: actor %d %s lv%d hp %d mp %d atk %d mat %d def %d mdf %d",
             id, a->name, a->level, a->mhp, a->mmp, a->atk, a->mat, a->def,
             a->mdf);
    return 0;
}

int battle_load_party(struct game *g)
{
    party_n = 0;
    void *blob = NULL;
    json_doc doc;
    if (load_json(g->game_dir, "System.json", &doc, &blob) == 0) {
        int arr = json_get(&doc, 0, "partyMembers");
        int n = json_count(&doc, arr);
        for (int i = 0; i < n && party_n < MV_MAX_PARTY; i++) {
            int id = 0;
            json_int(&doc, json_at(&doc, arr, i), &id);
            if (id > 0 && actor_load(g, id, &A[party_n]) == 0)
                party_n++;
        }
        json_free(&doc);
        plat_free_file(blob);
    }
    if (party_n == 0 && actor_load(g, 1, &A[party_n]) == 0)
        party_n = 1;
    plat_log("battle: party %d actor(s)", party_n);
    return party_n;
}

int battle_party_count(void)
{
    return party_n;
}

const char *battle_party_name(int i)
{
    if (i < 0 || i >= party_n)
        return "?";
    return A[i].name;
}

int battle_party_actor_id(int i)
{
    if (i < 0 || i >= party_n)
        return 0;
    return A[i].id;
}

void battle_party_stats(int i, int *hp, int *mp, int *mhp, int *mmp)
{
    if (i < 0 || i >= party_n) {
        *hp = *mp = *mhp = *mmp = 0;
        return;
    }
    *hp = A[i].hp;
    *mp = A[i].mp;
    *mhp = A[i].mhp;
    *mmp = A[i].mmp;
}

void battle_party_get(int i, int *hp, int *mp)
{
    if (i < 0 || i >= party_n) {
        *hp = *mp = 0;
        return;
    }
    *hp = A[i].hp;
    *mp = A[i].mp;
}

int battle_party_exp(int i)
{
    if (i < 0 || i >= party_n)
        return 0;
    return A[i].exp;
}

int battle_party_equip_id(int i, int etype)
{
    if (i < 0 || i >= party_n || etype < 1 || etype > 5)
        return 0;
    return A[i].equips[etype - 1];
}

void battle_party_params(int i, int *atk, int *def, int *mat, int *mdf)
{
    if (i < 0 || i >= party_n) {
        *atk = *def = *mat = *mdf = 0;
        return;
    }
    *atk = A[i].atk;
    *def = A[i].def;
    *mat = A[i].mat;
    *mdf = A[i].mdf;
}

/* Recomputes the parameters after a change; HP and MP stay. */
static void refresh_stats(struct game *g, actor_t *a)
{
    int hp = a->hp, mp = a->mp, n = a->skill_n;
    static int known[MAX_SKILLS];
    memcpy(known, a->skills, sizeof(known));
    load_class_stats(g, a);
    memcpy(a->skills, known, sizeof(known));    /* keep what was forgotten */
    a->skill_n = n;
    apply_equips(g, a);
    apply_extra(a);
    a->hp = hp > a->mhp ? a->mhp : hp;
    a->mp = mp > a->mmp ? a->mmp : mp;
}

void battle_actor_equip(struct game *g, int actor_id, int etype, int item_id)
{
    actor_t *a = actor_ptr(g, actor_id);
    if (!a || etype < 1 || etype > 5)
        return;
    a->equips[etype - 1] = item_id;
    refresh_stats(g, a);
}

void battle_party_discard(struct game *g, int weapon, int id, int n)
{
    for (int i = 0; i < party_n; i++)
        for (int s = weapon ? 0 : 1; n > 0 && s < (weapon ? 1 : 5); s++)
            if (A[i].equips[s] == id) {
                battle_actor_equip(g, A[i].id, s + 1, 0);
                n--;
            }
}

void battle_actor_set_name(struct game *g, int actor_id, const char *name)
{
    actor_t *a = actor_ptr(g, actor_id);
    if (a)
        snprintf(a->name, sizeof(a->name), "%s", name);
}

void battle_actor_set_nick(struct game *g, int actor_id, const char *nick)
{
    actor_t *a = actor_ptr(g, actor_id);
    if (a)
        snprintf(a->nick, sizeof(a->nick), "%s", nick);
}

void battle_party_change_hp(struct game *g, int actor_id, int delta, int allow_ko)
{
    EACH_ACTOR(g, actor_id, a) {
        if (a->hp <= 0)
            continue;                   /* the dead stay dead */
        a->hp += delta;
        if (a->hp > a->mhp) a->hp = a->mhp;
        if (a->hp < (allow_ko ? 0 : 1)) a->hp = allow_ko ? 0 : 1;
        if (a->hp == 0)
            memset(a->states, 0, sizeof(a->states));
    }
}

/* Test/debug hook: force an enemy's HP (battlehp.txt). */
void battle_enemy_set_hp(struct game *g, int index, int hp)
{
    (void)g;
    if (index < 0 || index >= B.enemy_n)
        return;
    B.enemies[index].hp = hp;
    if (B.enemies[index].hp < 0)
        B.enemies[index].hp = 0;
    plat_log("battle: enemy %d hp forced to %d", index, B.enemies[index].hp);
}

void battle_party_change_mp(struct game *g, int actor_id, int delta)
{
    EACH_ACTOR(g, actor_id, a) {
        a->mp += delta;
        if (a->mp > a->mmp) a->mp = a->mmp;
        if (a->mp < 0) a->mp = 0;
    }
}

void battle_actor_learn(struct game *g, int actor_id, int skill, int forget)
{
    EACH_ACTOR(g, actor_id, a) {
        if (!forget) {
            add_skill(a, skill);
            continue;
        }
        for (int k = 0; k < a->skill_n; k++)
            if (a->skills[k] == skill) {
                memmove(&a->skills[k], &a->skills[k + 1],
                        sizeof(a->skills[0]) * (size_t)(a->skill_n - k - 1));
                a->skill_n--;
                break;
            }
    }
}

void battle_actor_add_param(struct game *g, int actor_id, int param, int delta)
{
    if (param < 0 || param > 7 || delta == 0)
        return;
    EACH_ACTOR(g, actor_id, a) {
        a->extra[param] += delta;
        refresh_stats(g, a);
    }
}

void battle_actor_change_level(struct game *g, int actor_id, int delta)
{
    EACH_ACTOR(g, actor_id, a) {
        int level = a->level + delta;
        level = level < 1 ? 1 : level > 99 ? 99 : level;
        actor_set_exp(g, a, exp_for_level(g, a->class_id, level));
    }
}

/* Command 315 */
void battle_actor_change_exp(struct game *g, int actor, int delta)
{
    EACH_ACTOR(g, actor, a) {
        actor_set_exp(g, a, a->exp + delta);
    }
}

/* For evdiff.inc: fresh actors for every run, and the numbers of one. */
static actor_t *evd_snap;

void battle_evd_reset(struct game *g, const int *ids, int n)
{
    if (!evd_snap) {
        party_n = 0;
        battle_roster_reset();
        evd_snap = calloc(BATTLE_LOOKS, sizeof(actor_t));
        for (int i = 1; i < BATTLE_LOOKS; i++) {
            actor_t *a = actor_ptr(g, i);
            if (a)
                evd_snap[i] = *a;
        }
    }
    for (int i = 1; i < BATTLE_LOOKS; i++)
        if (roster[i])
            *roster[i] = evd_snap[i];
    party_n = n;
    for (int i = 0; i < n; i++) {
        A[i] = evd_snap[ids[i]];
        A[i].sv = NULL;
    }
}

int battle_evd_actor(struct game *g, int id, int *out, const char **name,
                     const char **nick)
{
    const actor_t *a = actor_ptr(g, id);
    int n = 0;
    if (!a)
        return 0;
    out[n++] = a->level;
    out[n++] = a->hp;
    out[n++] = a->mp;
    out[n++] = a->class_id;
    for (int e = 0; e < 5; e++)
        out[n++] = a->equips[e];
    unsigned st = 0, sk = 0;
    for (int s = 1; s < 400; s++)
        if (battle_actor_has_state(g, id, s))
            st += (unsigned)s * 2654435761u ^ (unsigned)s;
    for (int k = 0; k < a->skill_n; k++)
        sk += (unsigned)a->skills[k] * 2654435761u ^ (unsigned)a->skills[k];
    out[n++] = (int)st;
    out[n++] = (int)sk;
    *name = a->name;
    *nick = a->nick;
    return n;
}

/* The save file holds every actor met so far, whole. */
int battle_save_actors(FILE *f)
{
    int head[3] = {(int)sizeof(actor_t), party_n, 0};
    for (int i = 0; i < BATTLE_LOOKS; i++)
        head[2] += roster[i] != NULL;
    fwrite(head, sizeof(head), 1, f);
    for (int i = 0; i < party_n + BATTLE_LOOKS; i++) {
        const actor_t *a = i < party_n ? &A[i] : roster[i - party_n];
        if (!a)
            continue;
        actor_t copy = *a;
        copy.sv = NULL;
        if (fwrite(&copy, sizeof(copy), 1, f) != 1)
            return -1;
    }
    return 0;
}

int battle_load_actors(FILE *f)
{
    int head[3];
    if (fread(head, sizeof(head), 1, f) != 1 || head[0] != (int)sizeof(actor_t) ||
        head[1] < 0 || head[1] > MV_MAX_PARTY || head[2] < 0 ||
        head[2] > BATTLE_LOOKS)
        return -1;
    battle_free();
    battle_roster_reset();
    party_n = 0;
    for (int i = 0; i < head[1]; i++) {
        if (fread(&A[i], sizeof(actor_t), 1, f) != 1)
            return -1;
        A[i].sv = NULL;
        party_n = i + 1;
    }
    for (int i = 0; i < head[2]; i++) {
        actor_t a, *r;
        if (fread(&a, sizeof(a), 1, f) != 1 || a.id <= 0 || a.id >= BATTLE_LOOKS)
            return -1;
        a.sv = NULL;
        a.sv_name[0] = 0;
        if ((r = roster[a.id] = malloc(sizeof(a))) != NULL)
            *r = a;
    }
    return 0;
}

void battle_party_restore_exp(struct game *g, const int *exp, int n)
{
    for (int i = 0; i < n && i < party_n; i++) {
        actor_set_exp(g, &A[i], exp[i]);
    }
}

void battle_party_restore_equips(struct game *g, const int *eq, int n)
{
    for (int i = 0; i < n && i < party_n; i++) {
        for (int s = 0; s < 5; s++)
            A[i].equips[s] = eq[i * 5 + s];
        int hp = A[i].hp, mp = A[i].mp;
        load_class_stats(g, &A[i]);
        apply_equips(g, &A[i]);
        apply_extra(&A[i]);
        A[i].hp = hp > A[i].mhp ? A[i].mhp : hp;
        A[i].mp = mp > A[i].mmp ? A[i].mmp : mp;
        plat_log("battle: restore equip actor %d weapon %d atk %d def %d",
                 A[i].id, A[i].equips[0], A[i].atk, A[i].def);
    }
}

int battle_party_change(struct game *g, int actor_id, int add)
{
    if (actor_id <= 0)
        return -1;
    int at = -1;
    for (int i = 0; i < party_n; i++)
        if (A[i].id == actor_id) {
            at = i;
            break;
        }
    if (add) {
        if (at >= 0 || party_n >= MV_MAX_PARTY)
            return 0;
        actor_t *r = actor_ptr(g, actor_id);
        if (r) {
            A[party_n] = *r;
            A[party_n].sv = NULL;
            party_n++;
            plat_log("battle: party adds actor %d (%d total)", actor_id,
                     party_n);
            return 1;
        }
        return -1;
    }
    if (at < 0)
        return 0;
    if (actor_id < BATTLE_LOOKS &&
        (roster[actor_id] || (roster[actor_id] = malloc(sizeof(actor_t)))))
        *roster[actor_id] = A[at];
    if (actor_id < BATTLE_LOOKS && roster[actor_id])
        roster[actor_id]->sv = NULL;
    img_free(A[at].sv);
    for (int i = at; i < party_n - 1; i++)
        A[i] = A[i + 1];
    party_n--;
    memset(&A[party_n], 0, sizeof(A[party_n]));
    plat_log("battle: party removes actor %d (%d left)", actor_id, party_n);
    return 1;
}

void battle_party_restore(struct game *g, const int *ids, const int *hp,
                         const int *mp, int n)
{
    party_n = 0;
    for (int i = 0; i < n && i < MV_MAX_PARTY; i++) {
        if (ids[i] <= 0 || party_n >= MV_MAX_PARTY)
            continue;
        if (actor_load(g, ids[i], &A[party_n]) == 0) {
            int at = party_n;
            A[at].hp = hp[i] > 0 ? hp[i] : 1;
            A[at].mp = mp[i] > 0 ? mp[i] : 0;
            if (A[at].hp > A[at].mhp)
                A[at].hp = A[at].mhp;
            if (A[at].mp > A[at].mmp)
                A[at].mp = A[at].mmp;
            party_n++;
        }
    }
    if (party_n == 0)
        battle_load_party(g);
    plat_log("battle: restored party %d", party_n);
}

int battle_set_party_ids(struct game *g, const int *ids, int n)
{
    party_n = 0;
    for (int i = 0; i < n && i < MV_MAX_PARTY; i++)
        if (ids[i] > 0 && actor_load(g, ids[i], &A[party_n]) == 0)
            party_n++;
    return party_n;
}

void battle_set_party(int hp, int mp)
{
    if (party_n > 0) {
        A[0].hp = hp;
        A[0].mp = mp;
        if (A[0].hp > A[0].mhp)
            A[0].hp = A[0].mhp;
        if (A[0].mp > A[0].mmp)
            A[0].mp = A[0].mmp;
    }
}

void battle_reset_party(void)
{
    for (int i = 0; i < party_n; i++) {
        A[i].hp = A[i].mhp;
        A[i].mp = A[i].mmp;
    }
}

/* Actor restore needs the game directory; game_load sets it in the save
 * header path.  This helper is replaced below by battle_party_restore_game. */

static void free_enemies(void)
{
    for (int i = 0; i < B.enemy_n; i++) {
        if (B.enemies[i].img) {
            img_free(B.enemies[i].img);
            B.enemies[i].img = NULL;
        }
    }
    B.enemy_n = 0;
}

static void free_actor_sv(void)
{
    for (int i = 0; i < MV_MAX_PARTY; i++) {
        img_free(A[i].sv);
        A[i].sv = NULL;
    }
}

void battle_free(void)
{
    battle_abort();
    free_enemies();
    free_actor_sv();
    if (B.bb1) {
        img_free(B.bb1);
        B.bb1 = NULL;
    }
    if (D.loaded) {
        json_free(&D.skill_doc);
        json_free(&D.item_doc);
        if (D.skill_blob)
            plat_free_file(D.skill_blob);
        if (D.item_blob)
            plat_free_file(D.item_blob);
        D.skill_blob = D.item_blob = NULL;
        D.loaded = 0;
    }
}

/* --- actions ------------------------------------------------------------ */

static void extract_effects(json_doc *doc, int obj, action_t *act)
{
    int effects = json_get(doc, obj, "effects");
    int n = json_count(doc, effects);
    for (int i = 0; i < n; i++) {
        int e = json_at(doc, effects, i);
        if (e < 0)
            continue;
        int code = 0, data = 0, value1 = 0, value2 = 0;
        json_int(doc, json_get(doc, e, "code"), &code);
        json_int(doc, json_get(doc, e, "dataId"), &data);
        json_int(doc, json_get(doc, e, "value1"), &value1);
        json_int(doc, json_get(doc, e, "value2"), &value2);
        /* value1 can be a rate such as 0.5 or -0.5 (json_int truncates). */
        double rate = 0;
        json_double(doc, json_get(doc, e, "value1"), &rate);
        if (code == 11) {
            act->hp_rate = (int)(rate * 100);
            act->hp_flat = value2;
        } else if (code == 12) {
            act->mp_rate = (int)(rate * 100);
            act->mp_flat = value2;
        } else if (code == 21 && data >= 0) {   /* 0: attack states */
            if (act->add_state_n < 8) {
                act->add_state[act->add_state_n] = data;
                act->add_chance[act->add_state_n] =
                    rate > 0 ? rate : 1.0;
                act->add_state_n++;
            }
        } else if (code == 22 && data > 0) {
            if (act->del_state_n < 8)
                act->del_state[act->del_state_n++] = data;
        } else if (code == 41) {
            act->escape = 1;
        } else if (code == 42) {
            act->grow_param = data;
            act->grow_value = value1;
        } else if (code == 43) {
            act->learn = data;
        } else if (code == 44) {
            act->common_event = data;
        }
    }
}

static void extract_action(json_doc *doc, int obj, action_t *act)
{
    memset(act, 0, sizeof(*act));
    json_int(doc, json_get(doc, obj, "id"), &act->id);
    json_string(doc, json_get(doc, obj, "name"), act->name, sizeof(act->name));
    json_int(doc, json_get(doc, obj, "mpCost"), &act->mp);
    json_int(doc, json_get(doc, obj, "scope"), &act->scope);
    act->repeats = 1;
    json_int(doc, json_get(doc, obj, "repeats"), &act->repeats);
    if (act->repeats < 1) act->repeats = 1;
    if (act->repeats > 8) act->repeats = 8;
    act->hits = 1;
    json_int(doc, json_get(doc, obj, "hits"), &act->hits);
    act->success = 100;
    json_int(doc, json_get(doc, obj, "successRate"), &act->success);
    act->stype = 0;
    json_int(doc, json_get(doc, obj, "stypeId"), &act->stype);
    json_int(doc, json_get(doc, obj, "hitType"), &act->hit_type);
    json_int(doc, json_get(doc, obj, "speed"), &act->speed);
    json_int(doc, json_get(doc, obj, "animationId"), &act->anim);
    json_int(doc, json_get(doc, obj, "occasion"), &act->occasion);
    int dmg = json_get(doc, obj, "damage");
    if (dmg >= 0) {
        json_int(doc, json_get(doc, dmg, "type"), &act->type);
        json_int(doc, json_get(doc, dmg, "variance"), &act->variance);
        json_int(doc, json_get(doc, dmg, "elementId"), &act->element);
        json_int(doc, json_get(doc, dmg, "critical"), &act->critical);
        json_string(doc, json_get(doc, dmg, "formula"), act->formula,
                    sizeof(act->formula));
    }
    int cons = 0;
    if (json_int(doc, json_get(doc, obj, "consumable"), &cons) == 0)
        act->consumable = cons;
    json_int(doc, json_get(doc, obj, "itypeId"), &act->itype);
    int msg = json_get(doc, obj, "message1");
    if (msg >= 0)
        json_string(doc, msg, act->msg1, sizeof(act->msg1));
    json_int(doc, json_get(doc, obj, "requiredWtypeId1"), &act->wtype);
    char note[256] = "";
    json_string(doc, json_get(doc, obj, "note"), note, sizeof(note));
    act->bypass_taunt = strstr(note, "Bypass Taunt") != NULL;
    extract_effects(doc, obj, act);
}

static void load_db(struct game *g)
{
    load_rules(g);
    if (D.loaded)
        return;
    memset(D.skills, 0, sizeof(D.skills));
    memset(D.items, 0, sizeof(D.items));
    if (load_json(g->game_dir, "Skills.json", &D.skill_doc, &D.skill_blob) == 0) {
        int n = json_count(&D.skill_doc, 0);
        for (int i = 1; i < n && i < MAX_ACTIONS; i++) {
            int obj = json_at(&D.skill_doc, 0, i);
            if (obj >= 0)
                extract_action(&D.skill_doc, obj, &D.skills[i]);
        }
    }
    if (load_json(g->game_dir, "Items.json", &D.item_doc, &D.item_blob) == 0) {
        int n = json_count(&D.item_doc, 0);
        for (int i = 1; i < n && i < MAX_ACTIONS; i++) {
            int obj = json_at(&D.item_doc, 0, i);
            if (obj >= 0)
                extract_action(&D.item_doc, obj, &D.items[i]);
        }
    }
    void *sblob = NULL;
    json_doc sdoc;
    if (load_json(g->game_dir, "System.json", &sdoc, &sblob) == 0) {
        int bgm = json_get(&sdoc, 0, "battleBgm");
        json_string(&sdoc, json_get(&sdoc, bgm, "name"), D.battle_bgm,
                    sizeof(D.battle_bgm));
        D.battle_bgm_vol = 90;
        json_int(&sdoc, json_get(&sdoc, bgm, "volume"), &D.battle_bgm_vol);
        int vme = json_get(&sdoc, 0, "victoryMe");
        json_string(&sdoc, json_get(&sdoc, vme, "name"), D.victory_me,
                    sizeof(D.victory_me));
        D.victory_me_vol = 90;
        json_int(&sdoc, json_get(&sdoc, vme, "volume"), &D.victory_me_vol);
        int dme = json_get(&sdoc, 0, "defeatMe");
        json_string(&sdoc, json_get(&sdoc, dme, "name"), D.defeat_me,
                    sizeof(D.defeat_me));
        D.defeat_me_vol = 90;
        json_int(&sdoc, json_get(&sdoc, dme, "volume"), &D.defeat_me_vol);
        int ms = json_get(&sdoc, 0, "magicSkills");
        int mn = json_count(&sdoc, ms);
        D.magic_n = mn > 16 ? 16 : mn;
        for (int i = 0; i < D.magic_n; i++)
            json_int(&sdoc, json_at(&sdoc, ms, i), &D.magic[i]);
        int am = json_get(&sdoc, 0, "attackMotions");
        int an = json_count(&sdoc, am);
        D.atk_n = an > 16 ? 16 : an;
        for (int i = 0; i < D.atk_n; i++) {
            int m = json_at(&sdoc, am, i);
            D.atk_type[i] = 0;
            D.atk_wid[i] = 0;
            if (m < 0)
                continue;
            json_int(&sdoc, json_get(&sdoc, m, "type"), &D.atk_type[i]);
            json_int(&sdoc, json_get(&sdoc, m, "weaponImageId"),
                     &D.atk_wid[i]);
        }
        json_free(&sdoc);
        plat_free_file(sblob);
    }
    D.loaded = 1;
    plat_log("battle: skill/item database loaded, bgm '%s'", D.battle_bgm);
}

int battle_item_type(struct game *g, int id)
{
    load_db(g);
    return id > 0 && id < MAX_ACTIONS ? D.items[id].itype : 0;
}

void battle_play_bgm(struct game *g)
{
    load_db(g);
    const char *name = g_music[0].set ? g_music[0].name : D.battle_bgm;
    if (!name[0] || battle_bgm_on)
        return;
    audio_stop_bgs();
    audio_play_bgm(name, g_music[0].set ? g_music[0].volume : D.battle_bgm_vol);
    battle_bgm_on = 1;
    plat_log("battle: bgm '%s'", name);
}

/* --- formula evaluator -------------------------------------------------- */
static void skip_ws(const char **p)
{
    while (**p == ' ' || **p == '\t')
        (*p)++;
}

static double expr(const char **p, const stats_t *a, const stats_t *b);

static double stat_lookup(const char *name, const stats_t *s)
{
    if (strcmp(name, "atk") == 0) return s->atk;
    if (strcmp(name, "def") == 0) return s->def;
    if (strcmp(name, "mat") == 0) return s->mat;
    if (strcmp(name, "mdf") == 0) return s->mdf;
    if (strcmp(name, "agi") == 0) return s->agi;
    if (strcmp(name, "mhp") == 0) return s->mhp;
    if (strcmp(name, "mmp") == 0) return s->mmp;
    if (strcmp(name, "hp") == 0) return s->hp;
    if (strcmp(name, "mp") == 0) return s->mp;
    if (strcmp(name, "luk") == 0) return s->luk;
    if (strcmp(name, "level") == 0) return s->level;
    return 0;
}

static double factor(const char **p, const stats_t *a, const stats_t *b)
{
    skip_ws(p);
    if (**p == '(') {
        (*p)++;
        double v = expr(p, a, b);
        skip_ws(p);
        if (**p == ')')
            (*p)++;
        return v;
    }
    if (**p == '-') {
        (*p)++;
        return -factor(p, a, b);
    }
    if (**p >= '0' && **p <= '9') {
        char *end = NULL;
        double v = strtod(*p, &end);
        if (end)
            *p = end;
        return v;
    }
    if ((**p >= 'a' && **p <= 'z') || (**p >= 'A' && **p <= 'Z')) {
        char name[16];
        int n = 0;
        while (((**p >= 'a' && **p <= 'z') || (**p >= 'A' && **p <= 'Z') ||
                **p == '_') && n < 15)
            name[n++] = *(*p)++;
        name[n] = 0;
        skip_ws(p);
        const stats_t *base = NULL;
        if (strcmp(name, "a") == 0)
            base = a;
        else if (strcmp(name, "b") == 0)
            base = b;
        if (base && **p == '.') {
            (*p)++;
            char field[16];
            n = 0;
            while (((**p >= 'a' && **p <= 'z') || (**p >= 'A' && **p <= 'Z') ||
                    **p == '_') && n < 15)
                field[n++] = *(*p)++;
            field[n] = 0;
            return stat_lookup(field, base);
        }
        return 0;
    }
    return 0;
}

static double term(const char **p, const stats_t *a, const stats_t *b)
{
    double v = factor(p, a, b);
    for (;;) {
        skip_ws(p);
        if (**p == '*') {
            (*p)++;
            v *= factor(p, a, b);
        } else if (**p == '/') {
            (*p)++;
            double d = factor(p, a, b);
            if (d != 0)
                v /= d;
        } else {
            return v;
        }
    }
}

static double expr(const char **p, const stats_t *a, const stats_t *b)
{
    double v = term(p, a, b);
    for (;;) {
        skip_ws(p);
        if (**p == '+') {
            (*p)++;
            v += term(p, a, b);
        } else if (**p == '-') {
            (*p)++;
            v -= term(p, a, b);
        } else {
            return v;
        }
    }
}

/* --- window helpers ----------------------------------------------------- */

#define BUI_WIN_Y 204
#define BUI_WIN_H 68
#define BUI_PAD 7

static unsigned g_ui_base;

static int brow(int i)
{
    return 211 + (i * 27 + 1) / 2;
}

static void ui_text(img_t *v, int x, int y, const char *s, unsigned col)
{
    /* MV uses a thin dark outline; at 10px a single offset shadow keeps the
     * glyphs readable without turning them into black blobs. */
    text_draw_line(v, x + 1, y + 1, s, 0x00000080);
    text_draw_line(v, x, y, s, col);
}

static void ui_text_fit(img_t *v, int x, int y, const char *s, unsigned col,
                        int maxw)
{
    text_draw_line_fit(v, x + 1, y + 1, s, 0x00000080, maxw);
    text_draw_line_fit(v, x, y, s, col, maxw);
}

static void ui_text_right(img_t *v, int right, int y, const char *s,
                          unsigned col)
{
    ui_text(v, right - text_width(s), y, s, col);
}

static void ui_text_center_fit(img_t *v, int cx, int y, const char *s,
                               unsigned col, int maxw)
{
    int w = text_width_fit(s, maxw);
    ui_text_fit(v, cx - w / 2, y, s, col, maxw);
}

#include "fhbattle.c"
