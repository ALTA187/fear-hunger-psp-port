/* Test hook evdiff.txt = "first last": runs every event page of those maps
 * (map 0: the common events) from made-up states, without waiting, drawing or
 * fighting, and writes hashes of what it did.  work/evdiff.js does the same in
 * the original game; the results must be equal.
 * evdetail.txt = "map event page variant" per line writes the steps as text. */

static uint32_t evd_seed, evd_h;
static int evd_steps, evd_stop;
static FILE *evd_txt;
#define EVD_VARIANTS 4
#define EVD_LIMIT 1500

static int evd_rand(void)
{
    evd_seed = evd_seed * 1103515245u + 12345u;
    return (int)(evd_seed >> 16 & 0x7FFF);
}

static void evd_int(int v)
{
    evd_h = (evd_h ^ (uint32_t)v) * 16777619u;
    evd_h ^= evd_h >> 15;
}

static uint32_t evd_str(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++)
        h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

static void evd_step(int code, int a, int b, int c, int d)
{
    evd_int(code); evd_int(a); evd_int(b); evd_int(c); evd_int(d);
    if (evd_txt)
        fprintf(evd_txt, "%d %d %d %d %d\n", code, a, b, c, d);
    if (++evd_steps >= EVD_LIMIT)
        evd_stop = 1;
}

static int evd_num(const evb_cmd *c, int i)
{
    return i < c->n && (param_w(c, i) & 3) == 0 ? pi(c, i) : 0;
}

static int evd_pick(int n)
{
    return evd_variant == 0 ? 0 : evd_variant == 1 ? n - 1 : evd_rand() % n;
}

/* 1: done here; 0: run() does it. */
static int evd_cmd(const evb_cmd *c, int ind)
{
    game *g = G;
    if (evd_stop) {
        S.active = 0;
        return 1;
    }
    switch (c->code) {
    case 0: case 118: case 251: case 412: case 604: case 281: case 401:
    case 402: case 403: case 404: case 405: case 408: case 411: case 108:
    case 505: case 605: case 601: case 602: case 603: case 112: case 113:
    case 413:
        return 0;
    case 655:
        return 1;
    case 111:
        evd_step(111, evd_num(c, 0), evd_num(c, 1), eval_condition(c), 0);
        return 0;
    case 101: {
        uint32_t h = 0;
        int n = 0;
        const evb_cmd *t;
        while ((t = cmd_at(&S.cur, S.index)) && t->code == 401) {
            h = h * 31 + evd_str(ps(t, 0));
            S.index++;
            n++;
        }
        evd_step(101, n, (int)h, pi(c, 2), pi(c, 3));
        return 1;
    }
    case 102: {
        do_choice(c);
        if (S.wait != W_CHOICE)
            return 1;
        int off = 0, n = g->choice_count, ok[MV_MAX_CHOICES], k = 0;
        for (int i = 0; i < n; i++) {
            off = off * 2 + (g->choice_off[i] != 0);
            if (!g->choice_off[i])
                ok[k++] = i;
        }
        int sel = k ? ok[evd_pick(k)] : 0;
        evd_step(102, n, off, sel, S.choice_cancel);
        g->choice_active = 0;
        S.wait = W_NONE;
        take_choice(sel);
        return 1;
    }
    case 103:
        evd_step(103, pi(c, 0), pi(c, 1), 0, 0);
        return 1;
    case 104: {
        int ids[MV_MAX_CHOICES], n = game_item_choices(g, pi(c, 1), ids);
        g->choice_active = 0;
        g->variables[pi(c, 0)] = n > 0 ? ids[0] : 0;
        evd_step(104, pi(c, 0), pi(c, 1), n, n > 0 ? ids[0] : 0);
        return 1;
    }
    case 129:
        evd_step(129, pi(c, 0), pi(c, 1), pi(c, 2), 0);
        battle_party_change(g, pi(c, 0), pi(c, 1) == 0);
        return 1;
    case 201: {
        int map = pi(c, 1), x = pi(c, 2), y = pi(c, 3);
        if (pi(c, 0) == 1) {
            map = var(map);
            x = var(x);
            y = var(y);
        }
        evd_step(201, map, x, y, pi(c, 4));
        g->map_id = map;
        g->px = x * MV_TILE;
        g->py = y * MV_TILE;
        if (pi(c, 4))
            g->dir = pi(c, 4);
        find_self();
        return 1;
    }
    case 301: {
        int how = pi(c, 0);
        int troop = how == 0 ? pi(c, 1) : how == 1 ? var(pi(c, 1)) : 0;
        evd_step(301, troop, pi(c, 2), pi(c, 3), 0);
        S.branch[ind & 63] = (unsigned char)(evd_variant < 2 ? 1 : evd_variant);
        return 1;
    }
    case 353: case 354:
        evd_step(c->code, 0, 0, 0, 0);
        S.active = 0;
        return 1;
    case 355: case 356: {
        const char *s = ps(c, 0);
        evd_step(c->code, (int)evd_str(s), 0, 0, 0);
        if (c->code == 356 && (!strncmp(s, "choice_text", 11) ||
                               !strncmp(s, "disable_choice", 14)))
            plugin_command(s);
        return 1;
    }
    case 115: case 117: case 119: case 121: case 122: case 123:
    case 125: case 126: case 127: case 128: case 203: case 214: case 311:
    case 312: case 313: case 314: case 315: case 316: case 317: case 318:
    case 319: case 320: case 324:
        evd_step(c->code, evd_num(c, 0), evd_num(c, 1), evd_num(c, 2), evd_num(c, 3));
        return 0;
    }
    evd_step(c->code, evd_num(c, 0), evd_num(c, 1), evd_num(c, 2), evd_num(c, 3));
    return 1;
}

