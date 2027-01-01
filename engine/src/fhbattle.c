/* Fear & Hunger battles: MV's own turn system (BattleManager) with what the
 * game's plugins change (YEP_BattleEngineCore DTB, Galv_ExAgiTurn, YEP_Taunt,
 * HIME_EndPhaseTriggers, HIME_StateDamageModifiers, YEP_X_CriticalControl).
 * Limbs are ordinary troop members; the troop's event pages, run by script.c,
 * decide what losing one means.
 *
 * This file is included by battle.c, after the actors and the database.
 *
 * A battler is an int: actor id > 0, or -(troop index + 1) for an enemy. */

static struct game *BG;
static void battle_bind(struct game *g) { BG = g; load_rules(g); }

/* --- battle.bin ---------------------------------------------------------- */

static int load_rules(struct game *g)
{
    if (R.blob)
        return 0;
    char path[512];
    int size = 0;
    snprintf(path, sizeof(path), "%s/data/battle.bin", g->game_dir);
    if (plat_read_file(path, &R.blob, &size) < 0 || size < 28 ||
        memcmp(R.blob, "FHB1", 4) != 0) {
        plat_log("battle: cannot read %s", path);
        R.blob = NULL;
        return -1;
    }
    const int32_t *p = (const int32_t *)R.blob + 1;
    for (int k = 0; k < K_COUNT; k++)
        R.n[k] = *p++;
    for (int k = 0; k < K_COUNT; k++) {
        R.rows[k] = (const void *)p;
        p += R.n[k] * 2;
    }
    R.states = (const void *)p;
    p += R.n[K_STATE] * 12;
    R.enemies = (const void *)p;
    p += R.n[K_ENEMY] * 32;
    R.weapons = (const void *)p;
    p += R.n[K_WEAPON] * 2;
    int nt = *p++;
    R.traits = (const void *)p;
    R.strs = (const char *)(R.traits + nt);
    return 0;
}

static const int32_t *state_row(int s)
{
    static const int32_t none[12];
    return s > 0 && s < R.n[K_STATE] && s < MAX_STATES ? R.states[s] : none;
}

/* --- battlers ------------------------------------------------------------ */

static double rnd01(void) { return (rand() & 0x7FFF) / 32768.0; }

/* The comparison with the original game (statustest.inc) fixes these. */
static unsigned art_serial;             /* a picture came or went: pointers say nothing */
static int dmg_test, draw_fixed;
static double draw_hit, draw_eva, draw_cri, draw_eff;
static double draw(double fixed) { return draw_fixed ? fixed : rnd01(); }
static FILE *fight_log;             /* fighttest.inc */
static int fight_new, aim_page = -1;
static void fight_action(int user, int id, const action_t *act);
static void fight_snapshot(void);
static int fight_aimed(int page);
static void fight_put(int kind, int a, int b, int c, int d, int e, int f, int g);
static int roll(int n) { return draw_fixed ? (int)(n * draw_eff) : rand() % n; }

static enemy_t *en(int b) { return &B.enemies[-b - 1]; }
static actor_t *ac(int b) { return actor_ptr(BG, b); }

static int *states_of(int b) { return b > 0 ? ac(b)->states : en(b)->states; }
static int *turns_of(int b)
{
    return b > 0 ? ac(b)->state_turns : en(b)->state_turns;
}
static int *hp_of(int b) { return b > 0 ? &ac(b)->hp : &en(b)->hp; }
static int *mp_of(int b) { return b > 0 ? &ac(b)->mp : &en(b)->mp; }
static choice_t *choice_of(int b) { return b > 0 ? &ac(b)->c : &en(b)->c; }
static int *ex_of(int b) { return b > 0 ? &ac(b)->ex : &en(b)->ex; }

static int dead(int b)
{
    return b > 0 ? ac(b)->hp <= 0 : en(b)->states[1] != 0;
}
static int appeared(int b) { return b > 0 || !en(b)->hidden; }
static int alive(int b) { return appeared(b) && !dead(b); }

static int battle_members(void) { return party_n > 4 ? 4 : party_n; }

/* Members of a side: 0 the party's battle members, 1 the visible enemies. */
static int members(int side, int *out)
{
    int n = 0;
    if (!side)
        for (int i = 0; i < battle_members(); i++)
            out[n++] = A[i].id;
    else
        for (int i = 0; i < B.enemy_n; i++)
            if (!B.enemies[i].hidden)
                out[n++] = -i - 1;
    return n;
}

static int living(int side, int *out)
{
    int all[MAX_ENEMIES], n = members(side, all), k = 0;
    for (int i = 0; i < n; i++)
        if (!dead(all[i]))
            out[k++] = all[i];
    return k;
}

static int party_index(int b)
{
    for (int i = 0; i < battle_members(); i++)
        if (A[i].id == b)
            return i;
    return -1;
}

/* --- traits ---------------------------------------------------------------- */

enum { T_SUM, T_PRODUCT, T_COUNT };

static void fold_row(int kind, int id, int code, int data, int how, double *r)
{
    if (id <= 0 || id >= R.n[kind])
        return;
    const trait_t *t = R.traits + R.rows[kind][id][0];
    for (int i = R.rows[kind][id][1]; i > 0; i--, t++) {
        if (t->code != code || (data >= 0 && t->data != data))
            continue;
        /* stored as float: back to the decimal, or 10% poison takes one HP more */
        double v = floor(t->value * 1e6 + 0.5) / 1e6;
        if (how == T_SUM)
            *r += v;
        else if (how == T_PRODUCT)
            *r *= v;
        else
            *r += 1;
    }
}

/* The trait objects of a battler: at most 8 fixed ones plus the states. */
static int trait_rows(int b, short (*out)[2])
{
    int n = 0;
    const int *st = states_of(b);
    if (b > 0) {
        const actor_t *a = ac(b);
        out[n][0] = K_ACTOR, out[n++][1] = (short)a->id;
        out[n][0] = K_CLASS, out[n++][1] = (short)a->class_id;
        for (int i = 0; i < 5; i++)
            out[n][0] = i ? K_ARMOR : K_WEAPON, out[n++][1] = (short)a->equips[i];
    } else {
        out[n][0] = K_ENEMY, out[n++][1] = (short)en(b)->id;
    }
    for (int s = 2; s < MAX_STATES; s++)
        if (st[s])
            out[n][0] = K_STATE, out[n++][1] = (short)s;
    return n;
}

static double fold(int b, int code, int data, int how)
{
    short rows[8 + MAX_STATES][2];
    int n = trait_rows(b, rows);
    double r = how == T_PRODUCT;
    for (int i = 0; i < n; i++)
        fold_row(rows[i][0], rows[i][1], code, data, how, &r);
    return r;
}

/* First trait of a code; -1 when there is none. */
static int first_trait(int b, int code)
{
    short rows[8 + MAX_STATES][2];
    int n = trait_rows(b, rows);
    for (int i = 0; i < n; i++) {
        int id = rows[i][1], k = rows[i][0];
        if (id <= 0 || id >= R.n[k])
            continue;
        const trait_t *t = R.traits + R.rows[k][id][0];
        for (int j = R.rows[k][id][1]; j > 0; j--, t++)
            if (t->code == code)
                return t->data;
    }
    return -1;
}

static int param_of(int b, int k)
{
    int base;
    if (b > 0) {
        const actor_t *a = ac(b);
        base = (const int[]){a->mhp, a->mmp, a->atk, a->def, a->mat, a->mdf,
                             a->agi, a->luk}[k];
    } else {
        base = en(b)->prm[k];
    }
    int v = (int)(base * fold(b, 21, k, T_PRODUCT) + 0.5);
    int max = k == 0 && b < 0 ? 999999 : k < 2 ? 9999 : 999;
    int min = k != 1;
    return v < min ? min : v > max ? max : v;
}

static double xparam(int b, int k) { return fold(b, 22, k, T_SUM); }
static double sparam(int b, int k) { return fold(b, 23, k, T_PRODUCT); }
static int special_flag(int b, int k) { return fold(b, 62, k, T_COUNT) > 0; }

static int restriction(int b)
{
    int r = 0;
    const int *st = states_of(b);
    for (int s = 2; s < MAX_STATES; s++)
        if (st[s] && state_row(s)[ST_RESTR] > r)
            r = state_row(s)[ST_RESTR];
    return r;
}

static int can_move(int b)
{
    if (B.ex == 1 && !*ex_of(b))
        return 0;
    return alive(b) && restriction(b) != 4;
}

static int has_state_flag(int b, int flag)
{
    const int *st = states_of(b);
    for (int s = 2; s < MAX_STATES; s++)
        if (st[s] && (state_row(s)[ST_FLAGS] & flag))
            return 1;
    return 0;
}

static stats_t stats_of(int b)
{
    stats_t s;
    memset(&s, 0, sizeof(s));
    s.mhp = param_of(b, 0);
    s.mmp = param_of(b, 1);
    s.atk = param_of(b, 2);
    s.def = param_of(b, 3);
    s.mat = param_of(b, 4);
    s.mdf = param_of(b, 5);
    s.agi = param_of(b, 6);
    s.luk = param_of(b, 7);
    s.hp = *hp_of(b);
    s.mp = *mp_of(b);
    s.level = b > 0 ? ac(b)->level : 0;
    return s;
}

/* --- popups and positions -------------------------------------------------- */

static void battler_pos(int b, int *cx, int *feet, int *h)
{
    if (b > 0) {
        int i = party_index(b);
        *cx = ACTOR_X(i < 0 ? 0 : i);
        *feet = ACTOR_FEET;
        *h = 80;
    } else {
        const enemy_t *e = en(b);
        *cx = SX(e->sx);
        *feet = SY(e->sy);
        *h = e->img ? e->img->h : 60;
    }
}

static void popup(int b, const char *s, unsigned col)
{
    if (!B.active)
        return;
    int cx, feet, h;
    battler_pos(b, &cx, &feet, &h);
    if (B.popup_n == 16) {
        memmove(&B.popups[0], &B.popups[1], sizeof(B.popups[0]) * 15);
        B.popup_n--;
    }
    int k = B.popup_n++;
    B.popups[k].x = cx;
    B.popups[k].y = feet - h / 2 + (k % 3) * 9;
    B.popups[k].ttl = 80;
    B.popups[k].col = col;
    snprintf(B.popups[k].s, sizeof(B.popups[k].s), "%s", s);
}

static void popup_num(int b, int v, unsigned col)
{
    char s[16];
    snprintf(s, sizeof(s), "%d", v < 0 ? -v : v);
    popup(b, s, col);
}

static void motion(int b, int m, int hold)
{
    if (b <= 0)
        return;
    actor_t *a = ac(b);
    a->sv_motion = m;
    a->sv_hold = hold;
    a->sv_count = a->sv_pattern = 0;
}

/* --- states and HP ----------------------------------------------------------- */

/* A state that ends on its own after the bearer's action skips one count when the
 * bearer got it during its own action (YEP canAddStateFreeTurn). */
#define FREE_TURN 256

/* States taken off during the current action cannot come back in it. */
static struct { int b; char s[MAX_STATES]; } taken_off;

