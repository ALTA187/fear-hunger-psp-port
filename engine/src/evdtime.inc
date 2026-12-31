/* Test hook evtime.txt (work/evtcases.py): lets one background event at a time
 * run for some seconds, with OK pressed now and then, and writes the order of
 * what it did.  work/evdtime.js does the same in the original game.
 * evtime_ticks.txt: other length; evtext.txt: also write the steps as text. */

#define EVT_STEPS 300
static uint32_t evt_step[EVT_STEPS];
static int evt_n, evt_done;
static FILE *evt_txt;

/* Writes hang.txt with the state of every thread when the test stands still. */
static volatile int evt_beat;
static char evt_cwd[128];

static int evt_watch(SceSize n, void *arg)
{
    int was = -1, same = 0;
    (void)n; (void)arg;
    sceIoChdir(evt_cwd);        /* the working folder is per thread */
    for (;;) {
        sceKernelDelayThread(2000000);
        same = evt_beat == was ? same + 1 : 0;
        was = evt_beat;
        if (same != 15)
            continue;
        int fd = sceIoOpen("hang.txt", PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
        SceUID ids[32];
        int k = 0;
        sceKernelGetThreadmanIdList(SCE_KERNEL_TMID_Thread, ids, 32, &k);
        for (int i = 0; i < k; i++) {
            SceKernelThreadInfo t;
            char s[160];
            memset(&t, 0, sizeof(t));
            t.size = sizeof(t);
            sceKernelReferThreadStatus(ids[i], &t);
            int c = snprintf(s, sizeof(s), "%s status %d prio %x wait %d id %x free stack %d\n",
                             t.name, t.status, t.currentPriority, t.waitType,
                             t.waitId, sceKernelGetThreadStackFreeSize(ids[i]));
            sceIoWrite(fd, s, c);
        }
        sceIoClose(fd);
    }
    return 0;
}

static void evt_log(int code, int a, int b, int d)
{
    if (evt_n >= EVT_STEPS)
        return;
    evd_h = 2166136261u;
    evd_int(code); evd_int(a); evd_int(b); evd_int(d);
    evt_step[evt_n++] = evd_h;
    if (evt_txt)
        fprintf(evt_txt, "%d %d %d %d\n", code, a, b, d);
}

/* 1: done here; 0: run() does it. */
static int evt_cmd(const evb_cmd *c)
{
    game *g = G;
    int a = evd_num(c, 0), b = evd_num(c, 1), d = evd_num(c, 2);
    if (evt_done || evt_n >= EVT_STEPS) {
        S.active = 0;
        return 1;
    }
    switch (c->code) {
    case 111:
        evt_log(111, a, b, eval_condition(c));
        return 0;
    case 101:
        if (g->msg_active || g->choice_active || g->number_active)
            return 0;
        evt_log(101, 0, 0, 0);
        return 0;
    case 117: case 121: case 122: case 123: case 124: case 126: case 127:
    case 128: case 129: case 203: case 205: case 211: case 311: case 312:
    case 313: case 314: case 315: case 316: case 317: case 318: case 319:
        evt_log(c->code, a, b, d);
        return 0;
    case 105:
        evt_log(105, 0, 0, 0);
        return 1;
    case 201: case 302: case 303: case 351: case 352: case 353: case 354:
        evt_log(c->code, a, b, d);
        evt_done = 1;
        S.active = 0;
        return 1;
    case 301:
        evt_log(301, a, b, 0);
        S.branch[c->indent & 63] = 1;
        return 1;
    case 212: case 213:
        if (character(a) && d)
            wait_frames(30);
        return 1;
    case 223: case 224: case 225: case 232: case 234: case 236: {
        static const int AT[][3] = {{223, 1, 2}, {224, 1, 2}, {225, 2, 3},
                                    {232, 10, 11}, {234, 2, 3}, {236, 2, 3}};
        for (int i = 0; i < 6; i++)
            if (AT[i][0] == c->code && pi(c, AT[i][2]) && pi(c, AT[i][1]) > 0)
                wait_frames(pi(c, AT[i][1]));
        return 1;
    }
    case 356:
        if (!strncmp(ps(c, 0), "choice_text", 11) ||
            !strncmp(ps(c, 0), "disable_choice", 14))
            return 0;
        return 1;
    case 355: case 655: case 231: case 233: case 235: case 241: case 242: case 243:
    case 244: case 245: case 246: case 249: case 250: case 251: case 261:
    case 282: case 283: case 284: case 285: case 132: case 133: case 139:
    case 320: case 322: case 324: case 204: case 221: case 222: case 138:
        return 1;
    }
    return 0;
}

/* Puts saved events and the hero back; each holds a reference on its route's list. */
static void evd_restore(game *g, const mv_event *plr)
{
    for (int i = 0; i < g->map.event_count; i++)
        evb_unref(g->map.events[i].rt_evb);
    memcpy(g->map.events, evd_events, sizeof(evd_events));
    for (int i = 0; i < g->map.event_count; i++)
        evb_ref(g->map.events[i].rt_evb);
    evb_t *old = g->plr.rt_evb;
    evb_ref(plr->rt_evb);
    g->plr = *plr;
    evb_unref(old);
}

void script_evtime(struct game *g)
{
    static mv_event save_plr;
    int ticks = 900, at = -1, runs = 0;
    FILE *f = fopen("evtime_ticks.txt", "rb");
    if (f) {
        fscanf(f, "%d", &ticks);
        fclose(f);
    }
    f = fopen("evtime.txt", "rb");
    getcwd(evt_cwd, sizeof(evt_cwd));
    SceUID w = sceKernelCreateThread("watch", evt_watch, 0x12, 0x4000, 0, NULL);
    if (w >= 0)
        sceKernelStartThread(w, 0, NULL);
    FILE *t = fopen("evtext.txt", "rb"), *out = fopen("evtime.bin", "wb");
    if (t) {
        fclose(t);
        evt_txt = fopen("evtext_out.txt", "wb");
    }
    int c[10];
    while (fscanf(f, "%d %d %d %d %d %d %d %d %d %d", &c[0], &c[1], &c[2], &c[3],
                  &c[4], &c[5], &c[6], &c[7], &c[8], &c[9]) == 10) {
        int map = c[0] ? c[0] : 3;
        if (map != at) {
            evt_only = -2;
            evd_on = 0;
            memset(g->switches, 0, sizeof(g->switches));
            memset(g->variables, 0, sizeof(g->variables));
            memset(g->items, 0, sizeof(g->items));
            memset(g->self_sw, 0, sizeof(g->self_sw));
            g->selfsw_n = 0;
            evd_load(g, map);
            g->plr.rt_forced = g->plr.rt_wait = 0;
            save_plr = g->plr;
            plat_log("evtime: map %d, %d runs", map, runs);
            at = map;
        }
        plat_log_off = 1;
        for (int v = 0; v < 2; v++, runs++) {
            evt_only = -2;
            evd_on = 0;
            script_stop();
            evd_restore(g, &save_plr);
            int ev = -1;
            for (int i = 0; c[0] && i < g->map.event_count; i++)
                if (evd_events[i].id == c[1])
                    ev = i;
            evd_variant = v;
            evd_seed = (uint32_t)c[0] * 1000003u + (uint32_t)c[1] * 1009u +
                       (uint32_t)c[2] * 31u;
            for (int i = 1; i < 3601; i++)
                g->switches[i] = v && (evd_rand() & 3) == 0;
            for (int i = 1; i < 451; i++)
                g->variables[i] = v ? evd_rand() % 10 : 0;
            for (int i = 1; i < 221; i++)
                g->items[i] = v && evd_rand() % 3 == 0;
            memset(g->weapons, 0, sizeof(g->weapons));
            memset(g->armors, 0, sizeof(g->armors));
            g->gold = 0;
            g->selfsw_n = 0;
            memset(g->self_sw, 0, sizeof(g->self_sw));
            g->switches[c[3]] = 1;
            if (c[4])
                g->switches[c[4]] = 1;
            if (c[5])
                g->variables[c[5]] = c[6];
            if (c[7])
                game_set_self_switch(g, map, c[1], c[7] - 1, 1);
            if (c[8])
                g->items[c[8]] = 1;
            g->switches[0] = g->variables[0] = 0;
            battle_evd_reset(g, (int[]){c[9] ? c[9] : 1, 3}, v ? 2 : 1);

            g->map_id = map;
            g->px = (ev >= 0 ? evd_events[ev].x : 5) * MV_TILE;
            g->py = (ev >= 0 ? evd_events[ev].y + 1 : 5) * MV_TILE;
            if (g->py >= g->map.height * MV_TILE)
                g->py = (g->map.height - 1) * MV_TILE;
            g->dir = 8;
            g->moving = g->jump_count = g->route_active = 0;
            g->msg_active = g->choice_active = g->number_active = 0;
            g->menu_active = g->shop_active = g->name_active = 0;
            g->title_active = g->gameover_active = 0;
            g->scroll_rest = g->call_keys = g->autorun_cd = 0;
            g->fade_alpha = g->fade_target = 0;
            g->fps_prev_buttons = g->no_menu = 0;
            game_timer_set(g, -1);
            memset(choice_text, 0, sizeof(choice_text));
            memset(choice_dis, 0, sizeof(choice_dis));

            evt_only = ev;
            evt_ce = c[0] ? 0 : c[1];
            evd_on = 2;
            evt_n = evt_done = 0;
            if (evt_txt) {
                fprintf(evt_txt, "=== %d %d %d %d\n", c[0], c[1], c[2], v);
                fflush(evt_txt);
            }
            game_pages_forget();
            game_refresh_pages(g);
            unsigned char free_now[200] = {0};
            int k, last = -1;
            for (k = 0; k < ticks && !evt_done && evt_n < EVT_STEPS; k++) {
                int b = k % 8 == 7 && (g->msg_active || g->choice_active) ? PB_OK : 0;
                if (b && g->choice_active && g->choice_off[g->choice_sel])
                    for (int i = 0; i < g->choice_count; i++)
                        if (!g->choice_off[i]) {
                            g->choice_sel = i;
                            break;
                        }
                game_update(g, b);
                evt_beat++;
                free_now[k % 200] = !script_active() && !g->msg_active &&
                                    !g->choice_active && !g->route_active;
                if (evt_txt && last != evt_n) {
                    fprintf(evt_txt, "@%d\n", k);
                    last = evt_n;
                }
            }
            int32_t head[6] = {c[0] << 16 | c[1], c[2] << 16 | v, k, 0, evt_n, evt_done};
            for (int i = 0; i < 200; i++)
                head[3] += free_now[i];
            if (evt_txt)
                fprintf(evt_txt, "end %d free %d\n", k, (int)head[3]);
            fwrite(head, sizeof(head), 1, out);
            fwrite(evt_step, 4, (size_t)evt_n, out);
        }
        plat_log_off = 0;
    }
    fclose(f);
    fclose(out);
    if (evt_txt)
        fclose(evt_txt);
    evt_only = -2;
    evd_on = 0;
    plat_log("evtime: end, %d runs", runs);
}
