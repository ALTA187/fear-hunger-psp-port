#include <pspkernel.h>
#include <pspthreadman.h>
#include "script.h"
#include "terms.h"

#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "game.h"
#include "audio.h"
#include "battle.h"
#include "plat.h"
#include "screen.h"
#include "anim.h"

typedef struct {
    evb_t *e;
    int list;
} clist_t;

enum {
    W_NONE, W_MESSAGE, W_CHOICE, W_FRAMES, W_BATTLE, W_FADE, W_ROUTE, W_SHOP,
    W_NAME, W_ITEM, W_NUMBER, W_SCROLL
};

#define CALL_MAX 16

/* One running event list.  ctxs[0] is MV's map interpreter (it stops the
 * player); the others run parallel events and parallel common events. */
typedef struct {
    int active;
    clist_t cur;
    evb_t *hold;       /* keeps a map's lists alive after a transfer */
    int index;
    int event_index;   /* -1 for common events / no self switch context */
    int event_id;
    int page;          /* parallel map event: the page that was started */
    int wait, frames, route;
    int choice_ind, choice_cancel;
    int with_msg;      /* the message stays up beside its choices */
    int call_sp;
    clist_t call_list[CALL_MAX];
    int call_index[CALL_MAX];
    unsigned char branch[64];      /* results per indent: 111 0/1, 301 1-3 */
    int battle_result; /* last 301 result: 1 win, 2 escape, 3 defeat */
    int item_var, item_ids[MV_MAX_CHOICES];   /* command 104 */
    int turned, turned_from, turned_to, turned_map;  /* event facing the player */
    /* Older saves end here (CTX_OLD). */
    int map_id;        /* Game_Interpreter._mapId: where event_id lives */
    int call_ev[CALL_MAX], call_map[CALL_MAX];
    unsigned char call_branch[CALL_MAX][64];    /* every list has its own */
} ctx_t;
#define CTX_OLD offsetof(ctx_t, map_id)

#define PAR_MAX 230
static ctx_t ctxs[2 + PAR_MAX];        /* the last one: troop events */
#define BATTLE_CTX (&ctxs[PAR_MAX + 1])
static ctx_t *cur_ctx = ctxs;
#define S (*cur_ctx)
#define IS_MAIN (cur_ctx == ctxs)
static game *G;

static short map_ctx[MV_MAX_EVENTS];   /* event index -> ctxs slot, 0 none */
static short ce_ctx[512];              /* common event id -> slot */
static unsigned char ce_waited[512];    /* its list has waits */
static void drop_slot(short *slot);
static unsigned char unknown_seen[1024];

/* The recorder of the event comparison, see evdiff.inc. */
static int evd_on, evd_variant;
static int door_hit;                   /* test doors.inc: event that started */
static int evd_cmd(const evb_cmd *c, int ind);
static int evd_rand(void);
static int evt_cmd(const evb_cmd *c);
static int evt_ce;

/* --- parameter helpers -------------------------------------------------- */

static int count_of(const clist_t *l) { return (int)l->e->lists[l->list][1]; }

static const evb_cmd *cmd_at(const clist_t *l, int i)
{
    return i < 0 || i >= count_of(l) ? NULL
                                     : l->e->cmds + l->e->lists[l->list][0] + i;
}

static uint32_t param_w(const evb_cmd *c, int i)
{
    return i < c->n ? S.cur.e->words[c->p + (uint32_t)i] : 0;
}

static int pi(const evb_cmd *c, int i) { return evb_int(param_w(c, i)); }

static const char *ps(const evb_cmd *c, int i)
{
    return evb_str(S.cur.e, param_w(c, i));
}

static int var(int id)
{
    return id > 0 && id < MV_VARIABLES ? G->variables[id] : 0;
}

/* operand type (0 constant, 1 variable) at i, value at i + 1 */
static int operand(const evb_cmd *c, int i)
{
    return pi(c, i) == 1 ? var(pi(c, i + 1)) : pi(c, i + 1);
}

/* [operation, operand type, operand] at i: signed amount */
static int amount(const evb_cmd *c, int i)
{
    int v = operand(c, i + 1);
    return pi(c, i) == 0 ? v : -v;
}

/* [0 fixed / 1 variable, actor id] at 0: actor id, 0 = whole party */
static int actor_param(const evb_cmd *c)
{
    return pi(c, 0) == 1 ? var(pi(c, 1)) : pi(c, 1);
}

static void param_tone(const evb_cmd *c, int i, int *v)
{
    int n;
    const uint32_t *a = evb_arr(S.cur.e, param_w(c, i), &n);
    for (int k = 0; k < 4; k++)
        v[k] = a && k < n ? evb_int(a[k]) : 0;
}

static void wait_frames(int n)
{
    S.wait = W_FRAMES;
    S.frames = n < 1 ? 1 : n;
}

/* MV skipBranch: skip every following command with a deeper indent. */
static void skip_indented(int indent)
{
    const evb_cmd *c;
    while ((c = cmd_at(&S.cur, S.index)) && c->indent > indent)
        S.index++;
}

/* To just after the next command `code` at this indent. */
static void skip_past(int code, int indent)
{
    const evb_cmd *c;
    while ((c = cmd_at(&S.cur, S.index)) != NULL) {
        S.index++;
        if (c->code == code && c->indent == indent)
            return;
    }
}

/* The index of this event, -1 on another map (isOnCurrentMap). */
static void find_self(void)
{
    S.event_index = S.event_id > 0 && S.map_id == G->map_id
                        ? game_event_by_id(G, S.event_id) : -1;
}

/* Command targets: -1 player, 0 this event, > 0 event id. */
static mv_event *character(int id)
{
    if (battle_active())
        return NULL;
    if (id < 0)
        return &G->plr;
    if (S.map_id != G->map_id)
        return NULL;
    int i = id == 0 ? S.event_index : game_event_by_id(G, id);
    return i >= 0 && i < G->map.event_count ? &G->map.events[i] : NULL;
}

static void character_pos(int id, int *px, int *py)
{
    mv_event *ev = character(id);
    *px = !ev || ev == &G->plr ? G->px : ev->mpx;
    *py = !ev || ev == &G->plr ? G->py : ev->mpy;
}

/* --- conditions and variables ------------------------------------------- */

static int self_switch(const char *s)
{
    int ch = toupper((unsigned char)s[0]) - 'A';
    if (ch < 0 || ch > 3)
        return 0;
    if (S.event_index >= 0 && S.map_id == G->map_id)
        return G->self_sw[S.event_index * 4 + ch] != 0;
    return game_self_switch(G, S.map_id, S.event_id, ch);
}