/* States that ran out stay in _result.removedStates and cannot return until the
 * battler's result is cleared: by its next action, a hit or an event. */
static char gone[MAX_ENEMIES + 32][MAX_STATES];
static char *gone_of(int b) { return gone[b < 0 ? -b - 1 : MAX_ENEMIES + (b & 31)]; }
static void clear_result(int b) { memset(gone_of(b), 0, MAX_STATES); }

/* Game_BattlerBase.refresh: resisted states go, HP and MP keep to the maximum. */
static void refresh_battler(int b)
{
    int *st = states_of(b);
    for (int s = 2; s < MAX_STATES; s++)
        if (st[s] && fold(b, 14, s, T_COUNT) > 0)
            st[s] = 0;
    int hp = param_of(b, 0), mp = param_of(b, 1);
    if (*hp_of(b) > hp)
        *hp_of(b) = hp;
    if (*mp_of(b) > mp)
        *mp_of(b) = mp;
}

static void remove_state(int b, int s)
{
    if (s == 1 && dead(b)) {                    /* revive */
        states_of(b)[1] = 0;
        if (*hp_of(b) <= 0)
            *hp_of(b) = 1;
        return;
    }
    if (s > 0 && s < MAX_STATES && states_of(b)[s]) {
        states_of(b)[s] = 0;
        refresh_battler(b);
        if (taken_off.b == b)
            taken_off.s[s] = 1;
    }
}

static void add_state(int b, int s)
{
    if (s <= 0 || s >= MAX_STATES || !alive(b) || fold(b, 14, s, T_COUNT) > 0)
        return;
    int *st = states_of(b);
    if (s == 1) {                               /* Game_BattlerBase.die */
        memset(st, 0, sizeof(int) * MAX_STATES);
        *hp_of(b) = 0;
        *choice_of(b) = (choice_t){0, 0, 0};
        if (b < 0) {
            st[1] = 1;
            en(b)->fade = 32;
            plat_log("battle: enemy %d (%s) falls", -b - 1, en(b)->name);
        } else {
            plat_log("battle: actor %d falls", b);
        }
        return;
    }
    const int32_t *r = state_row(s);
    int span = r[ST_MAX] - r[ST_MIN], held = restriction(b) > 0;
    if ((r[ST_BYRESTR] && held) || (taken_off.b == b && taken_off.s[s]) ||
        gone_of(b)[s])
        return;
    if (!st[s]) {
        st[s] = 1;
        if (!held && r[ST_RESTR] > 0) {         /* onRestrict */
            *choice_of(b) = (choice_t){0, 0, 0};
            for (int k = 2; k < MAX_STATES; k++)
                if (st[k] && state_row(k)[ST_BYRESTR])
                    st[k] = 0;
        }
        refresh_battler(b);
    }
    turns_of(b)[s] = r[ST_MIN] + roll(1 + (span > 0 ? span : 0));
    if (r[ST_AUTO] == 1 && B.active && B.phase == P_ACTION && B.user == b)
        turns_of(b)[s] |= FREE_TURN;
}

static void gain_hp(int b, int v)
{
    int *hp = hp_of(b), max = param_of(b, 0);
    *hp += v;
    if (*hp > max)
        *hp = max;
    if (*hp <= 0) {
        *hp = 0;
        if (b < 0)
            add_state(b, 1);        /* state 91 "RESIST DEATH" blocks it */
        else
            memset(ac(b)->states, 0, sizeof(ac(b)->states));
    }
}

static void gain_mp(int b, int v)
{
    int *mp = mp_of(b), max = param_of(b, 1);
    *mp += v;
    *mp = *mp < 0 ? 0 : *mp > max ? max : *mp;
}

/* YEP updateStateTurnTiming: timing 1 counts after each action of the bearer (a
 * battler that cannot act does not count), 2 at turn end; events hold both. */
static void count_states(int b, int timing)
{
    int *st = states_of(b), *tu = turns_of(b);
    clear_result(b);
    if (script_battle_active())
        return;
    for (int s = 2; s < MAX_STATES; s++) {
        if (!st[s] || state_row(s)[ST_AUTO] != timing)
            continue;
        if (tu[s] & FREE_TURN)
            tu[s] &= ~FREE_TURN;
        else if (tu[s] > 0)
            tu[s]--;
        if (tu[s] <= 0) {
            remove_state(b, s);
            gone_of(b)[s] = 1;
        }
    }
}

/* --- actions --------------------------------------------------------------- */

static const action_t *action_of(const choice_t *c)
{
    if (c->id <= 0 || c->id >= MAX_ACTIONS)
        return NULL;
    return c->kind == 1 ? &D.skills[c->id] : c->kind == 2 ? &D.items[c->id] : NULL;
}

static int for_opponent(int scope) { return scope >= 1 && scope <= 6; }

static int attack_skill(int b)
{
    int w = b > 0 ? ac(b)->equips[0] : 0;
    return w > 0 && w < R.n[K_WEAPON] && R.weapons[w][0] ? R.weapons[w][0] : 1;
}

static int can_use_skill(int b, int id)
{
    if (id <= 0 || id >= MAX_ACTIONS)
        return 0;
    const action_t *k = &D.skills[id];
    return k->occasion <= 1 && *mp_of(b) >= k->mp && restriction(b) != 4 &&
           !fold(b, 44, id, T_COUNT) &&
           !(k->stype && fold(b, 42, k->stype, T_COUNT)) &&
           (!k->wtype || b < 0 || ac(b)->wtype == k->wtype);
}

static int can_use_item(int id)
{
    return id > 0 && id < MAX_ACTIONS && BG->items[id] > 0 &&
           D.items[id].name[0] && D.items[id].occasion <= 1;
}

static int taunts(int b) { return has_state_flag(b, FL_TAUNT); }

/* YEP_Taunt: while somebody taunts, only taunting members can be chosen. */
static int targetable(int side, int *out, int bypass)
{
    int n = living(side, out), k = 0, keep[MAX_ENEMIES];
    for (int i = 0; i < n; i++)
        if (taunts(out[i]))
            keep[k++] = out[i];
    if (!k || bypass)
        return n;
    memcpy(out, keep, sizeof(int) * (size_t)k);
    return k;
}

static int random_target(int side, int bypass)
{
    int l[MAX_ENEMIES], n = targetable(side, l, bypass);
    double w[MAX_ENEMIES], sum = 0;
    for (int i = 0; i < n; i++)
        sum += w[i] = sparam(l[i], 0);
    double r = draw(draw_eff) * sum;
    for (int i = 0; i < n; i++)
        if ((r -= w[i]) <= 0)
            return l[i];
    return n ? l[n - 1] : 0;
}

static int valid_member(int b, int side)
{
    int l[MAX_ENEMIES], n = living(side, l);
    for (int i = 0; i < n; i++)
        if (l[i] == b)
            return 1;
    return 0;
}

/* smoothTarget: the wanted one, or the first living one when it is gone;
 * 0 picks at random.  A taunt turns the action to one of the taunting members. */
static int one_target(int side, int want, int bypass)
{
    int l[MAX_ENEMIES], n;
    if (!want)
        return random_target(side, bypass);
    n = targetable(side, l, bypass);
    if (!n)
        return 0;
    for (int i = 0; i < n; i++)
        if (l[i] == want)
            return want;
    return valid_member(want, side) ? l[roll(n)] : l[0];
}

static int make_targets(int user, const action_t *act, int want, int *out, int forced)
{
    int own = user < 0, foe = !own, l[MAX_ENEMIES], n = 0;
    int bypass = act->bypass_taunt || act->scope != 1;  /* YEP_Taunt isTauntable */
    int r = restriction(user);
    if (r >= 1 && r <= 3 && !forced) {          /* confusion */
        int side = r == 1 ? foe : r == 3 ? own : roll(2) ? own : foe;
        l[n] = random_target(side, bypass);
        n = l[0] != 0;
    } else switch (act->scope) {
    case 1:
        l[0] = one_target(foe, want, bypass);
        n = l[0] != 0;
        break;
    case 2: n = living(foe, l); break;
    case 3: case 4: case 5: case 6:
        for (int i = 0; i < act->scope - 2; i++)
            if ((l[n] = random_target(foe, 1)) != 0)
                n++;
        break;
    case 7:
        l[0] = one_target(own, want, 1);
        n = l[0] != 0;
        break;
    case 8: n = living(own, l); break;
    case 9: case 10: {
        int all[MAX_ENEMIES], m = members(own, all), hit = 0;
        for (int i = 0; i < m; i++)
            if (dead(all[i])) {
                if (all[i] == want)
                    hit = n;
                l[n++] = all[i];
            }
        if (act->scope == 9 && n) {
            l[0] = l[hit];
            n = 1;
        }
        break;
    }
    case 11: l[0] = user; n = 1; break;
    }
    int k = 0;
    for (int i = 0; i < n; i++)                 /* repeatTargets: a a a b b b */
        for (int j = 0; j < act->repeats && k < MAX_TARGETS; j++)
            out[k++] = l[i];
    return k;
}

static double element_rate(int user, int t, int element)
{
    if (element > 0)
        return fold(t, 11, element, T_PRODUCT);
    if (element == 0)
        return 1;
    double best = -1;                           /* the attacker's elements */
    for (int e = 1; e <= 6; e++)
        if (fold(user, 31, e, T_COUNT) > 0 ||
            (e == 1 && user > 0 && !ac(user)->equips[0])) {  /* bare hands: Blunt */
            double r = fold(t, 11, e, T_PRODUCT);
            if (r > best)
                best = r;
        }
    return best < 0 ? 1 : best;
}

static int damage_value(int user, int t, const action_t *act, int crit)
{
    stats_t a = stats_of(user), b = stats_of(t);
    int heal = act->type == 3 || act->type == 4;
    const char *p = act->formula;
    double v = expr(&p, &a, &b);
    if (v < 0)
        v = 0;
    v *= element_rate(user, t, act->element);
    if (heal)
        v *= sparam(t, 2);
    /* YEP_X_CriticalControl has formulas of its own, but the game loads it before
     * YEP_DamageCore and so it switches itself off: plain MV, three times. */
    if (crit)
        v *= 3;
    if (act->hit_type == 1)
        v *= sparam(t, 6);
    else if (act->hit_type == 2)
        v *= sparam(t, 7);
    int amp = (int)(v * act->variance / 100);
    if (amp > 0 && !dmg_test)
        v += roll(amp + 1) + roll(amp + 1) - amp;
    if (!heal && v > 0 && special_flag(t, 1) && restriction(t) != 4) {
        double grd = sparam(t, 1);
        v /= 2 * (grd > 0 ? grd : 1);
    }
    int out = (int)(v + 0.5);
    if (out > 9999)
        out = 9999;
    if (has_state_flag(t, FL_HP_LEFT_1))        /* always left at 1 HP */
        out = *hp_of(t) - 1;
    return out;
}

