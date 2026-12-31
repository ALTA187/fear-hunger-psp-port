/* OGG audio: streaming BGM on one channel, one-shot SE/ME on another.
 *
 * MV stores audio commands as objects: {name, volume, pitch, pan}; the files
 * live in audio/<folder>/<name>.ogg.
 */
#ifndef MVPSP_AUDIO_H
#define MVPSP_AUDIO_H

void audio_init(const char *game_dir);
void audio_shutdown(void);

void audio_play_bgm(const char *name, int volume);
void audio_play_bgs(const char *name, int volume);
void audio_stop_bgs(void);
void audio_stop_bgm(void);
void audio_play_me(const char *name, int volume);
void audio_play_se(const char *name, int volume);
/* Opens the sound in idle time, so that playing it costs (almost) nothing. */
void audio_preload_se(const char *name);
/* The sounds given to audio_preload_se() are about to play: load them now. */
void audio_preload_soon(void);
/* The same for the system sounds of a battle. */
void audio_preload_sys(void);
void audio_play_se_pitch(const char *name, int volume, int pitch);

/* System.json "sounds", in MV's order. */
enum {
    SYS_CURSOR, SYS_OK, SYS_CANCEL, SYS_BUZZER, SYS_EQUIP, SYS_SAVE, SYS_LOAD,
    SYS_BATTLE_START, SYS_ESCAPE, SYS_ENEMY_ATTACK, SYS_ENEMY_DAMAGE,
    SYS_ENEMY_COLLAPSE, SYS_BOSS_COLLAPSE1, SYS_BOSS_COLLAPSE2,
    SYS_ACTOR_DAMAGE, SYS_ACTOR_COLLAPSE, SYS_RECOVERY, SYS_MISS, SYS_EVASION,
    SYS_MAGIC_EVASION, SYS_REFLECTION, SYS_SHOP, SYS_USE_ITEM, SYS_USE_SKILL,
    SYS_COUNT
};
void audio_set_sys_se(int index, const char *name, int volume);
void audio_play_sys(int index);

/* Master volumes (0..100) adjusted from the title Options screen. */
void audio_set_bgm_master(int vol);
void audio_set_bgs_master(int vol);
void audio_set_me_master(int vol);
void audio_set_se_master(int vol);

#endif