static int eval_condition(const evb_cmd *c)
{
    static const int BUTTONS[][2] = {{0, 0}};
    (void)BUTTONS;
    int id = pi(c, 1);
    switch (pi(c, 0)) {
    case 0:
        return id >= 0 && id < MV_SWITCHES &&
               (G->switches[id] != 0) == (pi(c, 2) == 0);
    case 1: {
        int a = var(id), b = pi(c, 2) == 0 ? pi(c, 3) : var(pi(c, 3));
        switch (pi(c, 4)) {
        case 0: return a == b;
        case 1: return a >= b;
        case 2: return a <= b;
        case 3: return a > b;
        case 4: return a < b;
        default: return a != b;
        }
    }
    case 2:
        return S.event_id > 0 && self_switch(ps(c, 1)) == (pi(c, 2) == 0);
    case 3:
        return G->timer_on && (pi(c, 2) == 0 ? G->timer_frames / 60 >= id
                                             : G->timer_frames / 60 <= id);
    case 4:
        switch (pi(c, 2)) {
        case 0: return battle_in_party(id);
        case 1: return strcmp(battle_actor_name(G, id), ps(c, 3)) == 0;
        case 2: return battle_actor_value(G, id, AV_CLASS) == pi(c, 3);
        case 3: return battle_actor_has_skill(G, id, pi(c, 3));
        case 4: return battle_actor_has_equip(G, id, 1, pi(c, 3));
        case 5: return battle_actor_has_equip(G, id, 0, pi(c, 3));
        case 6: return battle_actor_has_state(G, id, pi(c, 3));
        }
        return 0;
    case 5: return battle_enemy_cond(id, pi(c, 2), pi(c, 3));
    case 6: {
        mv_event *ev = character(id);
        return ev && (ev == &G->plr ? G->dir : ev->direction) == pi(c, 2);
    }
    case 7: {
        int cmp = pi(c, 2);
        return cmp == 0 ? G->gold >= id : cmp == 1 ? G->gold <= id
                                                   : G->gold < id;
    }
    case 8: return game_item_count(G, id) > 0;
    case 9: return game_weapon_count(G, id) > 0 ||
                   (pi(c, 2) && battle_party_has_equip(1, id));
    case 10: return game_armor_count(G, id) > 0 ||
                    (pi(c, 2) && battle_party_has_equip(0, id));
    case 11: return game_button_pressed(G, ps(c, 1));
    }
    return 0;           /* 13 vehicle */
}

static int game_data(int type, int p1, int p2)
{
    switch (type) {
    case 0: return game_item_count(G, p1);
    case 1: return game_weapon_count(G, p1);
    case 2: return game_armor_count(G, p1);
    case 3: return battle_actor_value(G, p1, p2);
    case 4: return battle_enemy_value(p1, p2);
    case 5: {
        mv_event *ev = character(p1);
        int player = ev == &G->plr;
        if (!ev)
            return 0;
        switch (p2) {
        case 0: return player ? G->px / MV_TILE : ev->x;
        case 1: return player ? G->py / MV_TILE : ev->y;
        case 2: return player ? G->dir : ev->direction;
        /* 3, 4: screen position on MV's 816x624 screen */
        case 3: return ((player ? G->px : ev->mpx) - G->camx + MV_TILE / 2) * 816 / 480;
        case 4: return ((player ? G->py : ev->mpy) - G->camy + MV_TILE) * 624 / 272;
        }
        return 0;
    }
    case 6: return battle_party_actor_id(p1);
    case 7:
        switch (p1) {
        case 0: return G->map_id;
        case 1: return battle_party_count();
        case 2: return G->gold;
        case 4: return G->playtime;
        }
    }
    return 0;
}

static void do_variable(const evb_cmd *c)
{
    int first = pi(c, 0), last = pi(c, 1), op = pi(c, 2), kind = pi(c, 3);
    int lo = pi(c, 4), hi = pi(c, 5);
    int value = kind == 1 ? var(lo) : kind == 3 ? game_data(lo, hi, pi(c, 6))
                                                : lo;
    for (int i = first; i <= last && i < MV_VARIABLES; i++) {
        if (i < 0)
            continue;
        if (kind == 2)
            value = lo + (script_fixed >= 0 ? (int)((hi - lo + 1) * script_fixed)
                          : evd_on == 2 ? (evd_variant ? hi - lo : 0)
                          : evd_on ? evd_rand() : rand()) %
                             (hi - lo + 1 > 0 ? hi - lo + 1 : 1);
        int *v = &G->variables[i];
        switch (op) {
        case 0: *v = value; break;
        case 1: *v += value; break;
        case 2: *v -= value; break;
        case 3: *v *= value; break;
        case 4: if (value) *v /= value; break;
        case 5: if (value) *v %= value; break;
        }
    }
    G->pages_dirty = 1;
}

/* --- messages ----------------------------------------------------------- */

/* Expands MV message escapes: \C[n] is kept for per-segment colours, \CF[n]
 * selects the CustomFaceVariable face, \N[n]/ \V[n]/ \P[n] are substituted. */
static void expand_codes(game *g, const char *in, char *out, int cap)
{
    int o = 0;
    const char *p = in;
    while (*p && o < cap - 1) {
        if (*p != '\\') {
            out[o++] = *p++;
            continue;
        }
        p++;
        if (*p == '\\') {
            out[o++] = '\\';
            p++;
            continue;
        }
        if (!*p)
            break;

        if ((*p == 'n' || *p == 'N') &&
            (p[1] == '<' || ((p[1] == 'c' || p[1] == 'C') && p[2] == '<'))) {
            p = strchr(p, '<') + 1;             /* name box */
            int n = 0;
            while (*p && *p != '>') {
                if (n < (int)sizeof(g->msg_name) - 1)
                    g->msg_name[n++] = *p;
                p++;
            }
            g->msg_name[n] = 0;
            if (*p)
                p++;
            continue;
        }
        if ((*p == 'G' || *p == 'g') && !isalpha((unsigned char)p[1])) {
            o += snprintf(out + o, (size_t)(cap - o), "%s", term_currency());
            if (o > cap - 1)
                o = cap - 1;
            p++;
            continue;
        }
        if (isalpha((unsigned char)*p)) {
            char code[8];
            int n = 0;
            while (isalpha((unsigned char)*p) && n < 7) {
                code[n++] = (char)toupper((unsigned char)*p);
                p++;
            }
            code[n] = 0;
            int val = -1;
            if (*p == '[') {
                p++;
                int v = 0;
                while (*p >= '0' && *p <= '9')
                    v = v * 10 + (*p++ - '0');
                val = v;
                if (*p == ']')
                    p++;
            }
            if (!strcmp(code, "C")) {
                if (o + 8 < cap)
                    o += snprintf(out + o, (size_t)(cap - o), "\\C[%d]",
                                  val < 0 ? 0 : val);
            } else if (!strcmp(code, "CF")) {
                char name[MV_NAME_MAX];
                game_player_face_name(g, name, sizeof(name));
                game_set_face(g, name, val < 0 ? 0 : val);
            } else if (!strcmp(code, "PF")) {
                int index = 0;
                const char *face = battle_party_face(val - 1, &index);
                if (face)
                    game_set_face(g, face, index);
            } else if (!strcmp(code, "PN")) {
                const char *nick = battle_party_nick(val - 1);
                if (nick && o + 46 < cap)
                    o += snprintf(out + o, (size_t)(cap - o), "%s", nick);
            } else if (!strcmp(code, "N")) {
                if (val > 0 && val < 48 && o + 46 < cap)
                    o += snprintf(out + o, (size_t)(cap - o), "%s",
                                  g->actor_names[val]);
            } else if (!strcmp(code, "V")) {
                if (val >= 0 && val < MV_VARIABLES && o + 14 < cap)
                    o += snprintf(out + o, (size_t)(cap - o), "%d",
                                  g->variables[val]);
            } else if (!strcmp(code, "P")) {
                const char *n2 = battle_party_name(val > 0 ? val - 1 : 0);
                if (n2 && o + 46 < cap)
                    o += snprintf(out + o, (size_t)(cap - o), "%s", n2);
            }
            /* \G, \I and the rest are dropped, as MV draws them as icons. */
            continue;
        }
        if (*p && strchr("{}.|<>", *p) && o + 2 < cap) {   /* size, timing */
            out[o++] = '\\';
            out[o++] = *p;
        }
        p++;   /* \! \^ \$ are dropped: the game does not use them */
    }
    out[o] = 0;
}