static void action_rates(int user, int t, const action_t *act, double *hit,
                         double *eva, double *cri)
{
    int phys = act->hit_type == 1, magic = act->hit_type == 2;
    *hit = act->success / 100.0 * (phys ? xparam(user, 0) : 1);
    *eva = phys ? xparam(t, 1) : magic ? xparam(t, 4) : 0;
    /* Vulnerable (23) asks for a sure critical, but its script needs the switched-off
     * YEP_X_CriticalControl and only raises an error in the original. */
    *cri = act->critical ? xparam(user, 2) * (1 - xparam(t, 3)) : 0;
}

/* Game_Action.apply.  Returns 1 when the action connected. */
static int apply_once(int user, int t, const action_t *act)
{
    int for_dead = act->scope == 9 || act->scope == 10;
    if (for_dead != dead(t))
        return 0;
    double hit, eva, cri;
    action_rates(user, t, act, &hit, &eva, &cri);
    if (draw(draw_hit) >= hit || draw(draw_eva) < eva) {
        if (B.active) {
            popup(t, "Miss", 0xFFFFFFFF);
            audio_play_sys(SYS_MISS);
        }
        return 0;
    }
    int crit = draw(draw_cri) < cri;
    if (act->type) {
        int v = damage_value(user, t, act, crit), type = act->type;
        if ((type == 3 || type == 4) && has_state_flag(t, FL_HP_LEFT_1))
            type -= 2;          /* HP - 1 replaces the negative value: it hurts */
        switch (type) {
        case 1: case 5: {
            if (act->type == 5 && v > *hp_of(t))
                v = *hp_of(t);
            gain_hp(t, -v);
            popup_num(t, v, crit ? 0xFF4040FF : 0xFFFFFFFF);
            if (v > 0) {
                int *st = states_of(t);
                for (int s = 2; s < MAX_STATES; s++)
                    if (st[s] && state_row(s)[ST_BYDMG] &&
                        roll(100) < state_row(s)[ST_CHANCE])
                        remove_state(t, s);
                if (t < 0)
                    en(t)->white = 12;
                else
                    motion(t, 4, 24);
                audio_play_sys(t < 0 ? SYS_ENEMY_DAMAGE : SYS_ACTOR_DAMAGE);
            }
            if (act->type == 5) {
                gain_hp(user, v);
                popup_num(user, v, 0x80FF80FF);
            }
            plat_log("battle: %s hits %d for %d%s, hp %d", act->name, t, v,
                     crit ? " (critical)" : "", *hp_of(t));
            break;
        }
        case 2: gain_mp(t, -v); popup_num(t, v, 0xC080FFFF); break;
        case 3: gain_hp(t, v); popup_num(t, v, 0x80FF80FF); break;
        case 4: gain_mp(t, v); popup_num(t, v, 0x80C0FFFF); break;
        }
    }
    double luk = 1 + (param_of(user, 7) - param_of(t, 7)) * 0.001;
    if (luk < 0)
        luk = 0;
    for (int i = 0; i < act->add_state_n; i++) {
        int s = act->add_state[i];
        double chance = act->add_chance[i];
        if (s == 0) {                           /* the weapon's own states */
            for (int k = 2; k < R.n[K_STATE] && k < MAX_STATES; k++) {
                double rate = fold(user, 32, k, T_SUM);
                if (rate > 0 &&
                    draw(draw_eff) < chance * rate * fold(t, 13, k, T_PRODUCT) * luk)
                    add_state(t, k);
            }
            continue;
        }
        if (act->hit_type != 0)
            chance *= fold(t, 13, s, T_PRODUCT) * luk;
        if (draw(draw_eff) < chance)
            add_state(t, s);
    }
    for (int i = 0; i < act->del_state_n; i++)
        remove_state(t, act->del_state[i]);
    if (act->hp_rate || act->hp_flat)
        gain_hp(t, param_of(t, 0) * act->hp_rate / 100 + act->hp_flat);
    if (act->mp_rate || act->mp_flat)
        gain_mp(t, param_of(t, 1) * act->mp_rate / 100 + act->mp_flat);
    if (t > 0 && act->grow_value)
        battle_actor_add_param(BG, t, act->grow_param, act->grow_value);
    if (t > 0 && act->learn)
        battle_actor_learn(BG, t, act->learn, 0);
    return 1;
}

static int apply_action(int user, int t, const action_t *act)
{
    clear_result(user);
    clear_result(t);
    memset(&taken_off, 0, sizeof(taken_off));
    taken_off.b = t;
    int r = apply_once(user, t, act);
    taken_off.b = 0;
    return r;
}

static int play_anim(int b, int id, int quiet)
{
    int cx, feet, h;
    if (draw_fixed)
        return 0;
    battler_pos(b, &cx, &feet, &h);
    return anim_start_battle(BG, id, cx, feet, h, quiet);
}

/* Starts an action; returns 0 when it cannot be done. */
static int start_action(int user, choice_t c, int forced)
{
    if (c.kind == 1 && c.id == 1)
        c.id = attack_skill(user);
    const action_t *act = action_of(&c);
    if (!act || !act->name[0] || (forced == 1 ? dead(user) : !alive(user)))
        return 0;
    if (!forced && (c.kind == 1 ? !can_use_skill(user, c.id)
                                : !can_use_item(c.id)))
        return 0;
    B.target_n = make_targets(user, act, c.target, B.targets, forced);
    if (!B.target_n && act->scope && forced != 1)   /* a forced one plays anyway */
        return 0;
    B.user = user;
    B.act = act;
    B.phase = P_ACTION;
    B.step = 0;
    snprintf(B.title, sizeof(B.title), "%s", act->name);
    if (c.kind == 1)
        gain_mp(user, -act->mp);
    else if (act->consumable)
        BG->items[c.id]--;
    if (act->common_event)
        B.reserved = act->common_event;
    if (user < 0) {
        en(user)->white = 10;
    } else {
        int wt = ac(user)->wtype;
        int swing = wt >= 0 && wt < D.atk_n ? 6 + D.atk_type[wt] : 6;
        motion(user, c.kind == 2 ? 11 : c.id == 2 ? 3
                     : act->type == 1 && act->hit_type == 1 ? swing : 10, 36);
    }
    plat_log("battle: turn %d, %d uses %s (%d target(s), first %d)", B.turn,
             user, act->name, B.target_n, B.target_n ? B.targets[0] : 0);
    if (fight_log)
        fight_action(user, c.kind == 2 ? 10000 + c.id : c.id, act);
    B.wait = 16;
    return 1;
}

static void action_step(void)
{
    const action_t *act = B.act;
    if (B.step == 0) {                          /* animation */
        int id = act->anim >= 0 ? act->anim
               : B.user > 0 ? ac(B.user)->weapon_anim : 39;
        int longest = 0, seen = 0;
        for (int i = 0; i < B.target_n && id > 0; i++) {
            int again = 0;
            for (int k = 0; k < i; k++)
                again |= B.targets[k] == B.targets[i];
            if (again)
                continue;
            int d = play_anim(B.targets[i], id, seen++ > 0);
            if (d > longest)
                longest = d;
        }
        B.wait = longest ? longest : 12;
        B.step = 1;
        return;
    }
    if (B.step == 1) {                          /* effects */
        int hits = 0;
        for (int i = 0; i < B.target_n; i++) {
            int t = B.targets[i], ally[MAX_ENEMIES];
            if (B.user < 0)
                en(B.user)->last = t > 0 ? party_index(t) : -t - 1;
            if (act->hit_type && act->type == 1 && !dead(t) &&
                *hp_of(t) < param_of(t, 0) / 4) {       /* substitute */
                int n = living(t < 0, ally);
                for (int k = 0; k < n; k++)
                    if (ally[k] != t && special_flag(ally[k], 2) &&
                        restriction(ally[k]) != 4) {
                        t = ally[k];
                        break;
                    }
            }
            for (int k = 0; k < act->hits; k++) {
                /* itemCnt; a target that falls now still strikes back */
                int cnt = act->hit_type == 1 && alive(t) && restriction(t) != 4 &&
                          draw(draw_eff) < xparam(t, 6);
                hits += apply_action(B.user, t, act);
                if (cnt && B.counter_n < 8 && (dead(t) || restriction(t) != 4))
                    B.counter[B.counter_n++] = t;
            }
        }
        B.wait = act->type || hits ? 36 : 20;
        B.step = 2;
        return;
    }
    while (B.counter_n) {                       /* HIME_CounterAfterHit */
        int t = B.counter[0], foe = B.user;
        memmove(B.counter, B.counter + 1, sizeof(int) * --B.counter_n);
        if (alive(foe)) {
            popup(t, "Counter", 0xFFE060FF);
            apply_action(t, foe, &D.skills[attack_skill(t)]);
            B.wait = 36;
            return;
        }
    }
    B.title[0] = 0;
    if (alive(B.user))
        count_states(B.user, 1);
    B.phase = B.back;
    B.back = P_TURN;
    for (int i = 0; i < B.target_n; i++)        /* IMMORTAL TARGETS until it ends */
        if (B.targets[i] < 0 && alive(B.targets[i]))
            en(B.targets[i])->hold = 1;
}

/* The action is over for good: targets an event brought to 0 HP fall now. */
static void release_targets(void)
{
    for (int i = 0; i < B.enemy_n; i++) {
        if (B.enemies[i].hold && B.enemies[i].hp <= 0)
            add_state(-i - 1, 1);
        B.enemies[i].hold = 0;
    }
}

/* --- troop ----------------------------------------------------------------- */

static void enemy_record(struct game *g, enemy_t *e, int id)
{
    if (id <= 0 || id >= R.n[K_ENEMY])
        return;
    const int32_t *r = R.enemies[id];
    e->id = id;
    memcpy(e->prm, r, sizeof(e->prm));
    snprintf(e->name, sizeof(e->name), "%s", R.strs + r[8]);
    e->action_n = r[10];
    memcpy(e->acts, r + 12, sizeof(e->acts));
    if (e->img && !strcmp(e->battler, R.strs + r[9]))
        return;
    if (e->img)
        img_free(e->img);
    art_serial++;
    e->img = NULL;
    snprintf(e->battler, sizeof(e->battler), "%s", R.strs + r[9]);
    if (e->battler[0]) {
        char path[512];
        snprintf(path, sizeof(path), "%s/img/enemies/%s.png", g->game_dir,
                 e->battler);
        if (img_load_png(&e->img, path) < 0) {
            e->img = NULL;
            plat_log("battle: enemy image '%s' missing", e->battler);
        }
    }
}

static void load_troop(struct game *g, int troop_id)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/data/troops/T%03d.evb", g->game_dir, troop_id);
    free_enemies();
    evb_unref(B.troop);
    B.troop = evb_load(path);
    if (!B.troop)
        return;
    for (int i = 0; i < B.troop->nevents && i < MAX_ENEMIES; i++) {
        const int32_t *m = B.troop->events[i];
        enemy_t *e = &B.enemies[B.enemy_n++];
        memset(e, 0, sizeof(*e));
        enemy_record(g, e, m[0]);
        e->sx = m[1];
        e->sy = m[2];
        e->hidden = m[3];
        e->hp = param_of(-i - 1, 0);
        e->mp = param_of(-i - 1, 1);
    }
}

