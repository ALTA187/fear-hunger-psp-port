/* Actors, party and battles.  battle.c has the actors and the database;
 * fhbattle.c (included by it) the turn-based battle with limbs. */
#ifndef MVPSP_BATTLE_H
#define MVPSP_BATTLE_H

#include <stdio.h>

#include "image.h"

#define MV_MAX_PARTY 8

struct game;

int battle_active(void);
/* 0 = player input, 1 = action/log wait, 2 = battle end. */
int battle_phase(void);
int battle_start(struct game *g, int troop_id);
void battle_play_bgm(struct game *g);
void battle_update(struct game *g, int buttons);
/* Result of the last finished battle: 1 win, 2 escape, 3 defeat. */
int battle_last_result(void);
void battle_set_options(int can_escape, int can_lose);
void battle_draw(struct game *g);         /* scene */
void battle_draw_ui(struct game *g);      /* windows, above tone and pictures */
void battle_abort(void);                  /* drops a running battle */
/* Troop events: commands 331-337, 339, 340, condition 5, variable operand. */
void battle_enemy_cmd(struct game *g, int code, int idx, int value, int arg);
void battle_force_action(struct game *g, int type, int id, int skill, int target);
void battle_abort_cmd(void);
int battle_turn(void);
/* Skills used from the menu.  battle_field_use_skill returns the common event
 * to run, 0 for none and -1 when nothing happened. */
int battle_field_skills(struct game *g, int member, int *ids, int max);
int battle_field_skill_kind(struct game *g, int member, int id);
int battle_field_use_skill(struct game *g, int member, int id, int target);
const char *battle_skill_name(struct game *g, int id);
int battle_skill_cost(struct game *g, int id);
int battle_save_actors(FILE *f);
int battle_load_actors(FILE *f);
void battle_dump(void);
void battle_fight_test(struct game *g);         /* test hook fight.txt */
void battle_ai_test(struct game *g);            /* test hook ai.txt */
void battle_status_test(struct game *g);        /* test hook status.txt */
void battle_damage_test(struct game *g);        /* test hook damage.txt */
int battle_enemy_cond(int idx, int what, int state);
int battle_enemy_value(int idx, int what);
void battle_free(void);

/* Restores the party to full HP/MP (game over resets). */
void battle_reset_party(void);

/* Party access for the menu and the save file. */
int battle_load_party(struct game *g);
int battle_party_count(void);
/* Any actor, in the party or not: those who leave keep their state. */
enum { AV_LEVEL, AV_EXP, AV_HP, AV_MP, AV_PARAM, AV_CLASS = 100 };
int battle_in_party(int actor);
const char *battle_actor_name(struct game *g, int actor);
int battle_actor_value(struct game *g, int actor, int what);
int battle_actor_has_skill(struct game *g, int actor, int skill);
int battle_actor_has_state(struct game *g, int actor, int state);
int battle_actor_has_equip(struct game *g, int actor, int weapon, int id);
int battle_actor_equip_id(struct game *g, int actor, int etype);
int battle_party_has_equip(int weapon, int id);
void battle_actor_state(struct game *g, int actor, int state, int add);
void battle_actor_recover(struct game *g, int actor);
void battle_actor_set_maxhp(struct game *g, int actor, int value);
void battle_actor_change_exp(struct game *g, int actor, int delta);
void battle_roster_reset(void);
const char *battle_party_name(int i);
int battle_party_actor_id(int i);
void battle_party_stats(int i, int *hp, int *mp, int *mhp, int *mmp);
void battle_party_get(int i, int *hp, int *mp);
int battle_party_exp(int i);
void battle_party_restore_exp(struct game *g, const int *exp, int n);
void battle_party_restore_equips(struct game *g, const int *eq, int n);
int battle_party_equip_id(int i, int etype);
/* For the menu: trait count, state icon (0 = not afflicted), resistance, the
 * hunger meter (experience to the next level, and the level's span). */
/* Game_Party.discardMembersEquip: takes what is worn. */
void battle_party_discard(struct game *g, int weapon, int id, int n);
int battle_actor_trait(struct game *g, int actor, int code, int data);
int battle_party_trait(struct game *g, int i, int code, int data);
int battle_party_state_icon(struct game *g, int i, int state);
double battle_party_state_rate(struct game *g, int i, int state);
void battle_party_hunger(struct game *g, int i, int *left, int *span);
const img_t *battle_icons(struct game *g);
void battle_party_params(int i, int *atk, int *def, int *mat, int *mdf);
void battle_actor_equip(struct game *g, int actor_id, int etype, int item_id);
void battle_actor_set_name(struct game *g, int actor_id, const char *name);
void battle_actor_set_nick(struct game *g, int actor_id, const char *nick);
void battle_party_change_hp(struct game *g, int actor_id, int delta, int allow_ko);
/* Debug/test hook: force enemy `index` HP (battlehp.txt). */
void battle_enemy_set_hp(struct game *g, int index, int hp);
void battle_party_change_mp(struct game *g, int actor_id, int delta);
void battle_actor_learn(struct game *g, int actor_id, int skill, int forget);
void battle_actor_add_param(struct game *g, int actor_id, int param, int delta);
void battle_actor_change_level(struct game *g, int actor_id, int delta);
void battle_party_restore(struct game *g, const int *ids, const int *hp,
                         const int *mp, int n);

/* Command 322: map sheet and battler of an actor (by actor id). */
#define BATTLE_LOOKS 48
typedef struct {
    int set, sheet_index;
    char sheet[64], battler[64];
} battle_look;
battle_look *battle_looks(void);   /* BATTLE_LOOKS entries, for the save */
void battle_actor_set_look(int actor_id, const char *sheet, int index,
                           const char *battler);
/* The party leader's map sheet, NULL when there is none. */
const char *battle_leader_sheet(int *index);

/* Party member's own sheet, face (322 included) and nickname; 1-based n for
 * \\PF[n] / \\PN[n].  NULL when there is no such member. */
const char *battle_party_sheet(int i, int *index);
const char *battle_party_face(int i, int *index);
const char *battle_party_nick(int i);
/* Face half of command 322, saved separately from battle_look. */
typedef struct {
    int set, index;
    char name[64];
} battle_face;
battle_face *battle_faces(void);   /* BATTLE_LOOKS entries, for the save */
void battle_actor_set_face(int actor_id, const char *name, int index);

/* Commands 132/133/139 replace the battle BGM / victory ME / defeat ME. */
typedef struct {
    int set, volume;
    char name[64];
} battle_music;
battle_music *battle_musics(void); /* 3 entries, for the save */

int battle_item_type(struct game *g, int id);   /* itypeId, 2 = key item */

/* Items used from the field menu. */
enum { ITEM_UNUSABLE, ITEM_ONE, ITEM_ALL, ITEM_COMMON_EVENT };
int battle_field_item_kind(struct game *g, int id);
int battle_field_item_event(struct game *g, int id);
/* member = party index, -1 for everybody; 0 if it would have no effect. */
int battle_field_use_item(struct game *g, int id, int member);

/* Command 129: add or remove an actor. */
int battle_party_change(struct game *g, int actor_id, int add);

/* Debug/test hook: replace the party with these actor ids at full HP. */
int battle_set_party_ids(struct game *g, const int *ids, int n);

/* Legacy save files stored only the first actor's HP/MP. */
void battle_set_party(int hp, int mp);

void battle_evd_reset(struct game *g, const int *ids, int n);
int battle_evd_actor(struct game *g, int id, int *out, const char **name,
                     const char **nick);

#endif