static void do_message(const evb_cmd *c)
{
    game *g = G;
    game_set_face(g, ps(c, 0), pi(c, 1));
    g->msg_name[0] = 0;
    g->msg[0] = 0;
    g->msg_bg = pi(c, 2);
    g->msg_pos_type = pi(c, 3);
    int pos = 0;
    const evb_cmd *t;
    while ((t = cmd_at(&S.cur, S.index)) && t->code == 401) {
        char line[MV_MAX_TEXT];
        expand_codes(g, ps(t, 0), line, sizeof(line));
        if (pos > 0 && pos < MV_MAX_TEXT - 1)
            g->msg[pos++] = '\n';
        pos += snprintf(g->msg + pos, (size_t)(MV_MAX_TEXT - pos), "%s", line);
        if (pos > MV_MAX_TEXT - 1)
            pos = MV_MAX_TEXT - 1;
        S.index++;
    }
    if (g->msg[0]) {
        g->msg_active = 1;
        game_show_message(g);
        S.wait = W_MESSAGE;
    }
}

/* choice_text / disable_choice, for the next choices only */
static char choice_text[MV_MAX_CHOICES][64];
static unsigned char choice_dis[MV_MAX_CHOICES];

/* While the player chooses there is time to load the animations and sounds of
 * what follows (a coin toss opens 16 images). */
static void preload_after_choice(void)
{
    const evb_cmd *q;
    int found = 0;
    for (int k = S.index, n = 0; n < 80 && (q = cmd_at(&S.cur, k)); k++, n++)
        if (q->code == 212) {
            anim_preload(pi(q, 1));
            found = 1;
        }
    if (found)
        audio_preload_soon();
}

static void do_choice(const evb_cmd *c)
{
    game *g = G;
    int n = 0, cancel = pi(c, 1), def = pi(c, 2), ind = c->indent;
    const evb_cmd *q = c;
    /* HIME_LargeChoices: choices that follow each other are one list. */
    for (int k = S.index; q; ) {
        int m = 0;
        const uint32_t *a = evb_arr(S.cur.e, param_w(q, 0), &m);
        if (q != c && pi(q, 1) != -1)
            cancel = pi(q, 1) == -2 ? -2 : n + pi(q, 1);
        if (q != c && pi(q, 2) > -1)
            def = n + pi(q, 2);
        for (int i = 0; a && i < m && n < MV_MAX_CHOICES; i++, n++)
            expand_codes(g, evb_str(S.cur.e, a[i]), g->choices[n],
                         sizeof(g->choices[n]));
        while ((q = cmd_at(&S.cur, k++)) && !(q->code == 404 && q->indent == ind))
            ;
        q = q ? cmd_at(&S.cur, k++) : NULL;
        if (q && (q->code != 102 || q->indent != ind))
            q = NULL;
    }
    if (n < 1)
        return;
    for (int i = 0; i < n; i++) {
        if (choice_text[i][0])
            snprintf(g->choices[i], sizeof(g->choices[i]), "%s", choice_text[i]);
        g->choice_off[i] = choice_dis[i];
    }
    memset(choice_text, 0, sizeof(choice_text));
    memset(choice_dis, 0, sizeof(choice_dis));
    g->choice_count = n;
    g->choice_sel = def >= 0 && def < n ? def : 0;
    g->choice_active = 1;
    g->choice_drawn = 0;
    g->choice_pos = c->n > 3 ? pi(c, 3) : 2;
    g->choice_bg = c->n > 4 ? pi(c, 4) : 0;
    S.choice_ind = ind;
    S.choice_cancel = cancel;
    S.wait = W_CHOICE;
    if (!battle_active())
        preload_after_choice();
}

/* Continues in the branch of the picked choice (-1: the cancel branch 403). */
static void take_choice(int sel)
{
    const evb_cmd *c;
    int n = 0;
    while ((c = cmd_at(&S.cur, S.index)) != NULL) {
        S.index++;
        if (c->indent != S.choice_ind)
            continue;
        if ((c->code == 402 && n++ == sel) || (c->code == 403 && sel < 0))
            return;
        if (c->code == 404) {
            c = cmd_at(&S.cur, S.index);
            if (!c || c->code != 102 || c->indent != S.choice_ind)
                return;
            S.index++;
        }
    }
}

const void *script_aim;

/* Index of the test's command when it lies ahead in this list, else -1. */
static int aim_ahead(void)
{
    const evb_cmd *a = script_aim, *first = cmd_at(&S.cur, 0);
    if (!a || !first || a < first || a - first >= count_of(&S.cur) ||
        a - first < S.index)
        return -1;
    return (int)(a - first);
}

/* Takes the branch that leads there; 1: the command is done. */
static int aim_cmd(const evb_cmd *c, int ind)
{
    int aim = aim_ahead();
    if (aim < 0)
        return 0;
    if (c->code == 119 || c->code == 115 || c->code == 113)
        return 1;
    if (c->code != 111)
        return 0;
    int side = 1;
    const evb_cmd *t;
    for (int i = S.index; (t = cmd_at(&S.cur, i)) != NULL; i++) {
        if (t->indent != ind || (t->code != 411 && t->code != 412))
            continue;
        if (aim < i)
            break;
        if (t->code == 412)
            return 0;
        side = 0;
    }
    S.branch[ind & 63] = (unsigned char)side;
    if (!side)
        skip_indented(ind);
    return 1;
}

/* The choice that leads there, or -1. */
static int aim_choice(void)
{
    int aim = aim_ahead(), n = -1;
    for (int i = S.index; i < aim; i++) {
        const evb_cmd *t = cmd_at(&S.cur, i), *u;
        if (t->indent != S.choice_ind)
            continue;
        if (t->code == 402)
            n++;
        if (t->code == 404 && (!(u = cmd_at(&S.cur, i + 1)) || u->code != 102 ||
                               u->indent != S.choice_ind))
            return -1;
    }
    return n;
}

/* After 404: the choices merged into the one that was just answered. */
static void skip_merged(int indent)
{
    const evb_cmd *c;
    while ((c = cmd_at(&S.cur, S.index)) && c->code == 102 && c->indent == indent)
        skip_past(404, indent);
}

/* --- plugin commands and scripts ---------------------------------------- */

static void plugin_command(const char *cmd)
{
    char name[48] = {0}, a[32] = {0}, b[32] = {0};
    sscanf(cmd, "%47s %31s %31s", name, a, b);
    if (!strcmp(name, "GabText")) {
        expand_codes(G, cmd[7] ? cmd + 8 : "", G->gab_next, sizeof(G->gab_next));
    } else if (!strcmp(name, "ShowGab")) {
        game_show_gab(G);
    } else if (!strcmp(name, "ClearGab")) {
        G->gab_n = G->gab_timer = 0;
    } else if (!strcmp(name, "DisableDashing")) {
        G->no_dash = 1;
    } else if (!strcmp(name, "EnableDashing")) {
        G->no_dash = 0;
    } else if (!strcmp(name, "choice_text") || !strcmp(name, "disable_choice")) {
        int n = atoi(a) - 1;
        if (n >= 0 && n < MV_MAX_CHOICES && name[0] == 'd')
            choice_dis[n] = 1;
        else if (n >= 0 && n < MV_MAX_CHOICES)
            snprintf(choice_text[n], sizeof(choice_text[n]), "%s", b);
    } else if (!strcmp(name, "Light")) {
        int id = atoi(b);
        if (id > 0 && id < 256)
            G->light_on[id] = !strcmp(a, "on");
    } else if (!strcmp(name, "Fire") && !strcmp(a, "radius")) {
        G->light_radius = atoi(b);
        G->light_fire = 1;
    }
    /* steamworks, filters and region reveal have no PSP counterpart. */
}