static int turn_matches(int a, int b)
{
    int n = B.turn;
    return b == 0 ? n == a : n > 0 && n >= a && n % b == a % b;
}

static void enemy_choose(int b)
{
    enemy_t *e = en(b);
    e->c = (choice_t){0, 0, 0};
    e->slot = can_move(b);
    if (!e->slot)
        return;
    int ok[4], n = 0, best = 0;
    for (int i = 0; i < e->action_n; i++) {
        const int32_t *a = e->acts[i];
        double p1 = a[3] / 1000.0, p2 = a[4] / 1000.0;
        int fine = 1;
        switch (a[2]) {
        case 1: fine = turn_matches((int)p1, (int)p2); break;
        case 2: {
            double r = e->hp / (double)param_of(b, 0);
            fine = r >= p1 && r <= p2;
            break;
        }
        case 3: {
            double r = e->mp / (double)(param_of(b, 1) ? param_of(b, 1) : 1);
            fine = r >= p1 && r <= p2;
            break;
        }
        case 4: fine = (int)p1 > 0 && (int)p1 < MAX_STATES && e->states[(int)p1]; break;
        case 5: {
            int top = 0;
            for (int k = 0; k < party_n; k++)
                if (A[k].level > top)
                    top = A[k].level;
            fine = top >= (int)p1;
            break;
        }
        case 6: fine = BG->switches[(int)p1] != 0; break;
        }
        if (fine && can_use_skill(b, a[0])) {
            ok[n++] = i;
            if (a[1] > best)
                best = a[1];
        }
    }
    int zero = best - 3, sum = 0;
    for (int i = 0; i < n; i++)
        if (e->acts[ok[i]][1] > zero)
            sum += e->acts[ok[i]][1] - zero;
    if (sum <= 0)
        return;
    int r = roll(sum);
    for (int i = 0; i < n; i++) {
        int w = e->acts[ok[i]][1] - zero;
        if (w > 0 && (r -= w) < 0) {
            e->c = (choice_t){1, e->acts[ok[i]][0], 0};
            return;
        }
    }
}

/* --- events ---------------------------------------------------------------- */

static int page_ready(const int32_t *p)
{
    if (!p[11] && !p[8] && !p[0] && !p[3] && !p[6])
        return 0;
    if (p[11] && B.phase != P_TURNEND)
        return 0;
    if (p[8] && !turn_matches(p[9], p[10]))
        return 0;
    if (p[0]) {
        if (p[1] < 0 || p[1] >= B.enemy_n ||
            B.enemies[p[1]].hp * 100.0 / param_of(-p[1] - 1, 0) > p[2])
            return 0;
    }
    if (p[3]) {
        actor_t *a = ac(p[4]);
        if (!a || a->hp * 100.0 / param_of(p[4], 0) > p[5])
            return 0;
    }
    return !p[6] || BG->switches[p[7]];
}

static int check_end(void)
{
    int l[MAX_ENEMIES];
    int r = !party_n || B.abort ? 2 : !living(0, l) ? 3 : !living(1, l) ? 1 : 0;
    if (!r)
        return 0;
    B.result = r;
    B.phase = P_OVER;
    B.wait = r == 1 ? 70 : r == 3 ? 60 : 20;
    if (r == 1) {
        for (int i = 0; i < battle_members(); i++)
            if (A[i].hp > 0)
                motion(A[i].id, 13, 200);
        term_fmt(B.title, sizeof(B.title), game_term("victory"),
                 party_n ? A[0].name : "", "", "");
    }
    plat_log("battle: over, result %d (turn %d)", r, B.turn);
    return 1;
}

/* BattleManager.updateEvent: 1 while something keeps the turn waiting. */
static int events_busy(int buttons)
{
    for (int guard = 0; guard < 24; guard++) {
        if (B.forced) {
            int b = B.forced;
            choice_t c = B.forced_choice;
            B.forced = 0;
            if (B.phase != P_TURN && B.phase != P_TURNEND)
                B.order_i = B.order_n = 0;
            B.back = P_TURN;    /* endAction: the turn then ends (again) */
            if (start_action(b, c, 1))
                return 1;
            B.back = P_TURN;
        }
        if (script_battle_active()) {
            script_battle_update(BG, guard ? 0 : buttons);
            if (!B.active || BG->gameover_active || BG->title_active)
                return 1;
            if (B.abort && !BG->msg_active) {   /* checkAbort: at once */
                script_battle_stop();
                B.forced = 0;
                return check_end();
            }
            if (B.forced)
                continue;
            if (script_battle_active())
                return 1;
        }
        if (B.reserved) {
            int id = B.reserved;
            B.reserved = 0;
            if (id > 0 && id < BG->ce->nevents) {
                script_battle_start(BG, BG->ce, BG->ce->events[id][4]);
                continue;
            }
        }
        int i = 0;
        for (; i < B.troop->npages && i < 32; i++)
            if (!B.page_done[i] && (page_ready(B.troop->pages[i]) || fight_aimed(i)))
                break;
        if (i >= B.troop->npages || i >= 32)
        {
            release_targets();
            return check_end();                 /* HIME_EndPhaseTriggers */
        }
        if (B.troop->pages[i][12] <= 1)
            B.page_done[i] = 1;
        if (fight_log)
            fight_put(5, i, B.phase == P_TURNEND, 0, 0, 0, 0, 0);
        script_battle_start(BG, B.troop, B.troop->pages[i][18]);
    }
    return 1;
}

/* --- turns ------------------------------------------------------------------- */

static int can_input(int b)
{
    return can_move(b) && restriction(b) == 0 && !special_flag(b, 0);
}

static void build_commands(void)
{
    static const char *const TYPES[] = {"", "Skills", "Flower magic", "Skill",
                                        "Special"};
    int b = B.cur;
    B.cmd_n = 0;
    B.cmd[B.cmd_n++] = (cmd_t){"Attack", M_ENEMY, 0};
    for (int t = 1; t < 5; t++)
        if (fold(b, 41, t, T_COUNT) > 0)
            B.cmd[B.cmd_n++] = (cmd_t){TYPES[t], M_SKILL, t};
    B.cmd[B.cmd_n++] = (cmd_t){"Guard", M_CMD, 0};
    B.cmd[B.cmd_n++] = (cmd_t){"Item", M_ITEM, 0};
}

static int speed_of(int b)
{
    const choice_t *c = choice_of(b);
    const action_t *a = action_of(c);
    if (!a)
        return param_of(b, 6);
    return param_of(b, 6) + a->speed +
           (c->kind == 1 && (c->id == 1 || c->id == attack_skill(b))
            ? (int)fold(b, 33, 0, T_SUM) : 0);
}

/* YEP getNextSubject sorts the battlers still to act before each action. */
static void sort_order(void)
{
    int speed[2 * MAX_ENEMIES];
    for (int i = B.order_i; i < B.order_n; i++) {
        int b = B.order[i], s = speed_of(b), k = i;
        int rank = b > 0 ? party_index(b) : 100 - b;
        for (; k > B.order_i; k--) {
            int o = B.order[k - 1], before = o > 0 ? party_index(o) : 100 - o;
            if (speed[k - 1] > s || (speed[k - 1] == s && before < rank))
                break;
            speed[k] = speed[k - 1];
            B.order[k] = o;
        }
        speed[k] = s;
        B.order[k] = b;
    }
}

static void start_turn(void)
{
    fight_new = 1;
    if (fight_log)
        fight_snapshot();
    B.phase = P_TURN;
    B.ended = 0;
    B.cur = 0;
    if (B.ex != 1) {
        B.turn++;
        for (int i = 0; i < B.troop->npages && i < 32; i++)
            if (B.troop->pages[i][12] == 1)
                B.page_done[i] = 0;
    }
    int l[2 * MAX_ENEMIES], n = members(0, l);
    n += members(1, l + n);
    B.order_n = B.order_i = 0;
    for (int i = 0; i < n; i++)
        if (B.ex != 1 || *ex_of(l[i]))
            B.order[B.order_n++] = l[i];
}

static void next_input(void)
{
    int at = B.cur ? party_index(B.cur) : -1;
    for (at++; at < battle_members(); at++)
        if (can_input(A[at].id)) {
            B.cur = A[at].id;
            B.mode = M_CMD;
            B.sel = B.scroll = 0;
            build_commands();
            motion(B.cur, 0, 0);
            return;
        }
    start_turn();
}

/* Galv_ExAgiTurn: battlers 50% faster than the other side's average move in
 * an extra turn, which alternates with the normal ones. */
static void setup_extra_turn(void)
{
    int l[2 * MAX_ENEMIES], first = B.ex < 0, n = members(0, l);
    double mine = 0, theirs = 0;
    if (first || B.ex == 1) {
        B.ex = 0;
        return;
    }
    for (int i = 0; i < n; i++)
        mine += param_of(l[i], 6) / (double)n;
    int m = members(1, l + n);
    for (int i = 0; i < m; i++)
        theirs += param_of(l[n + i], 6) / (double)m;
    int any = 0;
    for (int i = 0; i < n + m; i++) {
        double other = i < n ? theirs : mine;
        *ex_of(l[i]) = can_move(l[i]) && param_of(l[i], 6) > other * 1.5;
        any |= *ex_of(l[i]);
    }
    B.ex = any;
    if (any)
        plat_log("battle: extra turn");
}

/* Game_Action.evaluate */
static double action_worth(int user, const action_t *act)
{
    int own = user < 0, foe = !own, l[MAX_ENEMIES], n;
    double best = 0, sum = 0;
    if (act->scope == 11)
        l[0] = user, n = 1;
    else
        n = targetable(for_opponent(act->scope) ? foe : own, l, act->bypass_taunt);
    for (int i = 0; i < n; i++) {
        double v = 0;
        int max = param_of(l[i], 0), lost = max - *hp_of(l[i]);
        if (act->type == 1 || act->type == 5) {
            v = damage_value(user, l[i], act, 0) / (double)(*hp_of(l[i]) > 1 ? *hp_of(l[i]) : 1);
        } else if (act->type == 3) {
            int h = damage_value(user, l[i], act, 0);
            v = (h < lost ? h : lost) / (double)max;
        }
        sum += v;
        if (v > best)
            best = v;
    }
    best = (act->scope == 2 || act->scope == 8 ? sum : best) * act->repeats;
    return best > 0 ? best + rnd01() : best;
}

/* Game_Actor.makeAutoBattleActions: ghouls, skeletons, Moonless, the golem... */
static choice_t auto_choice(int b)
{
    const actor_t *a = ac(b);
    choice_t c = {1, 1, 0};
    double top = action_worth(b, &D.skills[attack_skill(b)]);
    for (int i = 0; i < a->skill_n; i++) {
        int id = a->skills[i];
        if (!can_use_skill(b, id) || fold(b, 41, D.skills[id].stype, T_COUNT) <= 0)
            continue;
        double v = action_worth(b, &D.skills[id]);
        if (v > top)
            top = v, c.id = id;
    }
    return c;
}

