/* RPG Maker MV event interpreter over the compiled lists of evb.h: one main
 * context (it stops the player) and one per parallel event. */
#ifndef MVPSP_SCRIPT_H
#define MVPSP_SCRIPT_H

#include "evb.h"

struct game;

void script_init(struct game *g);
void script_shutdown(void);
void script_stop(void);
int script_active(void);
void script_update(struct game *g, int buttons);

/* Starts the event's current page at command 0. */
/* 0: the page has no commands; MV never starts such an event. */
int script_event_has_list(struct game *g, int event_index);
int script_start_event(struct game *g, int event_index);
int script_start_common(struct game *g, int common_event_id);
int script_start_autorun_common(struct game *g);
/* Parallel map events and parallel common events, once per tick. */
void script_update_parallel(struct game *g, int buttons);
/* Call before the events of the old map are freed. */
void script_map_changed(void);
/* Troop event pages: their own context, driven by the battle. */
void script_battle_start(struct game *g, evb_t *e, int list);
int script_battle_active(void);
void script_battle_update(struct game *g, int buttons);
void script_battle_stop(void);
void script_battle_dump(void);
extern double script_fixed;     /* fighttest.inc: the draw, or -1 */
extern int script_pick;
const void *script_find(evb_t *e, int list, int code, int nth);
extern const void *script_aim;  /* the command a test steers its event to */
#include <stdio.h>
int script_save(FILE *f);
int script_load(FILE *f);

void script_doors(struct game *g);      /* test hook doors.txt */
void script_evtime(struct game *g);     /* test hook evtime.txt */
void script_evdiff(struct game *g);     /* test hook evdiff.txt */

#endif
