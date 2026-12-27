/* Test hook ai.txt: which action enemies choose, whom actions hit and who moves
 * first, with fixed draws.  work/ai.js writes the same lists in the original. */
static const short AI_SW[7] = {17, 69, 3239, 2091, 3241, 0, 0};
static const short AI_ST[8] = {0, 27, 6, 7, 10, 8, 9, 59};

static void ai_reset(void)
{
    for (int i = 0; i < battle_members(); i++)
        status_put(A[i].id, 0);
    for (int i = 0; i < B.enemy_n; i++)
        status_put(-i - 1, 0);
}

static void ai_choices(FILE *f, int t)
{
    static const short TURN[4] = {0, 1, 2, 5};
    for (int m = 1; m <= B.enemy_n; m++)
        for (int cfg = 0; cfg < 4 * 3 * 8; cfg++) {
            int turn = TURN[cfg % 4], sw = cfg / 4 % 3, st = AI_ST[cfg / 12];
            B.turn = turn;
            for (int i = 0; i < 5; i++)
                BG->switches[AI_SW[i]] = sw == 1 || (sw == 2 && (i & 1));
            status_put(-m, st);
            for (int k = 0; k < 8; k++) {
                draw_eff = (k * 2 + 1) / 16.0;
                enemy_choose(-m);
                int r[6] = {t, m, cfg, k, en(-m)->c.kind ? en(-m)->c.id : 0, 0};
                fwrite(r, sizeof(r), 1, f);
            }
        }
    for (int i = 0; i < 5; i++)
        BG->switches[AI_SW[i]] = 0;
}

static void ai_targets(FILE *f, int t)
{
    for (int s = 1; s < MAX_ACTIONS; s++) {
        const action_t *a = &D.skills[s];
        if ((s + t) % 7 || !a->name[0])
            continue;
        for (int side = 0; side < 2; side++) {
            int cfg = (s * 3 + t + side * 5) % 32, id = s;
            int want = (s + t * 3 + side) % 6 - 1, forced = cfg >> 4;
            int user = side ? -(1 + s % B.enemy_n) : A[s % battle_members()].id;
            ai_reset();
            draw_eff = 0;
            if (cfg & 1) {
                add_state(-(1 + (s / 2) % B.enemy_n), 1);
                add_state(-(1 + (s / 3) % B.enemy_n), 1);
                gain_hp(A[(s / 2) % battle_members()].id, -99999);
            }
            if (cfg & 2) {
                add_state(-(1 + (s / 5) % B.enemy_n), 100);
                add_state(A[(s / 5) % battle_members()].id, 100);
            }
            if ((cfg & 12) == 12)
                add_state(user, 7 + s % 3);
            if (!alive(user))
                continue;
            if (restriction(user) && !forced)
                id = attack_skill(user);
            action_t once = D.skills[id];           /* the original keeps repeats elsewhere */
            once.repeats = 1;
            a = &once;
            int foe = !side, on = a->scope >= 7 ? !foe : foe, w = 0;
            int l[MAX_ENEMIES], n = members(on, l);
            if (want >= 0)
                w = on ? -want - 1 : l[want < n ? want : 0];
            for (int k = 0; k < 4; k++) {
                int out[MAX_TARGETS], r[16] = {t, user, id, cfg, want, k};
                r[6] = can_use_skill(user, id);
                draw_eff = (k * 2 + 1) / 8.0;
                if (r[6] || forced) {
                    n = make_targets(user, a, w, out, forced);
                    for (int i = 0; i < n && i < 8; i++)
                        r[8 + i] = out[i];
                    r[7] = n;
                }
                fwrite(r, sizeof(r), 1, f);
            }
        }
    }
}

/* The order of a turn: everybody uses some skill, some are faster or slower, and
 * the first to act changes the agility of another one. */
static void ai_order(FILE *f, int t)
{
    for (int cfg = 0; cfg < 12; cfg++) {
        int l[2 * MAX_ENEMIES], n = members(0, l), r[20] = {t, cfg}, k = 2;
        n += members(1, l + n);
        ai_reset();
        for (int i = 0; i < n; i++)
            *choice_of(l[i]) = (choice_t){1, 1 + (i * 37 + cfg * 11 + t) % 120, 0};
        if (cfg & 1)
            add_state(l[(cfg + t) % n], 18);
        B.ex = 0;
        B.turn = 1;
        start_turn();
        while (B.order_i < B.order_n && k < 20) {
            sort_order();
            int b = B.order[B.order_i++];
            r[k++] = b;
            *choice_of(b) = (choice_t){0, 0, 0};
            if (k == 3 && (cfg & 2))
                add_state(l[n - 1 - cfg % n], 18);
        }
        fwrite(r, sizeof(r), 1, f);
    }
}

void battle_ai_test(struct game *g)
{
    FILE *f = fopen("ai_a.bin", "wb"), *q = fopen("ai_b.bin", "wb");
    FILE *o = fopen("ai_c.bin", "wb");
    draw_fixed = dmg_test = 1;
    plat_log_off = 1;
    for (int t = 1; t < 400; t++) {
        battle_evd_reset(g, (int[]){1, 3, 4, 5}, 4);
        if (battle_start(g, t) < 0)
            continue;
        ai_choices(f, t);
        ai_targets(q, t);
        ai_order(o, t);
        battle_abort();
    }
    plat_log_off = 0;
    draw_fixed = dmg_test = 0;
    fclose(f);
    fclose(q);
    fclose(o);
    plat_log("ai: end");
}