static void start_input(void)
{
    setup_extra_turn();
    int l[2 * MAX_ENEMIES], n = members(0, l);
    for (int i = 0; i < n; i++) {
        choice_t *c = choice_of(l[i]);
        *c = (choice_t){0, 0, 0};
        if (can_move(l[i]) && (restriction(l[i]) || special_flag(l[i], 0)))
            *c = restriction(l[i]) ? (choice_t){1, 1, 0} : auto_choice(l[i]);
    }
    n = members(1, l);
    for (int i = 0; i < n; i++)
        enemy_choose(l[i]);
    B.phase = P_INPUT;
    B.cur = 0;
    next_input();
}

static void end_turn(void)
{
    B.phase = P_TURNEND;
    if (B.ex == 1 || B.ended)                   /* YEP: once per turn */
        return;
    B.ended = 1;
    int l[2 * MAX_ENEMIES], n = members(0, l);
    n += members(1, l + n);
    for (int i = 0; i < n; i++) {
        int b = l[i];
        if (!alive(b))
            continue;
        int v = (int)floor(param_of(b, 0) * xparam(b, 7));
        if (v < 0 && -v >= *hp_of(b))
            v = 1 - *hp_of(b);                  /* optSlipDeath is off */
        if (v) {
            gain_hp(b, v);
            popup_num(b, v, v < 0 ? 0xFFA0A0FF : 0x80FF80FF);
        }
        v = (int)floor(param_of(b, 1) * xparam(b, 8));
        if (v)
            gain_mp(b, v);
        count_states(b, 2);
    }
}

static void turn_step(void)
{
    while (B.order_i < B.order_n) {
        sort_order();
        int b = B.order[B.order_i++];
        if (b > 0 ? party_index(b) < 0 : -b > B.enemy_n)
            continue;
        if (!alive(b))
            continue;
        choice_t c = *choice_of(b);
        *choice_of(b) = (choice_t){0, 0, 0};
        if (b < 0)
            en(b)->slot = 0;
        B.back = P_TURN;
        if (b < 0 && can_move(b) && restriction(b) > 0)
            c = (choice_t){1, 1, 0};            /* Game_Action.prepare */
        if (c.kind && can_move(b) && start_action(b, c, draw_fixed && !fight_log))
            return;
    }
    end_turn();
}

/* --- player input -------------------------------------------------------- */

static int by_x(const void *p, const void *q)
{
    return en(*(const int *)p)->sx - en(*(const int *)q)->sx;
}

static void open_targets(int mode, int scope)
{
    B.from = B.mode;
    B.from_sel = B.sel;
    B.from_scroll = B.scroll;
    if (mode == M_ENEMY) {
        B.list_n = targetable(1, B.list, action_of(&B.pick)->bypass_taunt);
        qsort(B.list, (size_t)B.list_n, sizeof(int), by_x);
        B.sel = B.list_n - 1;                   /* furthestRight() */
        for (int i = 0; i < B.list_n; i++)
            if (B.list[i] == B.last_target)
                B.sel = i;
    } else {
        B.list_n = 0;
        for (int i = 0; i < battle_members(); i++)
            if ((A[i].hp <= 0) == (scope == 9))
                B.list[B.list_n++] = A[i].id;
        B.sel = 0;
    }
    if (B.list_n)
        B.mode = mode;
    else
        audio_play_sys(SYS_BUZZER);
}

static void commit(int target)
{
    B.pick.target = target;
    *choice_of(B.cur) = B.pick;
    next_input();
}

static void choose(int kind, int id)
{
    B.pick = (choice_t){kind, id, 0};
    if (kind == 1 && id == 1)
        B.pick.id = attack_skill(B.cur);
    int scope = action_of(&B.pick)->scope;
    B.pick.id = id;
    if (scope == 1)
        open_targets(M_ENEMY, scope);
    else if (scope == 7 || scope == 9)
        open_targets(M_ALLY, scope);
    else
        commit(0);
}

static void open_list(int mode, int stype)
{
    B.list_n = 0;
    if (mode == M_SKILL) {
        const actor_t *a = ac(B.cur);
        for (int i = 0; i < a->skill_n && B.list_n < MAX_LIST; i++)
            if (D.skills[a->skills[i]].stype == stype &&
                D.skills[a->skills[i]].occasion <= 1)
                B.list[B.list_n++] = a->skills[i];
        for (int s = 1; s < MAX_ACTIONS && B.list_n < MAX_LIST; s++)
            if (D.skills[s].stype == stype && fold(B.cur, 43, s, T_COUNT) > 0)
                B.list[B.list_n++] = s;
    } else {
        for (int i = 1; i < MAX_ACTIONS && B.list_n < MAX_LIST; i++)
            if (can_use_item(i))
                B.list[B.list_n++] = i;
    }
    if (!B.list_n) {
        audio_play_sys(SYS_BUZZER);
        return;
    }
    B.cmd_sel = B.sel;
    B.mode = mode;
    B.sel = B.scroll = 0;
}

static void run_away(void)
{
    int l[MAX_ENEMIES], n = members(0, l);
    double p = 0, t = 0;
    for (int i = 0; i < n; i++)
        p += param_of(l[i], 6) / (double)n;
    n = members(1, l);
    for (int i = 0; i < n; i++)
        t += param_of(l[i], 6) / (double)n;
    double ratio = 0.5 * p / (t > 0 ? t : 1) + B.escape_fails * 0.1;
    audio_play_sys(SYS_ESCAPE);
    if (rnd01() < ratio) {
        B.abort = 1;
        B.phase = P_TURN;
        B.order_n = 0;
        plat_log("battle: escaped");
        return;
    }
    B.escape_fails++;
    snprintf(B.title, sizeof(B.title), "%s", game_term("escapeFailure"));
    for (int i = 0; i < battle_members(); i++)
        A[i].c = (choice_t){0, 0, 0};
    start_turn();
    B.wait = 60;
    plat_log("battle: escape failed");
}

static void input_step(int press)
{
    int n = B.mode == M_PARTY ? 2 : B.mode == M_CMD ? B.cmd_n : B.list_n;
    int cols = B.mode == M_SKILL || B.mode == M_ITEM ? 2 : 1;
    int old = B.sel;
    if (B.mode >= M_ENEMY) {
        if (press & (PB_LEFT | PB_UP))
            B.sel = (B.sel + n - 1) % n;
        if (press & (PB_RIGHT | PB_DOWN))
            B.sel = (B.sel + 1) % n;
    } else {
        if (press & PB_UP)
            B.sel = B.sel >= cols ? B.sel - cols : cols == 1 ? n - 1 : B.sel;
        if (press & PB_DOWN)
            B.sel = B.sel + cols < n ? B.sel + cols : cols == 1 ? 0 : n - 1;
        if (cols == 2 && (press & PB_LEFT) && B.sel > 0)
            B.sel--;
        if (cols == 2 && (press & PB_RIGHT) && B.sel + 1 < n)
            B.sel++;
    }
    if (B.sel != old)
        audio_play_sys(SYS_CURSOR);

    if (press & PB_CANCEL) {
        audio_play_sys(SYS_CANCEL);
        switch (B.mode) {
        case M_PARTY: break;
        case M_CMD: {                           /* back to the actor before */
            int at = party_index(B.cur) - 1;
            while (at >= 0 && !can_input(A[at].id))
                at--;
            if (at >= 0) {
                B.cur = A[at].id;
                A[at].c = (choice_t){0, 0, 0};
                build_commands();
            } else {
                B.mode = M_PARTY;
            }
            B.sel = 0;
            break;
        }
        case M_SKILL: case M_ITEM: B.mode = M_CMD; B.sel = B.cmd_sel; break;
        default:
            B.mode = B.from;
            if (B.from == M_SKILL || B.from == M_ITEM) {
                int sel = B.from_sel;
                B.sel = B.cmd_sel;
                open_list(B.from, B.from == M_SKILL ? B.cmd[B.cmd_sel].stype : 0);
                B.sel = sel;
            } else {
                B.sel = B.from_sel;
            }
        }
        return;
    }
    if (!(press & PB_OK))
        return;
    audio_play_sys(SYS_OK);
    switch (B.mode) {
    case M_PARTY:
        if (B.sel == 0) {
            B.mode = M_CMD;
        } else if (B.can_escape) {
            run_away();
        } else {
            audio_play_sys(SYS_BUZZER);
        }
        B.sel = 0;
        break;
    case M_CMD: {
        const cmd_t *c = &B.cmd[B.sel];
        if (c->mode == M_ENEMY)
            choose(1, 1);
        else if (c->mode == M_CMD)
            choose(1, 2);
        else
            open_list(c->mode, c->stype);
        break;
    }
    case M_SKILL:
        if (can_use_skill(B.cur, B.list[B.sel]))
            choose(1, B.list[B.sel]);
        else
            audio_play_sys(SYS_BUZZER);
        break;
    case M_ITEM: choose(2, B.list[B.sel]); break;
    case M_ENEMY:
        B.last_target = B.list[B.sel];
        commit(B.list[B.sel]);
        break;
    case M_ALLY: commit(B.list[B.sel]); break;
    }
}

/* --- frame --------------------------------------------------------------- */

static void motion_tick(void)
{
    for (int i = 0; i < party_n; i++) {
        actor_t *a = &A[i];
        if (++a->sv_count >= 12) {
            a->sv_count = 0;
            a->sv_pattern++;
        }
        if (a->sv_hold > 0)
            a->sv_hold--;
    }
    for (int i = 0; i < B.enemy_n; i++) {
        if (B.enemies[i].white > 0)
            B.enemies[i].white--;
        if (B.enemies[i].fade > 0)
            B.enemies[i].fade--;
    }
    int n = 0;
    for (int i = 0; i < B.popup_n; i++)
        if (--B.popups[i].ttl > 0)
            B.popups[n++] = B.popups[i];
    B.popup_n = n;
}

void battle_abort(void)
{
    if (!B.active)
        return;
    script_battle_stop();
    memset(gone, 0, sizeof(gone));
    anim_stop();
    free_enemies();
    free_actor_sv();
    evb_unref(B.troop);
    B.troop = NULL;
    if (B.bb1)
        img_free(B.bb1);
    art_serial++;
    B.bb1 = NULL;
    B.active = 0;
    battle_bgm_on = 0;
}

static void finish_battle(struct game *g)
{
    int result = B.result, can_lose = B.can_lose;
    battle_abort();
    for (int i = 0; i < party_n; i++) {
        for (int s = 2; s < MAX_STATES; s++)
            if (A[i].states[s] && state_row(s)[ST_BATTLEEND])
                A[i].states[s] = 0;
        if (result == 3 && can_lose && A[i].hp <= 0)
            A[i].hp = 1;
    }
    g->pages_dirty = 1;
    if (result == 3 && !can_lose) {
        game_game_over(g);
        return;
    }
    audio_stop_bgm();
    if (g->map.bgm_name[0])
        audio_play_bgm(g->map.bgm_name, g->map.bgm_volume);
    if (g->map.autoplay_bgs && g->map.bgs_name[0])
        audio_play_bgs(g->map.bgs_name, g->map.bgs_volume);
}