static void run_script(const char *js)
{
    const char *p = strstr(js, "$gameActors.actor(");
    if (!p)
        return;         /* $gamePlayer.refresh(): done with every change */
    int id = atoi(p + 18), index = 0;
    char name[64] = {0};
    p = strchr(p, ')');
    if (!p)
        return;
    const char *q = strchr(p, '\'');
    const char *e = q ? strchr(q + 1, '\'') : NULL;
    if (e) {
        snprintf(name, sizeof(name), "%.*s", (int)(e - q - 1), q + 1);
        const char *comma = strchr(e, ',');
        index = comma ? atoi(comma + 1) : 0;
    }
    if (!strncmp(p, ").setCharacterImage(", 20))
        battle_actor_set_look(id, name, index, NULL);
    else if (!strncmp(p, ").setBattlerImage(", 18))
        battle_actor_set_look(id, NULL, 0, name);
    else if (!strncmp(p, ").setFaceImage(", 15))
        battle_actor_set_face(id, name, index);
    else if (!strncmp(p, ").setMaxHp(", 11))
        battle_actor_set_maxhp(G, id, atoi(p + 11));
    game_player_refresh(G);
}

/* --- interpreter -------------------------------------------------------- */

static void release_hold(void)
{
    evb_unref(S.hold);
    S.hold = NULL;
}

static void finish(void)
{
    if (S.call_sp > 0) {
        S.call_sp--;
        S.cur = S.call_list[S.call_sp];
        S.index = S.call_index[S.call_sp];
        S.event_id = S.call_ev[S.call_sp];
        S.map_id = S.call_map[S.call_sp];
        memcpy(S.branch, S.call_branch[S.call_sp], sizeof(S.branch));
        find_self();
        return;
    }
    S.active = 0;
    if (S.turned && S.turned_map == G->map_id && S.event_index >= 0) {
        mv_event *ev = &G->map.events[S.event_index];
        if (ev->direction == S.turned_to)
            ev->direction = S.turned_from;
    }
    if (IS_MAIN)
        release_hold();
}

static void start_ctx(ctx_t *c, evb_t *e, int list, int event_index)
{
    evb_t *old = c->hold;
    if (c == ctxs) {
        memset(c, 0, sizeof(*c));
    } else {
        /* Parallel events start about ten times per tick: what belongs to
         * calls (most of the 1.6 KB) is written before it is read. */
        memset(c, 0, offsetof(ctx_t, call_list));
        memset(c->branch, 0, offsetof(ctx_t, call_ev) - offsetof(ctx_t, branch));
    }
    c->hold = evb_ref(e);
    evb_unref(old);
    c->cur.e = e;
    c->cur.list = list;
    c->event_index = event_index;
    if (event_index >= 0) {
        c->event_id = G->map.events[event_index].id;
        c->page = G->map.events[event_index].page_index;
    }
    c->map_id = G->map_id;
    memset(c->branch, 1, sizeof(c->branch));
    c->active = 1;
}

static void audio_cmd(const evb_cmd *c)
{
    int n;
    const uint32_t *a = evb_arr(S.cur.e, param_w(c, 0), &n);
    if (!a || n < 3)
        return;
    const char *name = evb_str(S.cur.e, a[0]);
    int vol = evb_int(a[1]), pitch = evb_int(a[2]);
    switch (c->code) {
    case 241:
        if (name[0]) audio_play_bgm(name, vol); else audio_stop_bgm();
        break;
    case 245:
        if (name[0]) audio_play_bgs(name, vol); else audio_stop_bgs();
        break;
    case 249: audio_play_me(name, vol); break;
    case 250: if (name[0]) audio_play_se_pitch(name, vol, pitch); break;
    default: {                          /* battle BGM, victory/defeat ME */
        battle_music *m = &battle_musics()[c->code == 139 ? 2 : c->code - 132];
        snprintf(m->name, sizeof(m->name), "%s", name);
        m->volume = vol;
        m->set = 1;
    }
    }
}