static mv_event evd_events[MV_MAX_EVENTS];

static void evd_run(game *g, FILE *out, int map, int ev, int page, int variant)
{
    static const int PARTY[EVD_VARIANTS][5] = {
        {1, 1}, {2, 1, 3}, {2, 3, 6}, {3, 4, 5, 2}};
    evb_t *e = map ? g->map.evb : g->ce;
    int id = map ? evd_events[ev].id : ev, list;
    uint32_t r[10];
    evd_variant = variant;
    evd_seed = (uint32_t)map * 1000003u + (uint32_t)id * 1009u +
               (uint32_t)page * 31u + (uint32_t)variant;
    g->switches[0] = g->variables[0] = 0;
    for (int i = 1; i < 3601; i++)
        g->switches[i] = variant == 0 ? 0 : variant == 2 ? evd_rand() & 1
                                                         : (evd_rand() & 3) == 0;
    /* "Filter Effects" belongs to the options menu (off by default) and is not part
     * of a test state in the original either. */
    g->switches[3520] = 0;
    for (int i = 1; i < 451; i++)
        g->variables[i] = variant ? evd_rand() % 10 : 0;
    for (int i = 1; i < 221; i++)
        g->items[i] = variant && evd_rand() % 3 == 0 ? 1 + evd_rand() % 3 : 0;
    for (int i = 1; i < 51; i++)
        g->weapons[i] = variant && evd_rand() % 4 == 0;
    for (int i = 1; i < 61; i++)
        g->armors[i] = variant && evd_rand() % 4 == 0;
    g->gold = 0;
    g->selfsw_n = 0;
    memset(g->self_sw, 0, sizeof(g->self_sw));
    g->map_id = map ? map : 3;
    int bits = variant ? evd_rand() & 15 : 0;
    if (map) {
        memcpy(g->map.events, evd_events, sizeof(evd_events));
        for (int k = 0; k < 4; k++)
            if (bits >> k & 1)
                game_set_self_switch(g, map, id, k, 1);
    }
    g->px = (map ? evd_events[ev].x : 5) * MV_TILE;
    g->py = (map ? evd_events[ev].y + 1 : 5) * MV_TILE;
    g->dir = 8;
    battle_evd_reset(g, PARTY[variant] + 1, PARTY[variant][0]);
    memset(choice_text, 0, sizeof(choice_text));
    memset(choice_dis, 0, sizeof(choice_dis));
    g->msg_active = g->choice_active = 0;

    evd_h = 2166136261u;
    evd_steps = evd_stop = 0;
    cur_ctx = ctxs;
    list = map ? mv_page_list(&g->map, &g->map.events[ev], page)
               : (int)g->ce->events[ev][4];
    start_ctx(&ctxs[0], e, list, map ? ev : -1);
    S.page = page;
    if (map)        /* the page this state would show */
        evd_step(999, mv_page_pick(&g->map, &g->map.events[ev], g->switches,
                                   g->variables, g->self_sw, g->items,
                                   battle_in_party), 0, 0, 0);
    for (int guard = 0; S.active && guard < 100000; guard++) {
        S.wait = W_NONE;
        run();
    }
    S.active = 0;
    r[0] = (uint32_t)map << 16 | (uint32_t)id;
    r[1] = (uint32_t)page << 16 | (uint32_t)variant;
    r[2] = (uint32_t)evd_steps;
    r[3] = evd_h;
    evd_h = 2166136261u;
    for (int i = 1; i < 3601; i++) {
        evd_int(g->switches[i] != 0);
        if (evd_txt && g->switches[i])
            fprintf(evd_txt, "S%d ", i);
    }
    r[4] = evd_h;
    evd_h = 2166136261u;
    for (int i = 1; i < 451; i++) {
        evd_int(g->variables[i]);
        if (evd_txt && g->variables[i])
            fprintf(evd_txt, "V%d=%d ", i, g->variables[i]);
    }
    r[5] = evd_h;
    r[6] = 0;
    for (int k = 0; k < g->selfsw_n; k++)
        for (int b = 0; b < 4; b++)
            if (g->selfsw[k].bits >> b & 1) {
                evd_h = 2166136261u;
                evd_int(g->selfsw[k].map_id);
                evd_int(g->selfsw[k].ev_id);
                evd_int(b);
                r[6] += evd_h;
                if (evd_txt)
                    fprintf(evd_txt, "F%d,%d,%d ", g->selfsw[k].map_id,
                            g->selfsw[k].ev_id, b);
            }
    evd_h = 2166136261u;
    for (int k = 0; k < 3; k++) {
        const int *b = k == 0 ? g->items : k == 1 ? g->weapons : g->armors;
        for (int i = 1; i < (k == 0 ? 221 : k == 1 ? 51 : 61); i++) {
            evd_int(b[i]);
            if (evd_txt && b[i])
                fprintf(evd_txt, "%c%d=%d ", "IWA"[k], i, b[i]);
        }
    }
    evd_int(g->gold);
    r[7] = evd_h;
    evd_h = 2166136261u;
    evd_int(battle_party_count());
    for (int i = 0; i < battle_party_count(); i++)
        evd_int(battle_party_actor_id(i));
    for (int i = 1; i < 41; i++) {
        int v[16];
        const char *name = "", *nick = "";
        int n = battle_evd_actor(g, i, v, &name, &nick);
        for (int k = 0; k < n; k++)
            evd_int(v[k]);
        evd_int((int)evd_str(name));
        evd_int((int)evd_str(nick));
        if (evd_txt) {
            fprintf(evd_txt, "\nactor %d %s/%s", i, name, nick);
            for (int k = 0; k < n; k++)
                fprintf(evd_txt, " %d", v[k]);
        }
    }
    r[8] = evd_h;
    evd_h = 2166136261u;
    evd_int(g->px / MV_TILE);
    evd_int(g->py / MV_TILE);
    evd_int(g->dir);
    for (int i = 0; map && i < g->map.event_count; i++) {
        const mv_event *q = &g->map.events[i];
        evd_int(q->x);
        evd_int(q->y);
        if (evd_txt && (q->x != evd_events[i].x || q->y != evd_events[i].y))
            fprintf(evd_txt, "\nmoved %d to %d,%d", q->id, q->x, q->y);
    }
    r[9] = evd_h;
    if (evd_txt)
        fprintf(evd_txt, "\nplayer %d,%d %d\n", g->px / MV_TILE, g->py / MV_TILE,
                g->dir);
    else
        fwrite(r, sizeof(r), 1, out);
}