void battle_update(struct game *g, int buttons)
{
    BG = g;
    B.frame++;
    motion_tick();
    int press = buttons & ~B.prev_buttons;
    B.prev_buttons = buttons;
    if (B.wait > 0) {
        B.wait--;
        return;
    }
    switch (B.phase) {
    case P_INPUT: input_step(press); return;
    case P_ACTION: action_step(); return;
    case P_OVER: finish_battle(g); return;
    }
    if (events_busy(buttons))
        return;
    B.title[0] = 0;
    if (B.phase == P_TURN)
        turn_step();
    else
        start_input();
}

static void load_backdrop(struct game *g)
{
    const char *n1 = g->map.battleback1, *n2 = g->map.battleback2;
    char path[512];
    B.bb1 = NULL;
    if (!n1[0] && !n2[0])
        return;
    img_t *bg = img_new(g->width, g->height);
    if (!bg)
        return;
    img_fill(bg, 0, 0, bg->w, bg->h, 0x000000FF);
    for (int i = 0; i < 2; i++) {
        const char *n = i ? n2 : n1;
        img_t *im = NULL;
        if (!n[0])
            continue;
        snprintf(path, sizeof(path), "%s/img/battlebacks%d/%s.png", g->game_dir,
                 i + 1, n);
        if (img_load_png(&im, path) == 0 && im) {
            img_blit_scaled(bg, im, 0, 0, im->w, im->h, 0, 0, bg->w, bg->h);
            img_free(im);
        } else {
            plat_log("battle: backdrop '%s' missing", n);
        }
    }
    B.bb1 = bg;
    art_serial++;
}

int battle_start(struct game *g, int troop_id)
{
    BG = g;
    memset(gone, 0, sizeof(gone));
    load_db(g);
    if (load_rules(g) < 0)
        return -1;
    if (party_n == 0)
        battle_load_party(g);
    if (party_n == 0)
        return -1;
    if (troop_id <= 0) {
        if (g->map.encounter_count <= 0)
            return -1;
        troop_id = g->map.encounters[rand() % g->map.encounter_count];
    }
    battle_abort();
    anim_stop();
    memset(&B, 0, sizeof(B));
    load_troop(g, troop_id);
    if (!B.troop || !B.enemy_n) {
        plat_log("battle: troop %d is empty, skipped", troop_id);
        evb_unref(B.troop);
        B.troop = NULL;
        return -1;
    }
    load_backdrop(g);
    B.active = 1;
    B.can_escape = 1;
    B.back = P_TURN;
    B.ex = -1;
    B.prev_buttons = ~0;
    B.wait = 20;
    battle_icons(g);
    for (int i = 0; i < party_n; i++) {
        A[i].c = (choice_t){0, 0, 0};
        A[i].sv_hold = 0;
    }
    battle_play_bgm(g);
    g->fps_last = plat_wall_ms();
    g->fps_frames = 0;
    plat_log("battle: start troop %d (%d enemies, %d pages), party %d", troop_id,
             B.enemy_n, B.troop->npages, party_n);
    img_stat_log("battle start");
    return 0;
}

/* --- commands and conditions of the troop events ------------------------- */

int battle_enemy_cond(int idx, int what, int state)
{
    if (!B.active || idx < 0 || idx >= B.enemy_n)
        return 0;
    return what == 0 ? alive(-idx - 1)
                     : state > 0 && state < MAX_STATES && B.enemies[idx].states[state];
}

int battle_enemy_value(int idx, int what)
{
    if (!B.active || idx < 0 || idx >= B.enemy_n)
        return 0;
    return what == 0 ? B.enemies[idx].hp : what == 1 ? B.enemies[idx].mp
         : what < 10 ? param_of(-idx - 1, what - 2) : 0;
}

void battle_enemy_cmd(struct game *g, int code, int idx, int value, int arg)
{
    BG = g;
    if (!B.active)
        return;
    int quiet = 0;
    if (code == 337 && arg)
        idx = -1;
    for (int i = idx < 0 ? 0 : idx; i < (idx < 0 ? B.enemy_n : idx + 1); i++) {
        if (i >= B.enemy_n)
            break;
        enemy_t *e = &B.enemies[i];
        int b = -i - 1;
        switch (code) {
        case 331:
            if (!alive(b))
                break;
            if (!arg && e->hp <= -value)
                value = 1 - e->hp;
            if (e->hold && e->hp + value <= 0)
                e->hp = 0;                      /* falls in release_targets */
            else
                gain_hp(b, value);
            break;
        case 332: gain_mp(b, value); break;
        case 333:
            if (arg)
                add_state(b, value);
            else
                remove_state(b, value);
            clear_result(b);
            break;
        case 334:
            if (dead(b))
                e->fade = 0;
            memset(e->states, 0, sizeof(e->states));
            e->hp = param_of(b, 0);
            e->mp = param_of(b, 1);
            break;
        case 335: e->hidden = 0; break;
        case 336:
            plat_log("battle: enemy %d becomes %d", i, value);
            enemy_record(g, e, value);
            if (e->hp > param_of(b, 0))
                e->hp = param_of(b, 0);
            if (e->slot)
                enemy_choose(b);
            break;
        case 337:
            if (idx >= 0 ? !e->hidden : alive(b))
                play_anim(b, value, quiet++ > 0);
            break;
        }
    }
}

/* Command 339: type 0 enemy index, 1 actor id; target -2 last, -1 random. */
void battle_force_action(struct game *g, int type, int id, int skill, int target)
{
    BG = g;
    int b = type == 0 ? -id - 1 : id;
    if (fight_log)
        fight_put(6, type, id, skill, target, 0, 0, 0);
    if (!B.active || (type == 0 ? id < 0 || id >= B.enemy_n : party_index(id) < 0) ||
        dead(b))
        return;
    int foe[MAX_ENEMIES], n = members(b < 0 ? 0 : 1, foe), t = 0;
    if (target == -2)
        target = b < 0 ? en(b)->last : 0;
    if (target >= 0 && b < 0)
        t = n ? foe[target < n ? target : 0] : 0;
    else if (target >= 0)
        t = -target - 1;
    else if (skill > 0 && skill < MAX_ACTIONS)
        t = random_target(D.skills[skill].scope >= 7 ? b < 0 : b > 0, 1);
    *choice_of(b) = (choice_t){0, 0, 0};
    if (b < 0)
        en(b)->slot = 0;
    B.forced = b;
    B.forced_choice = (choice_t){1, skill, t};
}

void battle_abort_cmd(void) { B.abort = 1; }

/* --- drawing -------------------------------------------------------------- */

/* Copies a sprite cell; white 0..255 brightens it, alpha 0..256 fades it. */
static void blit_fx(img_t *v, const img_t *s, int sx, int sy, int w, int h,
                    int dx, int dy, int white, int alpha)
{
    for (int y = 0; y < h; y++) {
        if (dy + y < 0 || dy + y >= v->h)
            continue;
        const unsigned char *p = s->px + ((size_t)(sy + y) * s->w + sx) * 4;
        unsigned char *d = v->px + ((size_t)(dy + y) * v->w + dx) * 4;
        for (int x = 0; x < w; x++, p += 4, d += 4) {
            if (!p[3] || dx + x < 0 || dx + x >= v->w)
                continue;
            int a = p[3] * alpha >> 8;
            a += a >> 7;
            for (int c = 0; c < 3; c++) {
                int q = white ? p[c] + ((255 - p[c]) * white >> 8) : p[c];
                d[c] = (unsigned char)(d[c] + ((q - d[c]) * a >> 8));
            }
        }
    }
}

static int targeted(int b)
{
    return B.phase == P_INPUT && B.mode >= M_ENEMY && B.sel < B.list_n &&
           B.list[B.sel] == b;
}

/* --- kept drawings ----------------------------------------------------------
 * Backdrop and enemies, and the windows at the bottom, mostly look as in the
 * frame before.  What they are made of goes into a number; while it stays the
 * same, the pixels of game_keep_page() are used. */
static struct {
    unsigned scene, scene_kept, under, panel_kept;
} K;

static unsigned mix_bytes(unsigned h, const void *p, size_t n)
{
    const unsigned char *b = p;
    while (n--)
        h = (h ^ *b++) * 16777619u;
    return h;
}

static unsigned mix_int(unsigned h, unsigned v)
{
    h = (h ^ v) * 16777619u;
    return h ^ h >> 15;
}

static void keep_report(const char *what, unsigned *seen, unsigned *bad, int wrong)
{
    *bad += (unsigned)(wrong != 0);
    if (++*seen % 60 == 0 || (*bad && *seen % 60 == 0))
        plat_log("keepcheck %s: %u frames, %u wrong", what, *seen, *bad);
}

/* v NULL: only what would be drawn, as a number. */
static unsigned draw_enemies(img_t *v)
{
    unsigned sum = mix_int(mix_int(2166136261u, art_serial), (unsigned)(uintptr_t)B.bb1);
    int order[MAX_ENEMIES], n = 0;
    for (int i = 0; i < B.enemy_n; i++) {       /* by y, later ones behind */
        int k = n++;
        for (; k > 0 && (B.enemies[order[k - 1]].sy > B.enemies[i].sy ||
                         (B.enemies[order[k - 1]].sy == B.enemies[i].sy)); k--)
            order[k] = order[k - 1];
        order[k] = i;
    }
    for (int i = 0; i < n; i++) {
        const enemy_t *e = &B.enemies[order[i]];
        int b = -order[i] - 1, alpha = 256, white = e->white * 12;
        if (!e->img || e->hidden)
            continue;
        if (e->states[1]) {
            int how = first_trait(b, 63);
            if (how != 3)
                alpha = how == 2 ? 0 : e->fade * 8;
            if (!alpha)
                continue;
        }
        if (targeted(b))
            white = 40 + 60 * ((B.frame / 6) % 3);
        sum = mix_int(mix_int(sum, (unsigned)(uintptr_t)e->img), (unsigned)white);
        sum = mix_int(mix_int(mix_int(sum, (unsigned)alpha), (unsigned)e->sx), (unsigned)e->sy);
        if (v)
            blit_fx(v, e->img, 0, 0, e->img->w, e->img->h, SX(e->sx) - e->img->w / 2,
                    SY(e->sy) - e->img->h, white, alpha);
    }
    return sum ? sum : 1;
}

static void actor_sheet(actor_t *a)
{
    if (a->sv && !strcmp(a->sv_name, a->battler))
        return;
    if (a->sv)
        img_free(a->sv);
    art_serial++;
    a->sv = NULL;
    snprintf(a->sv_name, sizeof(a->sv_name), "%s", a->battler);
    if (!a->battler[0])
        return;
    char path[512];
    snprintf(path, sizeof(path), "%s/img/sv_actors/%s.png", BG->game_dir,
             a->battler);
    if (img_load_png(&a->sv, path) < 0) {
        a->sv = NULL;
        plat_log("battle: actor image '%s' missing", a->battler);
    }
}

