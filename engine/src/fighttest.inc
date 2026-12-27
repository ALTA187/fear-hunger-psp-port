/* Test hook fight.txt: whole fights with fixed draws and fixed answers, their events
 * included.  Every action and the state before every turn go to fight.bin;
 * work/fight.js writes the same list in the original game. */
static int fight_done;

static void fight_put(int kind, int a, int b, int c, int d, int e, int f, int g)
{
    int r[8] = {kind, a, b, c, d, e, f, g};
    if (fight_log)
        fwrite(r, sizeof(r), 1, fight_log);
}

static void fight_action(int user, int id, const action_t *act)
{
    int step = act->repeats > 0 ? act->repeats : 1, n = B.target_n / step;
    fight_put(2, user, id, n, n > 0 ? B.targets[0] : 0, n > 1 ? B.targets[step] : 0,
              n > 2 ? B.targets[2 * step] : 0, B.turn);
}

static int fight_states(int b)
{
    unsigned h = 7;
    if (dead(b))
        return 1;
    for (int s = 2; s < MAX_STATES; s++)
        if (states_of(b)[s])
            h = h * 31 + (unsigned)(s * 100 +
                (state_row(s)[ST_AUTO] ? turns_of(b)[s] & 255 : 0));
    return (int)(h & 0x3FFFFFFF);
}

static void fight_snapshot(void)
{
    unsigned sw = 7, va = 7;
    for (int i = 1; i < 4000 && i < MV_SWITCHES; i++)
        if (BG->switches[i])
            sw = sw * 31 + (unsigned)i;
    for (int i = 1; i < 1000 && i < MV_VARIABLES; i++)
        if (BG->variables[i])
            va = va * 31 + (unsigned)(i * 1000 + BG->variables[i]);
    fight_put(3, B.turn, B.ex == 1, (int)(sw & 0x3FFFFFFF), (int)(va & 0x3FFFFFFF),
              party_n, 0, 0);
    for (int i = 0; i < battle_members(); i++)
        fight_put(1, A[i].id, A[i].hp, A[i].mp, fight_states(A[i].id), 0, 0, 0);
    for (int i = 0; i < B.enemy_n; i++)
        fight_put(1, -i - 1, B.enemies[i].hp, B.enemies[i].mp, fight_states(-i - 1),
                  B.enemies[i].hidden != 0, B.enemies[i].id, 0);
}

/* The page of the aimed command also runs once in turn 1, whatever it asks for. */
static int fight_aimed(int page)
{
    if (page != aim_page || B.turn != 1 ||
        (B.troop->pages[page][11] && B.phase != P_TURNEND))
        return 0;
    aim_page = -1;
    return 1;
}

static void fight_one(struct game *g, int t, int v, int page, int nth, int first)
{
    int key = page < 0 ? v : 1000 + page * 1000 + nth * 10 + v, most = page < 0 ? 5 : 3;
    static const double R[6] = {0.3, 0.7, 0.9, 0.05, 0.3, 0.7};
    static const int H[4] = {1, 3, 4, 5};
    int ids[2] = {H[(t + v) & 3], H[(t + v + 1) & 3]};
    if (first > 0) {                            /* the action is that hero's */
        ids[0] = first;
        if (ids[1] == first)
            ids[1] = H[(t + v + 2) & 3];
    }
    battle_evd_reset(g, ids, 1 + (v & 1));
    memset(g->switches, 0, sizeof(g->switches));
    memset(g->variables, 0, sizeof(g->variables));
    memset(g->items, 0, sizeof(g->items));
    memset(g->weapons, 0, sizeof(g->weapons));
    memset(g->armors, 0, sizeof(g->armors));
    draw_hit = draw_eva = draw_cri = draw_eff = R[v];
    script_fixed = R[v];
    script_pick = v;
    if (battle_start(g, t) < 0)
        return;
    for (int i = 0; i < party_n; i++)
        status_put(A[i].id, 0);
    aim_page = page;
    script_aim = page < 0 ? NULL
               : script_find(B.troop, B.troop->pages[page][18], 339, nth);
    draw_eff = R[v];
    int turns = 0, tick = 0;
    if (v >= 4)
        for (int i = 0; i < B.troop->npages; i++) {
            const int32_t *p = B.troop->pages[i];
            if (p[6] && p[12] != 2 && (i & 1) == (v & 1))
                g->switches[p[7]] = 1;
        }
    fight_put(9, t, key, ids[0], party_n, B.enemy_n, 0, 0);
    for (; tick < (page < 0 ? 1500 : 700) && B.active; tick++) {
        B.wait = 0;
        if (g->gameover_active || g->title_active)
            break;
        if (B.phase == P_OVER) {
            fight_snapshot();
            fight_put(4, B.result, 0, 0, 0, 0, 0, 0);
            fight_done = 1;
            break;
        }
        if (B.phase == P_INPUT) {
            for (int i = 0; i < battle_members(); i++)
                if (can_input(A[i].id))
                    *choice_of(A[i].id) = (choice_t){1, page >= 0 && !turns ? 2 : 1, -((turns * 3 + v) % B.enemy_n) - 1};
            start_turn();
        }
        if (B.phase == P_TURN && B.order_i == 0 && fight_new) {
            fight_new = 0;
            if (++turns > most) {
                fight_put(4, 7, 0, 0, 0, 0, 0, 0);
                fight_done = 1;
                break;
            }
        }
        battle_update(g, 0);
    }
    if (!fight_done)
        fight_put(4, tick >= 700 ? 8 : 9, 0, 0, 0, 0, 0, 0);
    fight_done = 0;
    script_aim = NULL;
    aim_page = -1;
    battle_abort();
    g->gameover_active = g->title_active = g->msg_active = g->choice_active = 0;
}

void battle_fight_test(struct game *g)
{
    int a = 1, b = 399, paths = 0;
    FILE *h = fopen("fight.txt", "r");
    if (h) {
        if (fscanf(h, "%d %d %d", &a, &b, &paths) < 2)
            a = 1, b = 399;
        fclose(h);
    }
    fight_log = fopen("fight.bin", "wb");
    draw_fixed = 1;
    plat_log_off = 1;
    for (int t = a; t <= b; t++)
        if (!paths) {
            for (int v = 0; v < 6; v++)
                fight_one(g, t, v, -1, 0, 0);
        } else if (battle_start(g, t) >= 0) {   /* every forced action, three ways */
            int left[32] = {0}, who[32][64] = {{0}};
            const void *c;
            for (int p = 0; p < B.troop->npages && p < 32; p++)
                while (left[p] < 64 && (c = script_find(B.troop,
                                 B.troop->pages[p][18], 339, left[p])) != NULL) {
                    const evb_cmd *q = c;
                    if (evb_int(B.troop->words[q->p]) == 1)
                        who[p][left[p]] = evb_int(B.troop->words[q->p + 1]);
                    left[p]++;
                }
            battle_abort();
            for (int p = 0; p < 32; p++)
                for (int k = 0; k < left[p] * 3; k++)
                    fight_one(g, t, k % 3, p, k / 3, who[p][k / 3]);
        }
    plat_log_off = 0;
    draw_fixed = 0;
    script_fixed = -1;
    fclose(fight_log);
    fight_log = NULL;
    plat_log("fight: end");
}