static void run(void)
{
    game *g = G;
    int guard = 0;
    while (S.active && S.wait == W_NONE) {
        if (++guard > 20000) {          /* an endless loop without a wait */
            wait_frames(1);
            break;
        }
        const evb_cmd *c = cmd_at(&S.cur, S.index);
        if (!c) {
            finish();
            if (!IS_MAIN && !S.active)
                break;
            continue;
        }
        int ind = c->indent;
        S.index++;
        if (evd_on && (evd_on == 1 ? evd_cmd(c, ind) : evt_cmd(c)))
            continue;

        if (script_aim && aim_cmd(c, ind))
            continue;

        switch (c->code) {
        case 404: skip_merged(ind); break;
        case 0: case 118: case 251: case 412: case 604:
        case 281: case 401:
            break;
        case 101: case 102: case 103: case 104:
            if ((g->msg_active && !S.with_msg) || g->choice_active || g->number_active) {
                S.index--;              /* another event is talking */
                wait_frames(1);
                break;
            }
            if (c->code == 101) {
                do_message(c);
            } else if (c->code == 102) {
                do_choice(c);
            } else if (c->code == 103) {
                game_open_number_input(g, pi(c, 0), pi(c, 1));
                S.wait = W_NUMBER;
            } else {
                S.item_var = pi(c, 0);
                if (S.item_var > 0 && S.item_var < MV_VARIABLES)
                    g->variables[S.item_var] = 0;
                g->choice_pos = 2;
                g->choice_bg = 0;
                if (game_item_choices(g, pi(c, 1), S.item_ids) > 0)
                    S.wait = W_ITEM;
                else if (S.with_msg)
                    S.with_msg = g->msg_active = 0;
            }
            break;
        case 402: case 403:             /* end of the branch that was taken */
            skip_past(404, ind);
            skip_merged(ind);
            break;
        case 601: case 602: case 603:
            if (S.branch[ind & 63] != c->code - 600)
                skip_indented(ind);
            break;
        case 111: {
            int ok = eval_condition(c);
            S.branch[ind & 63] = (unsigned char)ok;
            if (!ok)
                skip_indented(ind);
            break;
        }
        case 411:
            if (S.branch[ind & 63])
                skip_indented(ind);
            break;
        case 112:
            break;
        case 413:                       /* repeat above */
            for (S.index -= 2; S.index >= 0; S.index--) {
                const evb_cmd *t = cmd_at(&S.cur, S.index);
                if (t->code == 112 && t->indent == ind)
                    break;
            }
            S.index++;
            break;
        case 113: {                     /* break loop */
            const evb_cmd *t;
            while ((t = cmd_at(&S.cur, S.index)) != NULL) {
                S.index++;
                if (t->code == 413 && t->indent < ind)
                    break;
            }
            break;
        }
        case 115:                       /* leaves only the current list */
            S.index = count_of(&S.cur);
            break;
        case 117: {
            int id = pi(c, 0);
            if (id > 0 && id < g->ce->nevents && S.call_sp < CALL_MAX) {
                S.call_list[S.call_sp] = S.cur;
                S.call_ev[S.call_sp] = S.event_id;
                S.call_map[S.call_sp] = S.map_id;
                memcpy(S.call_branch[S.call_sp], S.branch, sizeof(S.branch));
                memset(S.branch, 1, sizeof(S.branch));
                S.call_index[S.call_sp++] = S.index;
                if (S.map_id != g->map_id) {    /* setupChild */
                    S.event_id = 0;
                    S.event_index = -1;
                    S.map_id = g->map_id;
                }
                S.cur.e = g->ce;
                S.cur.list = g->ce->events[id][4];
                S.index = 0;
            }
            break;
        }
        case 119: {
            const char *want = ps(c, 0);
            const evb_cmd *t;
            for (int i = 0; (t = cmd_at(&S.cur, i)) != NULL; i++)
                if (t->code == 118 && !strcmp(ps(t, 0), want)) {
                    /* jumpTo(): forgets the branch results on the way, and
                     * an Else without a result is skipped. */
                    int from = S.index - 1, level = ind;
                    for (int k = i < from ? i : from; k <= (i < from ? from : i); k++)
                        if (cmd_at(&S.cur, k)->indent != level) {
                            S.branch[level & 63] = 1;
                            level = cmd_at(&S.cur, k)->indent;
                        }
                    S.index = i + 1;
                    break;
                }
            break;
        }
        case 121:
            for (int i = pi(c, 0); i <= pi(c, 1) && i < MV_SWITCHES; i++) {
                int on = pi(c, 2) == 0;
                if (i > 0 && g->switches[i] != on) {
                    g->switches[i] = on;
                    g->pages_dirty = 1;
                }
            }
            break;
        case 122:
            do_variable(c);
            break;
        case 123: {
            int ch = toupper((unsigned char)ps(c, 0)[0]) - 'A';
            if (S.event_id > 0) {
                game_set_self_switch(g, S.map_id, S.event_id, ch,
                                     pi(c, 1) == 0);
                g->pages_dirty = 1;
            }
            break;
        }
        case 125:
            g->gold += amount(c, 0);
            if (g->gold < 0)
                g->gold = 0;
            break;
        case 126: game_give_item(g, pi(c, 0), amount(c, 1)); g->pages_dirty = 1; break;
        case 127: {
            int n = amount(c, 1), rest = game_weapon_count(g, pi(c, 0)) + n;
            game_give_weapon(g, pi(c, 0), n);
            if (rest < 0 && c->n > 4 && pi(c, 4))
                battle_party_discard(g, 1, pi(c, 0), -rest);
            break;
        }
        case 128: {
            int n = amount(c, 1), rest = game_armor_count(g, pi(c, 0)) + n;
            game_give_armor(g, pi(c, 0), n);
            if (rest < 0 && c->n > 4 && pi(c, 4))
                battle_party_discard(g, 0, pi(c, 0), -rest);
            break;
        }
        case 129:
            battle_party_change(g, pi(c, 0), pi(c, 1) == 0);
            game_player_refresh(g);
            g->pages_dirty = 1;
            break;
        case 132: case 133: case 139:
        case 241: case 245: case 249: case 250:
            audio_cmd(c);
            break;
        case 242: audio_stop_bgm(); break;
        case 246: audio_stop_bgs(); break;
        case 134: g->no_save = pi(c, 0) == 0; break;
        case 135: g->no_menu = pi(c, 0) == 0; break;
        case 138: {
            int t[4];
            param_tone(c, 0, t);
            for (int k = 0; k < 3; k++) {
                t[k] += k == 2 ? 43 : k ? 37 : 42;
                t[k] = t[k] < 0 ? 0 : t[k] > 255 ? 255 : t[k];
            }
            g->window_color = t[0] << 24 | t[1] << 16 | t[2] << 8 | 0xFF;
            break;
        }
        case 201: {
            int how = pi(c, 0), map = pi(c, 1), x = pi(c, 2), y = pi(c, 3);
            if (how == 1) {
                map = var(map);
                x = var(x);
                y = var(y);
            }
            if (map == g->map_id) {     /* the map stays as it is */
                game_relocate(g, x, y, pi(c, 4));
                S.wait = W_FADE;        /* a held key must not walk back */
                break;
            }
            int keep = IS_MAIN;
            if (game_change_map(g, map, x, y, pi(c, 4)) < 0 || !keep) {
                S.active = 0;           /* MV drops a map's parallel events */
                return;
            }
            find_self();
            break;
        }
        case 203: {
            mv_event *ev = character(pi(c, 0));
            int how = pi(c, 1), x = pi(c, 2), y = pi(c, 3), dir = pi(c, 4);
            if (!ev)
                break;
            if (how == 1) {
                x = var(x);
                y = var(y);
            } else if (how == 2) {      /* exchange with another event */
                mv_event *o = character(x);
                if (!o || o == &g->plr || ev == &g->plr)
                    break;
                x = o->x;
                y = o->y;
                game_place_event(g, o, ev->x, ev->y, 0);
            }
            game_place_event(g, ev, x, y, dir);
            break;
        }
        case 205: {
            mv_event *ev = character(pi(c, 0));
            if (ev && game_force_route(g, ev, S.cur.e, param_w(c, 1))) {
                S.wait = W_ROUTE;
                S.route = pi(c, 0) < 0 ? -1 : (int)(ev - g->map.events);
            }
            break;
        }
        case 206: break;
        case 211: g->plr.transparent = pi(c, 0) == 0; break;
        case 212: {
            int px, py;
            if (battle_active())
                break;
            if (!character(pi(c, 0)))
                break;
            character_pos(pi(c, 0), &px, &py);
            int n = anim_start(g, pi(c, 1), px + MV_TILE / 2, py + MV_TILE);
            if (pi(c, 2) && n > 0)
                wait_frames(n);
            break;
        }
        case 213: {
            int px, py;
            if (battle_active())
                break;
            if (!character(pi(c, 0)))
                break;
            character_pos(pi(c, 0), &px, &py);
            game_start_balloon(g, px, py, pi(c, 1));
            if (pi(c, 2))
                wait_frames(76);
            break;
        }
        case 214:
            if (S.event_index >= 0) {
                g->map.events[S.event_index].erased = 1;
                if (!IS_MAIN) {
                    S.active = 0;
                    return;
                }
            }
            break;
        case 216: g->no_followers = pi(c, 0) != 0; break;
        case 217: break;
        case 221: g->fade_target = 255; S.wait = W_FADE; break;
        case 222: g->fade_target = 0; S.wait = W_FADE; break;
        case 223: case 224: case 234: {
            int t[4], at = c->code == 234, d = pi(c, 1 + at);
            param_tone(c, at, t);
            mv_tone tone = {t[0], t[1], t[2], t[3]};
            if (c->code == 223)
                screen_start_tint(&tone, d);
            else if (c->code == 224)
                screen_start_flash(t[0], t[1], t[2], t[3], d);
            else
                screen_tint_picture(pi(c, 0), &tone, d);
            if (pi(c, 2 + at) && d > 0)
                wait_frames(d);
            break;
        }
        case 225:
            screen_start_shake(pi(c, 0), pi(c, 1), pi(c, 2));
            if (pi(c, 3))
                wait_frames(pi(c, 2));
            break;
        case 230: wait_frames(pi(c, 0)); break;
        case 231: case 232: {
            int x = pi(c, 4), y = pi(c, 5);
            if (pi(c, 3)) {
                x = var(x);
                y = var(y);
            }
            if (c->code == 231) {
                screen_show_picture(pi(c, 0), ps(c, 1), pi(c, 2), x, y,
                                    pi(c, 6), pi(c, 7), pi(c, 8), pi(c, 9));
            } else {
                screen_move_picture(pi(c, 0), pi(c, 2), x, y, pi(c, 6),
                                    pi(c, 7), pi(c, 8), pi(c, 9), pi(c, 10));
                if (pi(c, 11))
                    wait_frames(pi(c, 10));
            }
            break;
        }
        case 233: screen_rotate_picture(pi(c, 0), pi(c, 1)); break;
        case 235: screen_erase_picture(pi(c, 0)); break;
        case 236:
            screen_change_weather(ps(c, 0), pi(c, 1), pi(c, 2));
            if (pi(c, 3) && pi(c, 2) > 0)
                wait_frames(pi(c, 2));
            break;
        case 284:
            snprintf(g->map.parallax, sizeof(g->map.parallax), "%s", ps(c, 0));
            break;
        case 283:
            snprintf(g->map.battleback1, sizeof(g->map.battleback1), "%s", ps(c, 0));
            snprintf(g->map.battleback2, sizeof(g->map.battleback2), "%s", ps(c, 1));
            break;
        case 301: {
            int how = pi(c, 0);
            int troop = how == 0 ? pi(c, 1) : how == 1 ? var(pi(c, 1)) : 0;
            plat_log("script: battle troop %d", troop);
            S.battle_result = 0;
            S.branch[ind & 63] = 1;
            if (battle_start(g, troop) == 0) {
                battle_set_options(pi(c, 2), pi(c, 3));
                S.wait = W_BATTLE;
            }
            break;
        }
        case 302: {
            int types[16], ids[16], prices[16], n = 0;
            const evb_cmd *t = c;
            while (t) {
                if (n < 16) {
                    types[n] = pi(t, 0);
                    ids[n] = pi(t, 1);
                    prices[n] = pi(t, 2) ? pi(t, 3)
                                         : game_shop_price(g, pi(t, 0), pi(t, 1));
                    n++;
                }
                t = cmd_at(&S.cur, S.index);
                if (!t || t->code != 605)
                    break;
                S.index++;
            }
            game_open_shop(g, n, types, ids, prices);
            S.wait = W_SHOP;
            break;
        }
        case 303:
            game_open_name_input(g, pi(c, 0), pi(c, 1));
            S.wait = W_NAME;
            break;
        case 311:
            battle_party_change_hp(g, actor_param(c), amount(c, 2), pi(c, 5));
            break;
        case 312:
            battle_party_change_mp(g, actor_param(c), amount(c, 2));
            break;
        case 313:
            battle_actor_state(g, actor_param(c), pi(c, 3), pi(c, 2) == 0);
            break;
        case 314: battle_actor_recover(g, actor_param(c)); break;
        case 282: game_change_tileset(g, pi(c, 0)); break;
        case 315: battle_actor_change_exp(g, actor_param(c), amount(c, 2)); break;
        case 324: battle_actor_set_nick(g, pi(c, 0), ps(c, 1)); break;  /* the phobia */
        case 108: case 405: case 505: break;
        case 124: game_timer_set(g, pi(c, 0) == 0 ? pi(c, 1) * 60 : -1); break;
        case 105: {                     /* scrolling text */
            const evb_cmd *t;
            if (g->msg_active || g->choice_active || g->credits_n) {
                S.index--;
                wait_frames(1);
                break;
            }
            game_credits_start(g, pi(c, 0), pi(c, 1));
            while ((t = cmd_at(&S.cur, S.index)) && t->code == 405) {
                char line[MV_MAX_TEXT];
                expand_codes(g, ps(t, 0), line, sizeof(line));
                game_credits_line(g, line);
                S.index++;
            }
            S.wait = W_SCROLL;
            break;
        }
        case 316: battle_actor_change_level(g, actor_param(c), amount(c, 2)); break;
        case 317:
            battle_actor_add_param(g, actor_param(c), pi(c, 2), amount(c, 3));
            break;
        case 318: battle_actor_learn(g, actor_param(c), pi(c, 3), pi(c, 2)); break;
        case 319: game_change_equip(g, pi(c, 0), pi(c, 1), pi(c, 2)); break;
        case 320: battle_actor_set_name(g, pi(c, 0), ps(c, 1)); break;
        case 322:
            battle_actor_set_look(pi(c, 0), ps(c, 1), pi(c, 2), ps(c, 5));
            battle_actor_set_face(pi(c, 0), ps(c, 3), pi(c, 4));
            game_player_refresh(g);
            break;
        case 331: case 332:             /* enemy HP, MP */
            battle_enemy_cmd(g, c->code, pi(c, 0), amount(c, 1), pi(c, 4));
            break;
        case 333:
            battle_enemy_cmd(g, 333, pi(c, 0), pi(c, 2), pi(c, 1) == 0);
            break;
        case 334: case 335: case 336:
            battle_enemy_cmd(g, c->code, pi(c, 0), pi(c, 1), 0);
            break;
        case 337:
            battle_enemy_cmd(g, 337, pi(c, 0), pi(c, 1), pi(c, 2));
            break;
        case 339:                       /* the battle runs it at once */
            battle_force_action(g, pi(c, 0), pi(c, 1), pi(c, 2), pi(c, 3));
            wait_frames(1);
            break;
        case 340: battle_abort_cmd(); break;
        case 351: game_open_menu(g); break;
        case 204:                       /* scroll the map */
            if (g->scroll_rest > 0) {
                S.index--;
                wait_frames(1);
                break;
            }
            g->scroll_dir = pi(c, 0);
            g->scroll_rest = pi(c, 1) * 256;
            g->scroll_speed = pi(c, 2);
            break;
        case 352:                       /* one slot, no file list */
            snprintf(g->gab_next, sizeof(g->gab_next), "%s",
                     game_save(g) == 0 ? "The game was saved." : "Saving failed!");
            game_show_gab(g);
            break;
        case 353: game_game_over(g); return;     /* stops all interpreters */
        case 354: game_return_to_title(g); return;
        case 355: case 655: run_script(ps(c, 0)); break;
        case 356: plugin_command(ps(c, 0)); break;
        default:
            if (c->code < 1024 && !unknown_seen[c->code]) {
                unknown_seen[c->code] = 1;
                plat_log("script: command %d is not implemented", c->code);
            }
            break;
        }
    }
}