static int evd_load(game *g, int map)
{
    char path[64];
    snprintf(path, sizeof(path), "data/Map%03d.json", map);
    FILE *t = fopen(path, "rb");
    if (!t)
        return -1;
    fclose(t);
    script_stop();
    memset(g->switches, 0, sizeof(g->switches));
    memset(g->variables, 0, sizeof(g->variables));
    memset(g->items, 0, sizeof(g->items));
    g->selfsw_n = 0;
    battle_evd_reset(g, (int[]){1}, 1);
    game_change_map(g, map, 1, 1, 2);
    memcpy(evd_events, g->map.events, sizeof(evd_events));
    return 0;
}

void script_evdiff(struct game *g)
{
    int first = 0, last = 0, runs = 0;
    FILE *f = fopen("evdiff.txt", "rb");
    if (!f || fscanf(f, "%d %d", &first, &last) != 2)
        return;
    fclose(f);
    FILE *d = fopen("evdetail.txt", "rb");
    evd_on = 1;
    if (d) {
        int map, ev, page, v, at = -1;
        evd_txt = fopen("evdetail_out.txt", "wb");
        while (fscanf(d, "%d %d %d %d", &map, &ev, &page, &v) == 4) {
            if (map && map != at) {
                evd_load(g, map);
                at = map;
            }
            int i = ev;
            for (int k = 0; map && k < g->map.event_count; k++)
                if (evd_events[k].id == ev)
                    i = k;
            fprintf(evd_txt, "=== %d %d %d %d\n", map, ev, page, v);
            evd_run(g, NULL, map, i, page, v);
        }
        fclose(d);
        fclose(evd_txt);
        evd_txt = NULL;
    } else {
        FILE *out = fopen("evdiff.bin", "wb");
        for (int map = first; map <= last; map++) {
            if (map && evd_load(g, map) < 0)
                continue;
            int was = runs, n = map ? g->map.event_count : g->ce->nevents;
            plat_log_off = 1;
            for (int ev = map ? 0 : 1; ev < n; ev++)
                for (int p = 0; p < (map ? evd_events[ev].page_count : 1); p++)
                    for (int v = 0; v < EVD_VARIANTS; v++, runs++)
                        evd_run(g, out, map, ev, p, v);
            plat_log_off = 0;
            plat_log("evdiff: map %d, %d runs", map, runs - was);
        }
        fclose(out);
    }
    evd_on = 0;
    plat_log("evdiff: end, %d runs", runs);
}
