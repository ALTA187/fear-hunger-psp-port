/* Test hook status.txt: hit, evasion and critical rates, what each skill and item
 * does to HP and states, and how long states last.  work/status.js writes the
 * same lists in the original game. */
static void status_out(FILE *f, int b)
{
    int r[8] = {*hp_of(b), *mp_of(b)}, n = 2;
    if (dead(b)) {
        r[n++] = 1 << 16;
    } else {
        for (int s = 2; s < MAX_STATES && n < 8; s++)
            if (states_of(b)[s])
                r[n++] = s << 16 | (state_row(s)[ST_AUTO] ? turns_of(b)[s] & 255 : 0);
    }
    fwrite(r, sizeof(r), 1, f);
}

static void status_put(int b, int s)
{
    memset(states_of(b), 0, sizeof(int) * MAX_STATES);
    memset(turns_of(b), 0, sizeof(int) * MAX_STATES);
    *hp_of(b) = param_of(b, 0);
    *mp_of(b) = param_of(b, 1);
    draw_eff = 0;
    if (s)
        add_state(b, s);
}

/* One skill or item: the rates, then the outcome for six fixed draws. */
static void status_case(FILE *f, int t, int m, int side, int key, int user, int tg,
                        const action_t *a, int su, int st)
{
    static const double R6[6] = {0, 0.1, 0.35, 0.6, 0.85, 0};
    double hit, eva, cri;
    B.user = user;
    status_put(user, su);
    if (tg != user)
        status_put(tg, st);
    action_rates(user, tg, a, &hit, &eva, &cri);
    int r[8] = {t, m << 8 | side, key, su, st, (int)floor(hit * 10000 + 0.5),
                (int)floor(eva * 10000 + 0.5), (int)floor(cri * 10000 + 0.5)};
    fwrite(r, sizeof(r), 1, f);
    for (int k = 0; k < 6; k++) {
        status_put(user, su);
        if (tg != user)
            status_put(tg, st);
        *hp_of(user) = (*hp_of(user) + 1) / 2;
        draw_hit = 0;
        draw_eva = 0.99999;
        draw_cri = k == 5 ? 0 : 0.99999;
        draw_eff = R6[k];
        apply_action(user, tg, a);
        status_out(f, tg);
        status_out(f, user);
    }
}

void battle_status_test(struct game *g)
{
    static char seen[1024];
    short list[MAX_STATES];
    int n = 0;
    FILE *f = fopen("status_a.bin", "wb"), *q = fopen("status_b.bin", "wb");
    draw_fixed = dmg_test = 1;
    for (int t = 1; t < 400; t++) {
        int h = 1 + t % 5;
        plat_log_off = 1;
        battle_evd_reset(g, (int[]){h}, 1);
        int ok = battle_start(g, t);
        if (ok >= 0 && !n)
            for (int s = 2; s < R.n[K_STATE] && s < MAX_STATES; s++)
                if (state_row(s)[ST_MAX])
                    list[n++] = (short)s;
        B.phase = P_ACTION;
        for (int m = 1; ok >= 0 && m <= B.enemy_n; m++) {
            int e = B.enemies[m - 1].id;
            if (e >= 1024 || seen[e])
                continue;
            seen[e] = 1;
            for (int i = 1; i < 2 * MAX_ACTIONS; i++) {
                int item = i >= MAX_ACTIONS, id = item ? i - MAX_ACTIONS : i;
                const action_t *a = item ? &D.items[id] : &D.skills[id];
                int key = item ? 10000 + id : id;
                if ((key + e) % 6 || (!a->type && !a->add_state_n && !a->del_state_n) ||
                    a->scope == 9 || a->scope == 10)
                    continue;
                for (int side = 0; side < (item ? 1 : 2); side++) {
                    int user = side ? -m : h, tg = a->scope >= 7 ? user : side ? h : -m;
                    int it = (key * 7 + e * 3 + side) % (n + n / 2);
                    int iu = (key * 5 + e + side) % (2 * n);
                    status_case(f, t, m, side, key, user, tg, a,
                                iu < n ? list[iu] : 0, it < n ? list[it] : 0);
                }
            }
        }
        if (ok >= 0)
            battle_abort();
        plat_log_off = 0;
    }
    plat_log_off = 1;
    for (int i = 0; i < n; i++)
        for (int mode = 0; mode < 4; mode++) {
            int b = mode & 1 ? -1 : 1;
            battle_evd_reset(g, (int[]){1}, 1);
            if (battle_start(g, 9) < 0)
                break;
            B.troop->npages = 0;
            status_put(-1, 0);
            status_put(1, 0);
            draw_eff = mode & 2 ? 0.99 : 0;
            add_state(b, list[i]);
            for (int k = 0; k < 10; k++) {
                int l[2 * MAX_ENEMIES], c = members(0, l);
                c += members(1, l + c);
                start_input();
                for (int j = 0; j < c; j++)
                    *choice_of(l[j]) = can_move(l[j]) ? (choice_t){1, 9, 0}
                                                      : (choice_t){0, 0, 0};
                if (B.phase == P_INPUT)
                    start_turn();
                for (int j = 0; j < 400 && (B.phase == P_TURN || B.phase == P_ACTION); j++)
                    if (B.phase == P_TURN)
                        turn_step();
                    else
                        action_step();
                int r[8] = {list[i], mode, k, B.turn, B.ex == 1, 0, 0, 0};
                fwrite(r, sizeof(r), 1, q);
                status_out(q, b);
            }
            battle_abort();
        }
    plat_log_off = 0;
    draw_fixed = dmg_test = 0;
    fclose(f);
    fclose(q);
    plat_log("status: end");
}