/* Test: the nth command with this code in a list. */
const void *script_find(evb_t *e, int list, int code, int nth)
{
    clist_t l = {.e = e, .list = list};
    const evb_cmd *c;
    for (int i = 0; (c = cmd_at(&l, i)) != NULL; i++)
        if (c->code == code && nth-- == 0)
            return c;
    return NULL;
}

/* Returns 1 when the wait is over. */
double script_fixed = -1;
int script_pick;

static int wait_done(int buttons)
{
    game *g = G;
    if (script_fixed >= 0) {                    /* a test: nothing waits */
        if (S.wait == W_CHOICE) {
            int ok[MV_MAX_CHOICES], k = 0;
            for (int i = 0; i < g->choice_count; i++)
                if (!g->choice_off[i])
                    ok[k++] = i;
            int way = aim_choice();
            take_choice(way >= 0 ? way : k ? ok[script_pick % k] : 0);
        } else if (S.wait == W_ITEM && S.item_var > 0 && S.item_var < MV_VARIABLES) {
            g->variables[S.item_var] = g->choice_count > 0 ? S.item_ids[0] : 0;
        }
        S.with_msg = g->msg_active = g->choice_active = g->credits_n = 0;
        return 1;
    }
    int press = buttons ? g->btn_press : 0, again = buttons ? g->btn_repeat : 0;
    switch (S.wait) {
    case W_NONE:
        return 1;
    case W_MESSAGE:
        /* Window_Message.startInput: choices open beside the finished text. */
        if (g->msg_done && !game_message_more(g)) {
            const evb_cmd *next = cmd_at(&S.cur, S.index);
            if (next && (next->code == 102 || next->code == 104)) {
                S.with_msg = 1;
                return 1;
            }
        }
        /* Window_Message.isTriggered: a new press, or repeats of a held one. */
        if (buttons & PB_R) {
            game_message_reveal(g);
        } else {
            if (!(again & (PB_OK | PB_CANCEL)))
                return 0;
            if (!g->msg_done) {
                game_message_reveal(g);
                return 0;
            }
        }
        if (game_message_advance(g))
            return 0;
        g->msg_active = 0;
        return 1;
    case W_CHOICE:
    case W_ITEM: {
        int n = g->choice_count > 0 ? g->choice_count : 1;
        if (again & PB_UP)
            g->choice_sel = (g->choice_sel + n - 1) % n;
        if (again & PB_DOWN)
            g->choice_sel = (g->choice_sel + 1) % n;
        if (again & (PB_UP | PB_DOWN))
            audio_play_sys(SYS_CURSOR);
        int sel = g->choice_sel;
        if ((press & PB_OK) && S.wait == W_CHOICE && g->choice_off[sel]) {
            audio_play_sys(SYS_BUZZER);
            return 0;
        }
        if (press & PB_OK) {
            audio_play_sys(SYS_OK);
            if (S.wait == W_ITEM && S.item_var > 0 && S.item_var < MV_VARIABLES)
                g->variables[S.item_var] = S.item_ids[sel];
        } else if ((press & PB_CANCEL) &&
                   (S.wait == W_ITEM || S.choice_cancel != -1)) {
            audio_play_sys(SYS_CANCEL);
            sel = S.choice_cancel;      /* a choice, or -2: branch 403 */
        } else {
            return 0;
        }
        g->choice_active = 0;
        if (S.with_msg)
            S.with_msg = g->msg_active = 0;
        if (S.wait == W_CHOICE)
            take_choice(sel);
        return 1;
    }
    case W_FRAMES: return --S.frames <= 0;
    case W_BATTLE:
        if (battle_active())
            return 0;
        S.battle_result = battle_last_result();
        if (S.index > 0 && cmd_at(&S.cur, S.index - 1))
            S.branch[cmd_at(&S.cur, S.index - 1)->indent & 63] =
                (unsigned char)S.battle_result;
        return 1;
    case W_FADE: return g->fade_alpha == g->fade_target;
    case W_ROUTE:
        return S.route < 0 ? !g->plr.rt_forced
                           : S.route >= g->map.event_count ||
                                 !g->map.events[S.route].rt_forced;
    case W_SHOP: return !g->shop_active;
    case W_NAME: return !g->name_active;
    case W_NUMBER: return !g->number_active;
    case W_SCROLL: return !g->credits_n;
    }
    return 1;
}