static void draw_party(img_t *v)
{
    for (int i = 0; i < battle_members(); i++) {
        actor_t *a = &A[i];
        actor_sheet(a);
        if (!a->sv)
            continue;
        int m = 1, step = a->sv_pattern % 4;
        if (a->hp <= 0)
            m = 17;
        else if (a->sv_hold > 0)
            m = a->sv_motion;
        else if (B.phase == P_INPUT && B.cur == a->id)
            m = 0;
        else if (a->states[2])
            m = 3;
        else if (a->hp * 4 < a->mhp)
            m = 14;
        if (step == 3)
            step = 1;
        if (a->sv_hold > 0 && m >= 4 && m <= 12 && a->sv_pattern > 2)
            step = 2;
        int w = a->sv->w / 9, h = a->sv->h / 6;
        K.under = mix_int(mix_int(K.under, (unsigned)(uintptr_t)a->sv),
                          (unsigned)(m * 64 + step * 8 + i * 4096));
        K.under = mix_int(K.under, targeted(a->id) ? 1u + (unsigned)(B.frame / 6) % 3 : 0);
        blit_fx(v, a->sv, (m / 6 * 3 + step) * w, m % 6 * h, w, h,
                ACTOR_X(i) - w / 2, ACTOR_FEET - h * 7 / 10,
                targeted(a->id) ? 40 + 60 * ((B.frame / 6) % 3) : 0, 256);
    }
}

/* The scene below the screen tone and the pictures. */
void battle_draw(struct game *g)
{
    img_t *v = g->view;
    BG = g;
    uint32_t *page = game_keep_page();
    unsigned sum = draw_enemies(NULL);
    int kept = page && sum == K.scene_kept;
    if (kept && !keep_check) {
        plat_gpu_copy(v->px, v->w, v->h, page, v->w, 0, 0);
        plat_gpu_copy_wait();
    } else {
        if (B.bb1)
            memcpy(v->px, B.bb1->px, (size_t)v->w * v->h * 4);
        else
            img_fill(v, 0, 0, v->w, v->h, 0x000000FF);
        draw_enemies(v);
    }
    if (kept && keep_check) {
        static unsigned seen, bad;
        keep_report("scene", &seen, &bad, memcmp(v->px, page, (size_t)v->w * v->h * 4));
    } else if (page && !kept && sum == K.scene) {
        plat_gpu_copy(page, v->w, v->h, v->px, v->w, 0, 0);
        plat_gpu_copy_wait();
        K.scene_kept = sum;
    }
    K.scene = K.under = sum;
    draw_party(v);
    anim_draw(g);
}

static void draw_icons(img_t *v, const actor_t *a, int x, int y)
{
    int n = 0;
    for (int s = 2; s < MAX_STATES && g_icons && n < 5; s++) {
        int ic = a->states[s] ? state_row(s)[ST_ICON] : 0;
        if (!ic || (ic / 16 + 1) * 32 > g_icons->h)
            continue;
        img_blit_scaled(v, g_icons, ic % 16 * 32, ic / 16 * 32, 32, 32,
                        x + n++ * 13, y, 12, 12);
    }
}

static void draw_status(img_t *v)
{
    ui_window(v, 90, BUI_WIN_Y, 390, BUI_WIN_H, g_ui_base);
    for (int i = 0; i < battle_members(); i++) {
        const actor_t *a = &A[i];
        int y = brow(i);
        char s[24];
        if (B.phase == P_INPUT && (B.cur == a->id || targeted(a->id)))
            ui_cursor_row(v, 90 + BUI_PAD, y, 390 - BUI_PAD * 2, 13);
        ui_text_fit(v, 102, y + 10, a->name,
                    a->hp <= 0 ? 0xFF5050FF : 0xFFFFFFFF, 84);
        draw_icons(v, a, 190, y);
        for (int k = 0; k < 2; k++) {
            int x = 268 + k * 104, val = k ? a->mp : a->hp, max = k ? a->mmp : a->mhp;
            ui_text(v, x, y + 10, k ? "Mind" : "Body", 0x6580A0FF);
            ui_gauge(v, x + 26, y + 10, 66, 3, val, max, k ? 0x51302BFF : 0x4E3227FF,
                     k ? 0x8D2813FF : 0x8A2712FF);
            snprintf(s, sizeof(s), "%d", val);
            ui_text_right(v, x + 92, y + 8, s, 0xFFFFFFFF);
        }
    }
}

static void draw_title(img_t *v, const char *s)
{
    int w = text_width(s) + 28;
    if (w < 150)
        w = 150;
    game_lit_rect(BG, 240 - w / 2, 2, 241 + w / 2, 21);
    ui_window(v, 240 - w / 2, 2, w, 19, g_ui_base);
    ui_text_center_fit(v, 240, 15, s, 0xFFFFFFFF, w - 12);
}

static void draw_list(img_t *v)
{
    int rows = 9, y0 = 34, h = rows * 14 + 14;
    int row = B.sel / 2;
    if (row < B.scroll)
        B.scroll = row;
    if (row >= B.scroll + rows)
        B.scroll = row - rows + 1;
    game_lit_rect(BG, 62, y0, 62 + 356, y0 + h);
    ui_window(v, 62, y0, 356, h, g_ui_base);
    for (int i = B.scroll * 2; i < B.list_n && i < (B.scroll + rows) * 2; i++) {
        int x = 70 + (i & 1) * 172, y = y0 + 7 + (i / 2 - B.scroll) * 14;
        int skill = B.mode == M_SKILL, id = B.list[i];
        const action_t *a = skill ? &D.skills[id] : &D.items[id];
        int ok = !skill || can_use_skill(B.cur, id);
        char s[16] = "";
        if (skill && a->mp)
            snprintf(s, sizeof(s), "%d", a->mp);
        else if (!skill)
            snprintf(s, sizeof(s), "x%d", BG->items[id]);
        if (i == B.sel)
            ui_cursor_row(v, x, y, 168, 13);
        ui_text_fit(v, x + 6, y + 10, a->name, ok ? 0xFFFFFFFF : 0x808080FF, 132);
        ui_text_right(v, x + 162, y + 10, s, 0x6580A0FF);
    }
}

static void draw_popups(img_t *v)
{
    text_set_size(13);
    int x0 = v->w, y0 = v->h, x1 = 0, y1 = 0;
    for (int i = 0; i < B.popup_n; i++) {
        int w = text_width(B.popups[i].s) / 2 + 4, x = B.popups[i].x, y = B.popups[i].y;
        x0 = x - w < x0 ? x - w : x0;
        x1 = x + w > x1 ? x + w : x1;
        y0 = y - 34 < y0 ? y - 34 : y0;         /* they rise 16 pixels */
        y1 = y + 8 > y1 ? y + 8 : y1;
    }
    if (x1 > x0)
        game_lit_rect(BG, x0, y0, x1, y1);
    for (int i = 0; i < B.popup_n; i++) {
        int t = 80 - B.popups[i].ttl, rise = t < 16 ? t : 16;
        const char *s = B.popups[i].s;
        int x = B.popups[i].x - text_width(s) / 2, y = B.popups[i].y - rise;
        for (int k = 0; k < 4; k++)
            text_draw_line(v, x + (k == 0) - (k == 1), y + (k == 2) - (k == 3), s,
                           0x000000FF);
        text_draw_line(v, x, y, s, B.popups[i].col);
    }
}

/* All that the windows at the bottom show; 0: do not keep them. */
static unsigned panel_sum(struct game *g, int ex_shown)
{
    if (!game_scene_plain(g) || anim_active() || ex_shown)
        return 0;
    for (int i = 0; i < B.popup_n; i++)
        if (B.popups[i].y + 8 > BUI_WIN_Y)
            return 0;
    unsigned h = mix_int(mix_int(K.under, screen_tone_key()), g_ui_base);
    for (int i = 0; i < battle_members(); i++) {
        const actor_t *a = &A[i];
        h = mix_bytes(h, a->name, strlen(a->name) + 1);
        h = mix_int(mix_int(mix_int(h, (unsigned)a->id), (unsigned)a->hp), (unsigned)a->mhp);
        h = mix_int(mix_int(h, (unsigned)a->mp), (unsigned)a->mmp);
        for (int s = 2; s < MAX_STATES; s++)
            if (a->states[s])
                h = mix_int(h, (unsigned)s);
        h = mix_int(h, B.phase == P_INPUT && (B.cur == a->id || targeted(a->id)));
    }
    h = mix_int(h, g_icons != NULL);
    h = mix_int(h, B.phase == P_INPUT);
    if (B.phase == P_INPUT) {
        h = mix_int(mix_int(h, (unsigned)B.mode), (unsigned)B.from);
        h = mix_int(h, (unsigned)(B.mode <= M_CMD ? B.sel : B.from_sel));
        h = mix_int(mix_int(h, (unsigned)B.cmd_sel), (unsigned)B.can_escape);
        for (int i = 0; i < B.cmd_n && B.mode != M_PARTY; i++)
            h = mix_bytes(h, B.cmd[i].name, strlen(B.cmd[i].name) + 1);
    }
    return h ? h : 1;
}

/* Windows and numbers, above the screen tone. */
void battle_draw_ui(struct game *g)
{
    img_t *v = g->view;
    int prev = text_set_size(10);
    g_ui_base = (unsigned)g->window_color;
    draw_popups(v);
    text_set_size(10);
    int ex_shown;
    {                                           /* Galv_ExAgiTurn's picture */
        static img_t *ex;
        static int alpha, tried;
        if (B.ex == 1 && !tried) {
            char path[512];
            snprintf(path, sizeof(path), "%s/img/system/exturn.png", g->game_dir);
            tried = 1;
            if (img_load_png(&ex, path) < 0)
                ex = NULL;
        }
        alpha += B.ex == 1 ? 25 : -25;
        alpha = alpha < 0 ? 0 : alpha > 255 ? 255 : alpha;
        ex_shown = ex && alpha;
        if (ex && alpha)
            game_lit_rect(g, 9, 174, 11 + ex->w * 272 / 624, 176 + ex->h * 272 / 624);
        if (ex && alpha)
            img_blit_scaled_ex(v, ex, 0, 0, ex->w, ex->h, 9, 174, ex->w * 272 / 624,
                               ex->h * 272 / 624, alpha, 0, 0);
    }
    uint32_t *more = game_keep_page();
    unsigned sum = more && !g->msg_active ? panel_sum(g, ex_shown) : 0;
    size_t size = (size_t)v->w * BUI_WIN_H * 4;
    unsigned char *at = v->px + (size_t)v->w * BUI_WIN_Y * 4;
    int kept = sum && sum == K.panel_kept;
    if (more)
        more += v->w * v->h;
    if (kept && !keep_check) {
        game_kept_rect(g, 0, BUI_WIN_Y, v->w, BUI_WIN_Y + BUI_WIN_H);
        memcpy(at, more, size);
    } else if (!g->msg_active) {
        game_lit_rect(g, 0, BUI_WIN_Y, v->w, BUI_WIN_Y + BUI_WIN_H);
        draw_status(v);
        ui_window(v, 0, BUI_WIN_Y, 90, BUI_WIN_H, g_ui_base);
        if (B.phase == P_INPUT) {
            int party = B.mode == M_PARTY, n = party ? 2 : B.cmd_n;
            int sel = B.mode <= M_CMD ? B.sel
                    : B.mode >= M_ENEMY && B.from == M_CMD ? B.from_sel : B.cmd_sel;
            for (int i = 0; i < n; i++) {
                int off = party && i == 1 && !B.can_escape;
                if (i == sel)
                    ui_cursor_row(v, BUI_PAD, brow(i), 90 - BUI_PAD * 2, 13);
                ui_text_center_fit(v, 45, brow(i) + 10,
                                   party ? (i ? "Run!" : "Fight") : B.cmd[i].name,
                                   off ? 0x808080FF : 0xFFFFFFFF, 70);
            }
        }
        if (kept) {
            static unsigned seen, bad;
            keep_report("panel", &seen, &bad, memcmp(at, more, size));
        } else if (sum) {
            memcpy(more, at, size);
            K.panel_kept = sum;
        }
    }
    if (B.phase == P_INPUT && (B.mode == M_SKILL || B.mode == M_ITEM))
        draw_list(v);
    if (B.phase == P_INPUT && B.mode >= M_ENEMY && B.sel < B.list_n) {
        int b = B.list[B.sel];
        draw_title(v, b < 0 ? en(b)->name : ac(b)->name);
    } else if (B.title[0]) {
        draw_title(v, B.title);
    }
    text_set_size(prev);
}

