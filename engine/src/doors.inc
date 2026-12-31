/* Test hook doors.txt = "first last go" with the cases of work/doorcases.py in
 * doorlist.txt: the hero walks into every door from all four sides, all background
 * events running.  Writes doors_out.txt; work/doors.js does it in the original. */
static void door_set(game *g, const mv_event *plr, const int *c, int ev, int dir)
{
    static const int DX[] = {0, -1, 1, 0}, DY[] = {1, 0, 0, -1};  /* 2 4 6 8 */
    int k = dir / 2 - 1;
    script_stop();
    battle_abort();
    evd_restore(g, plr);
    memset(g->switches, 0, sizeof(g->switches));
    memset(g->variables, 0, sizeof(g->variables));
    memset(g->items, 0, sizeof(g->items));
    memset(g->self_sw, 0, sizeof(g->self_sw));
    g->selfsw_n = 0;
    g->switches[79] = 1;
    g->switches[c[3]] = g->switches[c[4]] = 1;
    g->switches[0] = 0;
    g->variables[c[5]] = c[6];
    g->variables[0] = 0;
    if (c[7])
        game_set_self_switch(g, c[0], c[1], c[7] - 1, 1);
    if (c[8])
        g->items[c[8]] = 1;
    battle_evd_reset(g, (int[]){c[9] ? c[9] : 1}, 1);
    g->px = (evd_events[ev].x - DX[k]) * MV_TILE;
    g->py = (evd_events[ev].y - DY[k]) * MV_TILE;
    g->dir = dir;
    g->moving = g->jump_count = g->route_active = 0;
    g->msg_active = g->choice_active = g->number_active = 0;
    g->menu_active = g->shop_active = g->name_active = 0;
    g->title_active = g->gameover_active = 0;
    g->scroll_rest = g->call_keys = g->autorun_cd = 0;
    g->fade_alpha = g->fade_target = g->enc_effect = 0;
    g->fps_prev_buttons = 0;
    game_timer_set(g, -1);
    memset(choice_text, 0, sizeof(choice_text));
    memset(choice_dis, 0, sizeof(choice_dis));
    game_pages_forget();
    game_refresh_pages(g);
    for (int i = 0; i < g->map.event_count; i++) {
        mv_event *e = &g->map.events[i];
        int trig = 0, prio = 0;
        if (mv_page_info(&g->map, e, e->page_index, &trig, &prio) == 0 && trig == 3)
            e->erased = 1;
    }
}

void script_doors(struct game *g)
{
    static const int KEY[] = {PB_DOWN, PB_LEFT, PB_RIGHT, PB_UP};
    static mv_event plr;
    int first = 0, last = 0, go = 0, c[11], at = -1, n = 0;
    FILE *f = fopen("doors.txt", "rb");
    fscanf(f, "%d %d %d", &first, &last, &go);
    fclose(f);
    getcwd(evt_cwd, sizeof(evt_cwd));
    SceUID w = sceKernelCreateThread("watch", evt_watch, 0x12, 0x4000, 0, NULL);
    if (w >= 0)
        sceKernelStartThread(w, 0, NULL);
    f = fopen("doorlist.txt", "rb");
    FILE *out = fopen("doors_out.txt", "wb");
    while (f && fscanf(f, "%d %d %d %d %d %d %d %d %d %d %d", &c[0], &c[1], &c[2],
                       &c[3], &c[4], &c[5], &c[6], &c[7], &c[8], &c[9], &c[10]) == 11) {
        if (c[0] < first || c[0] > last)
            continue;
        plat_log_off = 1;
        if (c[0] != at) {
            g->plr.rt_forced = g->plr.rt_wait = 0;
            evd_load(g, c[0]);
            plr = g->plr;
            at = c[0];
        }
        int ev = -1, good = -1;
        for (int i = 0; i < g->map.event_count; i++)
            if (evd_events[i].id == c[1])
                ev = i;
        if (ev < 0)
            continue;
        for (int k = 0; k < 4; k++) {
            if (at != g->map_id) {              /* a background event moved us */
                evd_load(g, c[0]);
                plr = g->plr;
            }
            door_set(g, &plr, c, ev, k * 2 + 2);
            int x = g->px / MV_TILE, y = g->py / MV_TILE;
            if (g->px < 0 || g->py < 0 || x >= g->map.width || y >= g->map.height)
                continue;
            int walked = 0, key = 0;
            door_hit = 0;
            for (int t = 0; t < 60 && !door_hit && g->map_id == at; t++) {
                walked |= g->moving;
                /* arrived, or bumped for a while: on to the OK press */
                if (t < 44 && ((walked && !g->moving) || (!walked && t == 8)))
                    t = 44;
                evt_beat++;
                game_update(g, t < 40 && !walked ? KEY[k] : t == 50 ? PB_OK : 0);
                if (door_hit)
                    key = t < 50 ? 1 : 2;
            }
            fprintf(out, "%d %d %d %d %d %d\n", c[0], c[1], c[2], k * 2 + 2,
                    door_hit, key);
            fflush(out);
            if (door_hit == c[1] && good < 0)
                good = k * 2 + 2;
            n++;
        }
        if (go && c[10] && good > 0) {
            int t = 0, same = 0, walked = 0;
            if (at != g->map_id) {
                evd_load(g, c[0]);
                plr = g->plr;
            }
            door_set(g, &plr, c, ev, good);
            door_hit = 0;
            for (; t < 1500 && g->map_id == at && !g->title_active &&
                   !g->gameover_active && !battle_active(); t++) {
                int b = t % 10 == 9 ? PB_OK : 0, wx = g->px, wy = g->py;
                walked |= g->moving;
                if (!door_hit && t < 40)
                    b = walked ? 0 : KEY[good / 2 - 1];
                evt_beat++;
                game_update(g, b);
                if (g->map_id == at &&
                    abs(g->px - wx) + abs(g->py - wy) > MV_TILE) {
                    same = 1;
                    break;
                }
                if (door_hit && t > 200 && !script_active() && !g->msg_active)
                    break;
            }
            int left = g->map_id != at, end = g->title_active || g->gameover_active;
            fprintf(out, "GO %d %d %d %d %d %d %d %d\n", c[0], c[1], c[2],
                    left || same ? g->map_id : battle_active() ? -2 : end ? -3 : -1,
                    g->px / MV_TILE, g->py / MV_TILE, g->dir, t);
            if (left || end || battle_active())
                at = -1;
        }
        fflush(out);
        plat_log_off = 0;
    }
    plat_log_off = 0;
    if (f)
        fclose(f);
    fclose(out);
    plat_log("doors: end, %d walks", n);
}