static void update_ctx(ctx_t *c, int buttons)
{
    if (!c->active)
        return;
    cur_ctx = c;
    if (wait_done(buttons)) {
        S.wait = W_NONE;
        run();
    }
    cur_ctx = ctxs;
}

/* --- public ------------------------------------------------------------- */

void script_init(game *g)
{
    G = g;
    script_stop();
}

void script_shutdown(void)
{
    script_stop();
}

void script_stop(void)
{
    for (int i = 0; i <= PAR_MAX + 1; i++) {
        evb_unref(ctxs[i].hold);
        memset(&ctxs[i], 0, sizeof(ctxs[i]));
        ctxs[i].event_index = -1;
    }
    memset(map_ctx, 0, sizeof(map_ctx));
    memset(ce_ctx, 0, sizeof(ce_ctx));
    if (G)
        G->msg_active = G->choice_active = 0;
}

int script_active(void)
{
    return ctxs[0].active;
}

void script_map_changed(void)
{
    for (int i = 0; i < MV_MAX_EVENTS; i++) {
        if (map_ctx[i]) {
            ctx_t *c = &ctxs[map_ctx[i]];
            c->active = 0;
            if (c != cur_ctx) {         /* the running one ends in run() */
                evb_unref(c->hold);
                c->hold = NULL;
            }
            map_ctx[i] = 0;
        }
    }
    ctxs[0].event_index = -1;           /* the old event is gone */
    /* MV makes the parallel common events anew: their waits start over. */
    for (int id = 0; id < 512; id++) {
        if (ce_ctx[id] && &ctxs[ce_ctx[id]] != cur_ctx)
            drop_slot(&ce_ctx[id]);
        else if (ce_ctx[id])
            cur_ctx->active = 0;
    }
}

int script_event_has_list(game *g, int event_index)
{
    const mv_event *ev = &g->map.events[event_index];
    int list = mv_page_list(&g->map, ev, ev->page_index);
    if (list < 0)
        return 0;
    clist_t at = {.e = g->map.evb, .list = list};
    const evb_cmd *c = cmd_at(&at, 0);
    return c && c->code;
}

int script_start_event(game *g, int event_index)
{
    if (event_index < 0 || event_index >= g->map.event_count ||
        ctxs[0].active)
        return -1;
    mv_event *ev = &g->map.events[event_index];
    int trig = 0, prio = 1;
    int list = mv_page_list(&g->map, ev, ev->page_index);
    if (list < 0)
        return -1;
    start_ctx(&ctxs[0], g->map.evb, list, event_index);
    mv_page_info(&g->map, ev, ev->page_index, &trig, &prio);
    if (trig <= 2)
        door_hit = ev->id;
    if (trig <= 2 && !ev->dir_fix && ev->sheet[0]) {
        int dx = g->px / MV_TILE - ev->x, dy = g->py / MV_TILE - ev->y;
        if (dx || dy) {
            S.turned = 1;
            S.turned_map = g->map_id;
            S.turned_from = ev->direction;
            S.turned_to = ev->direction =
                abs(dx) > abs(dy) ? (dx > 0 ? 6 : 4) : (dy > 0 ? 2 : 8);
        }
    }
    run();
    return 0;
}

int script_start_common(game *g, int id)
{
    if (!g->ce || id <= 0 || id >= g->ce->nevents || ctxs[0].active)
        return -1;
    start_ctx(&ctxs[0], g->ce, g->ce->events[id][4], -1);
    run();
    return 0;
}

void script_update(game *g, int buttons)
{
    (void)g;
    update_ctx(&ctxs[0], buttons);
}

static int new_slot(void)
{
    /* A slot between two runs of its list is idle but still has its owner:
     * handing it out made two events share it, and one of them never ran. */
    unsigned char owned[PAR_MAX + 2] = {0};
    for (int i = 0; i < MV_MAX_EVENTS; i++)
        owned[map_ctx[i]] = 1;
    for (int i = 0; i < 512; i++)
        owned[ce_ctx[i]] = 1;
    for (int i = 1; i <= PAR_MAX; i++)
        if (!owned[i] && !ctxs[i].active && !ctxs[i].hold)
            return i;
    plat_log("script: too many parallel events");
    return 0;
}

static void drop_slot(short *slot)
{
    ctx_t *c = &ctxs[*slot];
    evb_unref(c->hold);
    memset(c, 0, sizeof(*c));
    c->event_index = -1;
    *slot = 0;
}