int battle_active(void) { return B.active; }

/* 0 = player input, 1 = turn running, 2 = battle end. */
int battle_phase(void)
{
    return B.phase == P_INPUT ? 0 : B.phase == P_OVER ? 2 : 1;
}

int battle_last_result(void) { return B.result; }
int battle_turn(void) { return B.turn; }

/* Debug: why is a battle not going on? */
void battle_dump(void)
{
    script_battle_dump();
    plat_log("battle: phase %d mode %d wait %d cur %d forced %d reserved %d "
             "event %d msg %d choice %d", B.phase, B.mode, B.wait, B.cur, B.forced,
             B.reserved, script_battle_active(), BG->msg_active, BG->choice_active);
    for (int i = 0; i < B.enemy_n; i++)
        plat_log("battle:  %d %s hp %d hidden %d dead %d", i, B.enemies[i].name,
                 B.enemies[i].hp, B.enemies[i].hidden, B.enemies[i].states[1]);
}

void battle_set_options(int can_escape, int can_lose)
{
    B.can_escape = can_escape;
    B.can_lose = can_lose;
}

/* --- items used from the field menu --------------------------------------- */

static const action_t *field_item(struct game *g, int id)
{
    load_db(g);
    if (load_rules(g) < 0 || id <= 0 || id >= MAX_ACTIONS || !D.items[id].name[0])
        return NULL;
    BG = g;
    const action_t *act = &D.items[id];
    return act->occasion == 0 || act->occasion == 2 ? act : NULL;
}

int battle_field_item_kind(struct game *g, int id)
{
    const action_t *act = field_item(g, id);
    if (!act)
        return ITEM_UNUSABLE;
    if (act->scope == 0)
        return act->common_event ? ITEM_COMMON_EVENT : ITEM_UNUSABLE;
    if (act->scope == 8 || act->scope == 10)
        return ITEM_ALL;
    return act->scope == 7 || act->scope == 9 || act->scope == 11
               ? ITEM_ONE : ITEM_UNUSABLE;
}

int battle_field_item_event(struct game *g, int id)
{
    const action_t *act = field_item(g, id);
    return act ? act->common_event : 0;
}

/* Game_Action.testApply: would the item do anything for this actor? */
static int field_item_helps(const action_t *act, const actor_t *t)
{
    int for_dead = act->scope == 9 || act->scope == 10;
    if (for_dead != (t->hp <= 0))
        return 0;
    if (for_dead || act->grow_value || act->common_event)
        return 1;
    if ((act->type == 3 || act->hp_rate > 0 || act->hp_flat > 0) &&
        t->hp < param_of(t->id, 0))
        return 1;
    if ((act->type == 4 || act->mp_rate > 0 || act->mp_flat > 0) &&
        t->mp < param_of(t->id, 1))
        return 1;
    for (int i = 0; i < act->del_state_n; i++)
        if (t->states[act->del_state[i]])
            return 1;
    for (int i = 0; i < act->add_state_n; i++)
        if (!t->states[act->add_state[i]])
            return 1;
    if (act->learn) {
        for (int i = 0; i < t->skill_n; i++)
            if (t->skills[i] == act->learn)
                return 0;
        return 1;
    }
    return 0;
}

int battle_field_use_item(struct game *g, int id, int member)
{
    const action_t *act = field_item(g, id);
    if (!act || g->items[id] <= 0 || party_n <= 0)
        return 0;
    int used = 0;
    for (int i = 0; i < party_n; i++) {
        if ((member >= 0 && i != member) || !field_item_helps(act, &A[i]))
            continue;
        int hp0 = A[i].hp, mp0 = A[i].mp;
        for (int r = 0; r < act->repeats; r++)
            apply_action(A[0].id, A[i].id, act);
        plat_log("menu: %s used on %s, hp %d->%d mp %d->%d", act->name,
                 A[i].name, hp0, A[i].hp, mp0, A[i].mp);
        used = 1;
    }
    if (used && act->consumable)
        g->items[id]--;
    return used;
}

/* --- skills used from the field menu -------------------------------------- */

const char *battle_skill_name(struct game *g, int id)
{
    load_db(g);
    return id > 0 && id < MAX_ACTIONS ? D.skills[id].name : "";
}

int battle_skill_cost(struct game *g, int id)
{
    load_db(g);
    return id > 0 && id < MAX_ACTIONS ? D.skills[id].mp : 0;
}

int battle_field_skills(struct game *g, int member, int *ids, int max)
{
    int n = 0;
    load_db(g);
    BG = g;
    if (member < 0 || member >= party_n)
        return 0;
    const actor_t *a = &A[member];
    for (int i = 0; i < a->skill_n && n < max; i++) {
        const action_t *k = &D.skills[a->skills[i]];
        if (k->name[0] && fold(a->id, 41, k->stype, T_COUNT) > 0)
            ids[n++] = a->skills[i];
    }
    return n;
}

int battle_field_skill_kind(struct game *g, int member, int id)
{
    load_db(g);
    BG = g;
    if (member < 0 || member >= party_n || id <= 0 || id >= MAX_ACTIONS)
        return ITEM_UNUSABLE;
    const action_t *k = &D.skills[id];
    int b = A[member].id;
    if ((k->occasion != 0 && k->occasion != 2) || A[member].hp <= 0 ||
        A[member].mp < k->mp || restriction(b) == 4 || fold(b, 44, id, T_COUNT) ||
        (k->stype && fold(b, 42, k->stype, T_COUNT)) ||
        (k->wtype && A[member].wtype != k->wtype))
        return ITEM_UNUSABLE;
    if (k->scope == 7 || k->scope == 9)
        return ITEM_ONE;
    if (k->scope == 8 || k->scope == 10 || k->scope == 11)
        return ITEM_ALL;
    return k->common_event ? ITEM_COMMON_EVENT : ITEM_UNUSABLE;
}

int battle_field_use_skill(struct game *g, int member, int id, int target)
{
    int used = 0, kind = battle_field_skill_kind(g, member, id);
    if (kind == ITEM_UNUSABLE)
        return -1;
    const action_t *k = &D.skills[id];
    int user = A[member].id;
    for (int i = 0; i < party_n && kind != ITEM_COMMON_EVENT; i++) {
        if ((target >= 0 && i != target) || (k->scope == 11 && i != member) ||
            !field_item_helps(k, &A[i]))
            continue;
        for (int r = 0; r < k->repeats; r++)
            apply_action(user, A[i].id, k);
        used = 1;
    }
    if (!used && kind != ITEM_COMMON_EVENT)
        return -1;
    gain_mp(user, -k->mp);
    plat_log("menu: %s uses %s", A[member].name, k->name);
    return k->common_event;
}

/* --- for the menu --------------------------------------------------------- */

const img_t *battle_icons(struct game *g)
{
    static int tried;
    if (!g_icons && !tried) {
        char path[512];
        snprintf(path, sizeof(path), "%s/img/system/IconSet.png", g->game_dir);
        if (img_load_png(&g_icons, path) < 0)
            g_icons = NULL;
        tried = 1;
    }
    return g_icons;
}

int battle_actor_trait(struct game *g, int actor, int code, int data)
{
    load_db(g);
    BG = g;
    return actor_ptr(g, actor) ? (int)fold(actor, code, data, T_COUNT) : 0;
}

int battle_party_trait(struct game *g, int i, int code, int data)
{
    load_db(g);
    BG = g;
    return i >= 0 && i < party_n ? (int)fold(A[i].id, code, data, T_COUNT) : 0;
}

int battle_party_state_icon(struct game *g, int i, int state)
{
    load_db(g);
    if (i < 0 || i >= party_n || state >= MAX_STATES || !A[i].states[state])
        return 0;
    return state_row(state)[ST_ICON];
}

double battle_party_state_rate(struct game *g, int i, int state)
{
    load_db(g);
    BG = g;
    return i >= 0 && i < party_n ? fold(A[i].id, 13, state, T_PRODUCT) : 1;
}

void battle_party_hunger(struct game *g, int i, int *left, int *span)
{
    if (i < 0 || i >= party_n)
        return;
    int next = exp_for_level(g, A[i].class_id, A[i].level + 1);
    *left = next - A[i].exp;
    *span = next - exp_for_level(g, A[i].class_id, A[i].level);
}

/* Test hook damage.txt: the damage of attacks and skills without the random part,
 * for every troop; work/damage.js writes the same list in the original game. */
void battle_damage_test(struct game *g)
{
    FILE *f = fopen("damage_out.bin", "wb");
    dmg_test = 1;
    for (int t = 1; t < 400; t++) {
        for (int h = 1; h <= 5; h++) {
            battle_evd_reset(g, (int[]){h}, 1);
            plat_log_off = 1;
            int ok = battle_start(g, t);
            plat_log_off = 0;
            if (ok < 0)
                break;
            for (int m = 1; m <= B.enemy_n; m++)
                for (int c = 0; c < 2; c++) {
                    int r[5] = {t, h << 16 | m, attack_skill(h), c,
                                damage_value(h, -m, &D.skills[attack_skill(h)], c)};
                    fwrite(r, sizeof(r), 1, f);
                }
            for (int s = 1; s < MAX_ACTIONS; s++) {
                const action_t *a = &D.skills[s];
                if (!a->type)
                    continue;
                if (h == 1) {
                    int r[5] = {t, h << 16 | 1, s, 0, damage_value(h, -1, a, 0)};
                    fwrite(r, sizeof(r), 1, f);
                }
                for (int m = 1; m <= B.enemy_n; m++)
                    if ((s + t + m) % 8 == h) {
                        int r[5] = {t, -(h << 16 | m), s, 0, damage_value(-m, h, a, 0)};
                        fwrite(r, sizeof(r), 1, f);
                    }
            }
            battle_abort();
        }
    }
    dmg_test = 0;
    fclose(f);
    plat_log("damage: end");
}

#include "statustest.inc"
#include "aitest.inc"
#include "fighttest.inc"