/* A parallel event can end while its message is up: the torch timer turns its
 * own switch off and then says that the torch died.  As in MV the window stays
 * until the player closes it; 1 when a button did that. */
static int orphan_message(game *g, int buttons)
{
    if (!g->msg_active && !g->choice_active)
        return 0;
    for (int i = 0; i <= PAR_MAX + 1; i++)
        if (ctxs[i].active && (ctxs[i].wait == W_MESSAGE || ctxs[i].wait == W_CHOICE ||
                               ctxs[i].wait == W_ITEM || ctxs[i].with_msg))
            return 0;
    int press = buttons ? g->btn_press : 0, again = buttons ? g->btn_repeat : 0;
    if (g->choice_active) {
        if (!(press & (PB_OK | PB_CANCEL)))
            return 0;
        g->msg_active = g->choice_active = 0;
        return 1;
    }
    if (buttons & PB_R)
        game_message_reveal(g);
    else if (!(again & (PB_OK | PB_CANCEL)))
        return 0;
    if (!g->msg_done) {
        game_message_reveal(g);
        return 0;
    }
    if (game_message_advance(g))
        return 0;
    g->msg_active = 0;
    return 1;
}

void script_update_parallel(game *g, int buttons)
{
    int map = g->map_id;
    if (orphan_message(g, buttons))
        g->btn_press = g->btn_repeat = 0;       /* the press is used up */
    for (int k = 0; k < ev_par_n && ev_par[k] < g->map.event_count; k++) {
        int i = ev_par[k];
        const mv_event *ev = &g->map.events[i];
        int on = !ev->erased && ev->page_index >= 0 &&
                 g->map.evb->pages[ev->first_page + ev->page_index]
                                  [PG_TRIGGER] == 4;
        ctx_t *c = &ctxs[map_ctx[i]];
        if (map_ctx[i] && (!on || c->page != ev->page_index)) {
            drop_slot(&map_ctx[i]);     /* its message stays, see above */
        }
        if (!on)
            continue;
        if (!map_ctx[i] && !(map_ctx[i] = (short)new_slot()))
            continue;
        c = &ctxs[map_ctx[i]];
        if (!c->active)
            start_ctx(c, g->map.evb,
                      mv_page_list(&g->map, ev, ev->page_index), i);
        update_ctx(c, buttons);
        if (g->map_id != map || g->title_active || g->gameover_active)
            return;
    }
    for (int id = 1; id < g->ce->nevents && id < 512; id++) {
        const int32_t *r = g->ce->events[id];
        if (r[1] != 2 || (evd_on == 2 && id != evt_ce))
            continue;
        if (!g->switches[r[2]]) {
            if (ce_ctx[id])
                drop_slot(&ce_ctx[id]);
            continue;
        }
        if (!ce_ctx[id] && !(ce_ctx[id] = (short)new_slot()))
            continue;
        ctx_t *c = &ctxs[ce_ctx[id]];
        if (!c->active) {
            /* Lists that only poll switches: every 4th tick is enough. */
            if (!ce_waited[id] && ((g->frame + id) & 3))
                continue;
            start_ctx(c, g->ce, r[4], -1);
        }
        update_ctx(c, buttons);
        ce_waited[id] |= c->active;     /* a timer runs on exact time */
        if (g->map_id != map || g->title_active || g->gameover_active)
            return;
    }
}

/* Autorun common events; map events with an autorun page are started by the
 * game loop. */
int script_start_autorun_common(game *g)
{
    for (int id = 1; id < g->ce->nevents; id++) {
        const int32_t *r = g->ce->events[id];
        if (r[1] == 1 && g->switches[r[2]] && (evd_on != 2 || id == evt_ce))
            return script_start_common(g, id) == 0;
    }
    return 0;
}

/* --- troop events ---------------------------------------------------------- */

void script_battle_start(game *g, evb_t *e, int list)
{
    (void)g;
    start_ctx(BATTLE_CTX, e, list, -1);
}

int script_battle_active(void) { return BATTLE_CTX->active; }

void script_battle_update(game *g, int buttons)
{
    (void)g;
    update_ctx(BATTLE_CTX, buttons);
}

void script_battle_stop(void)
{
    ctx_t *c = BATTLE_CTX;
    if (c->active && G && (c->wait == W_MESSAGE || c->wait == W_CHOICE))
        G->msg_active = G->choice_active = 0;
    c->active = 0;
    if (c != cur_ctx) {
        evb_unref(c->hold);
        memset(c, 0, sizeof(*c));
        c->event_index = -1;
    }
}

/* Debug: where the troop event is. */
void script_battle_dump(void)
{
    const ctx_t *c = BATTLE_CTX;
    const evb_cmd *t = cmd_at(&c->cur, c->index);
    plat_log("script: battle event wait %d frames %d index %d code %d depth %d",
             c->wait, c->frames, c->index, t ? t->code : -1, c->call_sp);
}

/* --- save file -------------------------------------------------------------
 * The game saves in the middle of an event (sleeping in a bed), so the main
 * context goes into the file: its lists as {0 map / 1 common events, index}. */

int script_save(FILE *f)
{
    static ctx_t c;
    clist_t *l[1 + CALL_MAX];
    int where[1 + CALL_MAX][2], head = sizeof(ctx_t);
    c = ctxs[0];
    for (int i = 0; i <= CALL_MAX; i++) {
        l[i] = i ? &c.call_list[i - 1] : &c.cur;
        where[i][0] = l[i]->e == G->ce;
        where[i][1] = l[i]->list;
        if (c.active && i <= c.call_sp && l[i]->e != G->ce &&
            l[i]->e != G->map.evb)
            c.active = 0;               /* a list of a map left behind */
        l[i]->e = NULL;
    }
    c.hold = NULL;
    return fwrite(&head, sizeof(head), 1, f) == 1 && fwrite(&c, sizeof(c), 1, f) == 1 &&
           fwrite(where, sizeof(where), 1, f) == 1 ? 0 : -1;
}

/* After the map was loaded. */
int script_load(FILE *f)
{
    static ctx_t c;
    int where[1 + CALL_MAX][2], head;
    memset(&c, 0, sizeof(c));
    if (fread(&head, sizeof(head), 1, f) != 1 ||
        (head != (int)sizeof(ctx_t) && head != (int)CTX_OLD) ||
        fread(&c, (size_t)head, 1, f) != 1 || fread(where, sizeof(where), 1, f) != 1)
        return -1;
    if (!c.active || c.call_sp < 0 || c.call_sp > CALL_MAX)
        return 0;
    for (int i = 0; i <= c.call_sp; i++) {
        clist_t *l = i ? &c.call_list[i - 1] : &c.cur;
        l->e = where[i][0] ? G->ce : G->map.evb;
        if (!l->e || l->list < 0 || l->list >= l->e->nlists)
            return -1;
    }
    if (head == (int)CTX_OLD) {         /* older saves forgot the event */
        c.map_id = G->map_id;
        if (c.event_index < 0)
            c.event_id = 0;
        for (int i = 0; i < CALL_MAX; i++) {
            c.call_ev[i] = c.event_id;
            c.call_map[i] = c.map_id;
            memcpy(c.call_branch[i], c.branch, sizeof(c.branch));
        }
    }
    c.hold = evb_ref(G->map.evb);
    evb_unref(ctxs[0].hold);
    ctxs[0] = c;
    plat_log("script: the event goes on at command %d", c.index);
    return 0;
}

#include "evdiff.inc"
#include "evdtime.inc"
#include "doors.inc"
