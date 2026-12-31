#include "audio.h"

#include <pspaudio.h>
#include <pspkernel.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ivorbisfile.h"

#include "plat.h"

#define BLOCK 2048
#define CH_BGM 0
#define CH_SE 1
#define CH_BGS 2

static char g_dir[256];
static SceUID g_bgm_thid = -1;
static SceUID g_se_thid = -1;
static SceUID g_bgs_thid = -1;
static SceUID g_lock = -1;
static int g_no_audio;
static int g_no_bgs;
/* Master volumes from the title Options screen (0..100), applied per buffer
 * so a change is heard immediately. */
static volatile int g_bgm_master = 100;
static volatile int g_se_master = 100;
static volatile int g_bgs_master = 100;
static volatile int g_me_master = 100;

/* BGM request mailbox, the thread owns the OggVorbis_File. */
static char g_bgm_name[128];
static int g_bgm_vol = 100;
static int g_bgm_loop = 1;
static volatile int g_bgm_req;
static volatile int g_bgm_stop;
static volatile int g_bgm_me;   /* 1 = audio/me, 0 = audio/bgm */

/* SE requests go through a small ring; the SE thread mixes up to SE_VOICES of
 * them, so a cursor sound does not wait for (or cut) an attack sound. */
#define SE_VOICES 6
#define SE_QUEUE 8
#define SE_BLOCK 1024
static struct {
    char name[64];
    int vol, pitch;
} g_se_q[SE_QUEUE];
static volatile int g_se_head, g_se_tail;

static struct {
    char name[64];
    int vol;
} g_sys_se[SYS_COUNT];

/* BGS (background sound, e.g. rain) has its own looping channel. */
static char g_bgs_name[128];
static int g_bgs_vol = 90;
static volatile int g_bgs_req;
static volatile int g_bgs_stop;

static void set_path(char *out, int cap, const char *folder, const char *name)
{
    snprintf(out, (size_t)cap, "%s/audio/%s/%s.ogg", g_dir, folder, name);
}

/* ---- OGG stream -> 44100 Hz stereo resampler ----------------------------
 * The game's SE/BGS files are mostly 22050 Hz mono (some 32000/44100 mono),
 * while the PSP output channel is 44100 Hz stereo.  Feeding those raw samples
 * to the stereo channel played them at 2x/4x speed (creepy chipmunk sound).
 * Every stream is therefore decoded, mono-expanded to stereo and resampled
 * to 44100 Hz (16.16 fixed-point index, linear interpolation) before output.
 *
 * The decoder is the vendored fixed-point Tremor in engine/third_party/:
 * pspdev's prebuilt libvorbisidec.a decoded these files into clipped noise. */

#define RS_CAP 2048

typedef struct {
    OggVorbis_File vf;
    int open;
    int rate, ch;
    int loop;
    int eof;
    int eof_end;         /* index of the last real source frame at EOF */
    unsigned int step;   /* 16.16 source frames per output frame */
    unsigned int pos;    /* 16.16 read index into l/r */
    int n;               /* valid source frames in l/r */
    short l[RS_CAP + 2], r[RS_CAP + 2];
    short raw[1024];     /* decode scratch, kept off the small audio stacks */
    /* Two output buffers: the hardware still plays the last one after the
     * blocking call returns, so it must not be overwritten yet. */
    int flip;            /* see bgm_out */
} ogg_stream_t;

static short bgm_out[2][BLOCK * 2], bgs_out[2][BLOCK * 2];
static ogg_stream_t s_bgm, s_bgs;

/* An SE costs 30-40 ms of CPU to open and up to 40% of it while it sounds
 * (222 MHz), a visible hitch on every OK.  The bank keeps the decoded samples
 * of the last used ones; a sound that is not in it yet is streamed. */
#define BANK_N 24
#define BANK_BYTES (1024 * 1024)
#define BANK_ONE (400 * 1024)           /* longer sounds are always streamed */
#define BANK_SPARE_KB 3072              /* heap that is left for the images */
static struct bank {
    char name[64];
    short *pcm;                         /* as in the file: ch * frames */
    int frames, ch, rate;
    int users;
    unsigned used;
} g_bank[BANK_N];
static unsigned g_se_clock;

static ogg_stream_t s_se[SE_VOICES];
static struct voice {
    int playing, vol;
    int foot;                           /* a footstep: the first to give way */
    unsigned started;
    struct bank *b;                     /* NULL: streamed from s_se[] */
    int at;                             /* in the bank: frame and fraction */
    unsigned frac, step;
} g_voice[SE_VOICES];

/* The sound that is being decoded into the bank, a piece at a time. */
static struct {
    OggVorbis_File vf;
    int open;
    char name[64];
    short *pcm;
    int frames, done, ch, rate;
    int cut, src_ch, n, sum;            /* kept: one mono sample per `cut` frames */
} g_build;
static char g_pre_q[16][64];            /* sounds to open ahead of time */
static volatile int g_pre_head, g_pre_tail;
static volatile int g_pre_soon;    /* they are needed soon: do not wait for idle time */

static void os_close(ogg_stream_t *s)
{
    if (s->open) {
        ov_clear(&s->vf);
        s->open = 0;
    }
}

static void os_opened(ogg_stream_t *s)
{
    s->open = 1;
    vorbis_info *vi = ov_info(&s->vf, -1);
    s->rate = vi ? (int)vi->rate : 44100;
    s->ch = vi ? vi->channels : 2;
    if (s->ch < 1)
        s->ch = 1;
    if (s->rate <= 0)
        s->rate = 44100;
    s->step = (unsigned int)(((unsigned long long)s->rate << 16) / 44100u);
    if (s->step == 0)
        s->step = 1;
}

static int os_open(ogg_stream_t *s, const char *path, int loop)
{
    os_close(s);
    memset(s, 0, sizeof(*s));
    s->loop = loop;
    FILE *f = fopen(path, "rb");
    if (!f) {
        plat_log("audio: missing %s", path);
        return -1;
    }
    if (ov_open(f, &s->vf, NULL, 0) != 0) {
        fclose(f);
        plat_log("audio: cannot open ogg %s", path);
        return -1;
    }
    os_opened(s);
    return 0;
}

static void os_decode(ogg_stream_t *s)
{
    int guard = 0;
    while (s->n < RS_CAP && !s->eof) {
        int bs = 0;
        int want = RS_CAP - s->n;
        int maxf = (int)(sizeof(s->raw) / (sizeof(short) * (size_t)s->ch));
        if (want > maxf)
            want = maxf;
        if (want < 1)
            break;
        int got = ov_read(&s->vf, (char *)s->raw, want * s->ch * 2, &bs);
        int frames = got > 0 ? got / (2 * s->ch) : 0;
        if (frames <= 0) {
            /* EOF (or a zero-byte read): rewind for looping streams.  Cap the
             * retries so a broken seek can never spin this thread forever. */
            if (s->loop && guard < 4) {
                guard++;
                if (ov_raw_seek(&s->vf, 0) == 0)
                    continue;
            }
            s->eof = 1;
            s->eof_end = s->n - 1;
            break;
        }
        guard = 0;
        if (frames > want)
            frames = want;
        for (int i = 0; i < frames && s->n < RS_CAP; i++) {
            if (s->ch == 1) {
                s->l[s->n] = s->raw[i];
                s->r[s->n] = s->raw[i];
            } else {
                s->l[s->n] = s->raw[i * s->ch];
                s->r[s->n] = s->raw[i * s->ch + 1];
            }
            s->n++;
        }
    }
}

/* Ensures two source frames (i and i+1) are available for interpolation at
 * s->pos.  Consumed frames are only dropped when the read index runs out of
 * the buffer: compacting on every output frame was an O(n^2) memmove storm
 * (2048 shifts of up to 8 KB per block) that starved the game on the PSP. */
static int os_ensure(ogg_stream_t *s)
{
    int idx = (int)(s->pos >> 16);
    if (s->eof && idx >= s->eof_end)
        return 0;
    if (idx + 2 <= s->n)
        return 1;
    int base = idx > s->n ? s->n : idx;
    if (base > 0) {
        int keep = s->n - base;
        if (keep > 0) {
            memmove(s->l, s->l + base, (size_t)keep * sizeof(short));
            memmove(s->r, s->r + base, (size_t)keep * sizeof(short));
        }
        s->n = keep;
        s->pos -= (unsigned int)base << 16;
        if (s->eof)
            s->eof_end -= base;
    }
    if (s->eof && (int)(s->pos >> 16) >= s->eof_end)
        return 0;
    if ((int)(s->pos >> 16) + 2 <= s->n)
        return 1;
    os_decode(s);
    if (s->eof && (int)(s->pos >> 16) >= s->eof_end)
        return 0;
    return ((int)(s->pos >> 16) + 2 <= s->n);
}

static int os_read(ogg_stream_t *s, short *out, int frames)
{
    int done = 0;
    while (done < frames) {
        if (!os_ensure(s))
            break;
        int i = (int)(s->pos >> 16);
        int f12 = (int)((s->pos >> 4) & 0xFFF);
        int l0 = s->l[i], l1 = s->l[i + 1];
        int r0 = s->r[i], r1 = s->r[i + 1];
        /* 12-bit linear interpolation, rounded to nearest.  At exact rates
         * (f12 == 0) this is a bit-exact pass-through. */
        out[done * 2] = (short)(l0 + (((l1 - l0) * f12 + 2048) >> 12));
        out[done * 2 + 1] = (short)(r0 + (((r1 - r0) * f12 + 2048) >> 12));
        s->pos += s->step;
        done++;
    }
    return done;
}

static int bgm_thread(SceSize args, void *argp)
{
    plat_fpu_quiet();
    (void)args;
    (void)argp;
    int ch = sceAudioChReserve(CH_BGM, BLOCK, PSP_AUDIO_FORMAT_STEREO);
    if (ch < 0)
        plat_log("audio: cannot reserve bgm channel (%d)", ch);

    while (1) {
        if (g_bgm_stop) {
            g_bgm_stop = 0;
            os_close(&s_bgm);
        }
        if (g_bgm_req) {
            char name[128];
            int vol, loop, me;
            sceKernelWaitSema(g_lock, 1, NULL);
            memcpy(name, g_bgm_name, sizeof(name));
            vol = g_bgm_vol;
            loop = g_bgm_loop;
            me = g_bgm_me;
            g_bgm_req = 0;
            sceKernelSignalSema(g_lock, 1);

            os_close(&s_bgm);
            char path[512];
            set_path(path, sizeof(path), me ? "me" : "bgm", name);
            if (os_open(&s_bgm, path, loop) != 0)
                continue;
            plat_log("audio: bgm '%s' vol %d loop %d rate %d ch %d",
                     name, vol, loop, s_bgm.rate, s_bgm.ch);
            if (vol < 0)
                vol = 0;
            if (vol > 100)
                vol = 100;
            int pspvol = PSP_AUDIO_VOLUME_MAX * vol / 100;
            while (s_bgm.open) {
                short *out = bgm_out[s_bgm.flip ^= 1];
                int got = os_read(&s_bgm, out, BLOCK);
                if (got <= 0)
                    break;
                if (got < BLOCK)
                    memset(out + got * 2, 0,
                           (size_t)(BLOCK - got) * 2 * sizeof(short));
                int pv = pspvol * (me ? g_me_master : g_bgm_master) / 100;
                if (ch >= 0)
                    sceAudioOutputPannedBlocking(ch, pv, pv, out);
                if (g_bgm_req || g_bgm_stop)
                    break;
            }
            os_close(&s_bgm);
        }
        sceKernelDelayThread(5000);
    }
    return 0;
}

static int bgs_thread(SceSize args, void *argp)
{
    plat_fpu_quiet();
    (void)args;
    (void)argp;
    int ch = sceAudioChReserve(CH_BGS, BLOCK, PSP_AUDIO_FORMAT_STEREO);
    if (ch < 0)
        plat_log("audio: cannot reserve bgs channel (%d)", ch);

    while (1) {
        if (g_bgs_stop) {
            g_bgs_stop = 0;
            os_close(&s_bgs);
        }
        if (g_bgs_req) {
            char name[128];
            int vol;
            sceKernelWaitSema(g_lock, 1, NULL);
            memcpy(name, g_bgs_name, sizeof(name));
            vol = g_bgs_vol;
            g_bgs_req = 0;
            sceKernelSignalSema(g_lock, 1);

            os_close(&s_bgs);
            char path[512];
            set_path(path, sizeof(path), "bgs", name);
            if (os_open(&s_bgs, path, 1) != 0)
                continue;
            plat_log("audio: bgs '%s' vol %d rate %d ch %d", name, vol,
                     s_bgs.rate, s_bgs.ch);
            if (vol < 0)
                vol = 0;
            if (vol > 100)
                vol = 100;
            int pspvol = PSP_AUDIO_VOLUME_MAX * vol / 100;
            while (s_bgs.open) {
                short *out = bgs_out[s_bgs.flip ^= 1];
                int got = os_read(&s_bgs, out, BLOCK);
                if (got <= 0)
                    break;
                if (got < BLOCK)
                    memset(out + got * 2, 0,
                           (size_t)(BLOCK - got) * 2 * sizeof(short));
                int pv = pspvol * g_bgs_master / 100;
                if (ch >= 0)
                    sceAudioOutputPannedBlocking(ch, pv, pv, out);
                if (g_bgs_req || g_bgs_stop)
                    break;
            }
            os_close(&s_bgs);
        }
        sceKernelDelayThread(5000);
    }
    return 0;
}

static FILE *se_file(const char *name)
{
    char path[512];
    set_path(path, sizeof(path), "se", name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        set_path(path, sizeof(path), "me", name);
        f = fopen(path, "rb");
    }
    return f;
}

static struct bank *bank_find(const char *name)
{
    for (int i = 0; i < BANK_N; i++)
        if (g_bank[i].pcm && strcmp(g_bank[i].name, name) == 0) {
            g_bank[i].used = ++g_se_clock;
            return &g_bank[i];
        }
    return NULL;
}

/* A free entry, after dropping the oldest sounds until `bytes` more fit.
 * Footsteps go last: they are small and heard all the time. */
static struct bank *bank_room(int bytes)
{
    for (;;) {
        struct bank *empty = NULL, *old = NULL, *step = NULL;
        int sum = bytes;
        for (int i = 0; i < BANK_N; i++) {
            struct bank *b = &g_bank[i];
            if (!b->pcm) {
                empty = b;
                continue;
            }
            sum += b->frames * b->ch * 2;
            struct bank **pick = strncmp(b->name, "footstep_", 9) ? &old : &step;
            if (!b->users && (!*pick || b->used < (*pick)->used))
                *pick = b;
        }
        if (empty && sum <= BANK_BYTES)
            return empty;
        if (!old)
            old = step;
        if (!old)
            return NULL;
        free(old->pcm);
        old->pcm = NULL;
    }
}

static void build_close(int keep)
{
    ov_clear(&g_build.vf);
    g_build.open = 0;
    int bytes = g_build.done * g_build.ch * 2;
    struct bank *b = keep && g_build.done > 1 ? bank_room(bytes) : NULL;
    if (!b) {
        free(g_build.pcm);
        return;
    }
    snprintf(b->name, sizeof(b->name), "%s", g_build.name);
    plat_log("bank: %s, %d KB", b->name, bytes / 1024);
    b->pcm = g_build.pcm;
    b->frames = g_build.done;
    b->ch = g_build.ch;
    b->rate = g_build.rate;
    b->users = 0;
    b->used = ++g_se_clock;
}

static void build_open(const char *name)
{
    if (bank_find(name))
        return;
    FILE *f = se_file(name);
    if (!f)
        return;                         /* reported when it is played */
    if (ov_open(f, &g_build.vf, NULL, 0) != 0) {
        fclose(f);
        return;
    }
    vorbis_info *vi = ov_info(&g_build.vf, -1);
    long frames = (long)ov_pcm_total(&g_build.vf, -1);
    /* Footsteps and 96 kHz files: mono at about 24 / 48 kHz is enough. */
    int step = strncmp(name, "footstep_", 9) == 0;
    g_build.cut = !vi ? 0 : vi->rate > 48000 ? (step ? 4 : 2) : step ? 2 : 0;
    g_build.n = g_build.sum = 0;
    g_build.src_ch = vi ? vi->channels : 1;
    if (g_build.cut)
        frames /= g_build.cut;
    long bytes = !vi ? 0 : g_build.cut ? frames * 2 : frames * vi->channels * 2;
    g_build.pcm = NULL;
    if (bytes > 0 && bytes <= BANK_ONE && vi->channels <= 2 &&
        plat_heap_free_kb() > BANK_SPARE_KB + bytes / 1024)
        g_build.pcm = malloc((size_t)bytes);
    if (!g_build.pcm) {
        ov_clear(&g_build.vf);
        return;
    }
    g_build.open = 1;
    g_build.frames = (int)frames;
    g_build.done = 0;
    g_build.ch = g_build.cut ? 1 : vi->channels;
    g_build.rate = vi->rate > 0 ? (int)vi->rate : 44100;
    if (g_build.cut)
        g_build.rate /= g_build.cut;
    snprintf(g_build.name, sizeof(g_build.name), "%s", name);
}

/* Idle work of the SE thread: one small step of filling the bank.  Returns 0
 * when there is nothing to do. */
static int se_prepare(void)
{
    if (g_build.open && g_build.cut) {
        static short raw[2048];
        int bs = 0, got = ov_read(&g_build.vf, (char *)raw, sizeof(raw), &bs);
        int k = g_build.src_ch;
        for (int i = 0; i < got / (2 * k); i++) {
            g_build.sum += k > 1 ? (raw[i * k] + raw[i * k + 1]) / 2 : raw[i];
            if (++g_build.n < g_build.cut)
                continue;
            if (g_build.done < g_build.frames)
                g_build.pcm[g_build.done++] = (short)(g_build.sum / g_build.cut);
            g_build.n = g_build.sum = 0;
        }
        if (got <= 0)
            build_close(got == 0);
        return 1;
    }
    if (g_build.open) {
        int left = (g_build.frames - g_build.done) * g_build.ch * 2, bs = 0;
        int got = left <= 0 ? 0
                : ov_read(&g_build.vf,
                          (char *)(g_build.pcm + g_build.done * g_build.ch),
                          left > 4096 ? 4096 : left, &bs);
        if (got > 0)
            g_build.done += got / (2 * g_build.ch);
        else
            build_close(got == 0);
        return 1;
    }
    if (g_pre_tail != g_pre_head) {
        build_open(g_pre_q[g_pre_tail]);
        g_pre_tail = (g_pre_tail + 1) % 16;
        return 1;
    }
    return 0;
}

static void voice_stop(int i)
{
    struct voice *v = &g_voice[i];
    if (v->b)
        v->b->users--;
    else
        os_close(&s_se[i]);
    v->b = NULL;
    v->playing = 0;
}

static void se_start(const char *name, int vol, int pitch)
{
    /* A free voice, else the oldest footstep's.  A footstep never cuts
     * another sound off: it is left out instead. */
    int foot = strncmp(name, "footstep_", 9) == 0;
    int i = -1, old = 0, oldfoot = -1;
    for (int k = 0; k < SE_VOICES; k++) {
        if (!g_voice[k].playing) {
            i = k;
            break;
        }
        if (g_voice[k].started < g_voice[old].started)
            old = k;
        if (g_voice[k].foot &&
            (oldfoot < 0 || g_voice[k].started < g_voice[oldfoot].started))
            oldfoot = k;
    }
    if (i < 0)
        i = oldfoot >= 0 ? oldfoot : foot ? -1 : old;
    if (i < 0)
        return;
    struct voice *v = &g_voice[i];
    if (v->playing)
        voice_stop(i);
    int rate, ch;
    v->b = bank_find(name);
    if (v->b) {
        v->b->users++;
        rate = v->b->rate;
        ch = v->b->ch;
    } else {
        char path[512];
        set_path(path, sizeof(path), "se", name);
        if (os_open(&s_se[i], path, 0) != 0) {
            set_path(path, sizeof(path), "me", name);
            if (os_open(&s_se[i], path, 0) != 0)
                return;
        }
        rate = s_se[i].rate;
        ch = s_se[i].ch;
        audio_preload_se(name);         /* for the next time */
    }
    v->step = (unsigned)(((unsigned long long)rate << 16) / 44100u);
    if (pitch >= 50 && pitch <= 150)    /* MV: the playback rate */
        v->step = v->step / 100u * (unsigned)pitch;
    if (v->step == 0)
        v->step = 1;
    s_se[i].step = v->step;
    v->at = 0;
    v->frac = 0;
    v->vol = vol < 0 ? 0 : (vol > 100 ? 100 : vol);
    v->started = ++g_se_clock;
    v->foot = foot;
    v->playing = 1;
    if (!v->b || strncmp(name, "footstep_", 9))    /* a log line per step is slow */
        plat_log("audio: se '%s' vol %d rate %d ch %d pitch %d%s", name, vol, rate,
             ch, pitch, v->b ? "" : " (streamed)");
}

/* os_read() for a voice in the bank: the same interpolation. */
static int bank_read(struct voice *v, short *out, int frames)
{
    const struct bank *b = v->b;
    int done = 0, two = b->ch > 1;
    for (; done < frames && v->at < b->frames - 1; done++) {
        const short *p = b->pcm + v->at * b->ch;
        int f12 = (int)(v->frac >> 4);
        int l0 = p[0], l1 = p[b->ch];
        int l = l0 + (((l1 - l0) * f12 + 2048) >> 12), r = l;
        if (two)
            r = p[1] + (((p[3] - p[1]) * f12 + 2048) >> 12);
        out[done * 2] = (short)l;
        out[done * 2 + 1] = (short)r;
        v->frac += v->step;
        v->at += (int)(v->frac >> 16);
        v->frac &= 0xFFFF;
    }
    return done;
}

static int se_thread(SceSize args, void *argp)
{
    plat_fpu_quiet();
    (void)args;
    (void)argp;
    static short mix[2][SE_BLOCK * 2];
    static int acc[SE_BLOCK * 2];
    static short in[SE_BLOCK * 2];
    int flip = 0;
    int ch = sceAudioChReserve(CH_SE, SE_BLOCK, PSP_AUDIO_FORMAT_STEREO);
    if (ch < 0)
        plat_log("audio: cannot reserve se channel (%d)", ch);

    while (1) {
        while (g_se_head != g_se_tail) {
            char name[64];
            sceKernelWaitSema(g_lock, 1, NULL);
            memcpy(name, g_se_q[g_se_tail].name, sizeof(name));
            int want = g_se_q[g_se_tail].vol;
            int pitch = g_se_q[g_se_tail].pitch;
            g_se_tail = (g_se_tail + 1) % SE_QUEUE;
            sceKernelSignalSema(g_lock, 1);
            se_start(name, want, pitch);
        }

        int live = 0;
        for (int k = 0; k < SE_VOICES; k++) {
            struct voice *v = &g_voice[k];
            if (!v->playing)
                continue;
            if (!live)
                memset(acc, 0, sizeof(acc));
            live = 1;
            int got = v->b ? bank_read(v, in, SE_BLOCK)
                           : os_read(&s_se[k], in, SE_BLOCK);
            int gain = v->vol * g_se_master * 256 / 10000;
            for (int i = 0; i < got * 2; i++)
                acc[i] += (in[i] * gain) >> 8;
            if (got < SE_BLOCK)
                voice_stop(k);
        }
        if (!live) {
            if (g_pre_soon) {           /* small steps, so the picture keeps moving */
                g_pre_soon = se_prepare();
                sceKernelDelayThread(15000);
                continue;
            }
            /* Only in the time the renderer leaves over. */
            sceKernelChangeThreadPriority(sceKernelGetThreadId(), 0x30);
            int more = se_prepare();
            sceKernelChangeThreadPriority(sceKernelGetThreadId(), 0x18);
            if (more)
                continue;
        }
        if (!live || ch < 0) {
            sceKernelDelayThread(5000);
            continue;
        }
        short *out = mix[flip ^= 1];
        for (int i = 0; i < SE_BLOCK * 2; i++) {
            int s = acc[i];
            out[i] = (short)(s > 32767 ? 32767 : (s < -32768 ? -32768 : s));
        }
        sceAudioOutputPannedBlocking(ch, PSP_AUDIO_VOLUME_MAX,
                                     PSP_AUDIO_VOLUME_MAX, out);
        /* One step per block while sounds play too: a footstep that never
         * stops would else be streamed from the card at every step. */
        se_prepare();
    }
    return 0;
}

static int clamp_vol(int vol)
{
    return vol < 0 ? 0 : (vol > 100 ? 100 : vol);
}

void audio_set_bgs_master(int vol)
{
    g_bgs_master = clamp_vol(vol);
    plat_log("audio: bgs master %d", g_bgs_master);
}

void audio_set_me_master(int vol)
{
    g_me_master = clamp_vol(vol);
    plat_log("audio: me master %d", g_me_master);
}

void audio_set_sys_se(int index, const char *name, int volume)
{
    if (index < 0 || index >= SYS_COUNT)
        return;
    snprintf(g_sys_se[index].name, sizeof(g_sys_se[index].name), "%s", name);
    g_sys_se[index].vol = volume;
    if (index <= SYS_BUZZER)            /* the menu sounds */
        audio_preload_se(name);
}

void audio_play_sys(int index)
{
    if (index >= 0 && index < SYS_COUNT)
        audio_play_se(g_sys_se[index].name, g_sys_se[index].vol);
}

void audio_set_bgm_master(int vol)
{
    if (vol < 0)
        vol = 0;
    if (vol > 100)
        vol = 100;
    g_bgm_master = vol;
    plat_log("audio: bgm master %d", vol);
}

void audio_set_se_master(int vol)
{
    if (vol < 0)
        vol = 0;
    if (vol > 100)
        vol = 100;
    g_se_master = vol;
    plat_log("audio: se master %d", vol);
}

void audio_init(const char *game_dir)
{
    snprintf(g_dir, sizeof(g_dir), "%s", game_dir);
    FILE *f = fopen("noaudio.txt", "rb");
    if (f) {
        g_no_audio = 1;
        fclose(f);
    }
    f = fopen("nobgs.txt", "rb");
    if (f) {
        g_no_bgs = 1;
        fclose(f);
    }
    if (g_no_audio) {
        plat_log("audio: disabled by noaudio.txt");
        return;
    }
    g_lock = sceKernelCreateSema("mvpsp_audio", 0, 1, 1, NULL);
    /* Audio runs slightly above the main thread so buffers stay filled, but
     * blocks on each output call so the renderer is never starved.  Tremor's
     * stack-allocated tables need the larger 64 KB stacks. */
    g_bgm_thid = sceKernelCreateThread("mvpsp_bgm", bgm_thread, 0x18, 0x10000,
                                       0, NULL);
    if (g_bgm_thid >= 0)
        sceKernelStartThread(g_bgm_thid, 0, NULL);
    g_se_thid = sceKernelCreateThread("mvpsp_se", se_thread, 0x18, 0x10000, 0,
                                      NULL);
    if (g_se_thid >= 0)
        sceKernelStartThread(g_se_thid, 0, NULL);
    g_bgs_thid = sceKernelCreateThread("mvpsp_bgs", bgs_thread, 0x18, 0x10000,
                                       0, NULL);
    if (g_bgs_thid >= 0)
        sceKernelStartThread(g_bgs_thid, 0, NULL);
    plat_log("audio: threads bgm=%d se=%d bgs=%d", g_bgm_thid, g_se_thid,
             g_bgs_thid);
}

void audio_shutdown(void)
{
    g_bgm_stop = 1;
    sceKernelDelayThread(100000);
    if (g_bgm_thid >= 0)
        sceKernelTerminateDeleteThread(g_bgm_thid);
    if (g_se_thid >= 0)
        sceKernelTerminateDeleteThread(g_se_thid);
    if (g_bgs_thid >= 0)
        sceKernelTerminateDeleteThread(g_bgs_thid);
}

static void request_bgm(const char *name, int volume, int loop, int me)
{
    if (!name || !name[0] || g_lock < 0)
        return;
    sceKernelWaitSema(g_lock, 1, NULL);
    snprintf(g_bgm_name, sizeof(g_bgm_name), "%s", name);
    g_bgm_vol = volume;
    g_bgm_loop = loop;
    g_bgm_me = me;
    g_bgm_req = 1;
    sceKernelSignalSema(g_lock, 1);
}

void audio_play_bgm(const char *name, int volume)
{
    request_bgm(name, volume, 1, 0);
}

void audio_play_bgs(const char *name, int volume)
{
    if (g_no_bgs || !name || !name[0] || g_lock < 0)
        return;
    sceKernelWaitSema(g_lock, 1, NULL);
    snprintf(g_bgs_name, sizeof(g_bgs_name), "%s", name);
    g_bgs_vol = volume;
    g_bgs_req = 1;
    sceKernelSignalSema(g_lock, 1);
}

void audio_stop_bgs(void)
{
    g_bgs_stop = 1;
}

void audio_stop_bgm(void)
{
    g_bgm_stop = 1;
}

void audio_play_me(const char *name, int volume)
{
    request_bgm(name, volume, 0, 1);   /* ME: audio/me, same channel, no loop */
}

void audio_play_se(const char *name, int volume)
{
    audio_play_se_pitch(name, volume, 100);
}

void audio_play_se_pitch(const char *name, int volume, int pitch)
{
    if (!name || !name[0] || g_lock < 0)
        return;
    sceKernelWaitSema(g_lock, 1, NULL);
    int next = (g_se_head + 1) % SE_QUEUE;
    int last = (g_se_head + SE_QUEUE - 1) % SE_QUEUE;
    /* The same sound twice in one tick (all-target hits) is played once. */
    int dup = g_se_head != g_se_tail && strcmp(g_se_q[last].name, name) == 0;
    if (next != g_se_tail && !dup) {
        snprintf(g_se_q[g_se_head].name, sizeof(g_se_q[0].name), "%s", name);
        g_se_q[g_se_head].vol = volume;
        g_se_q[g_se_head].pitch = pitch;
        g_se_head = next;
    }
    sceKernelSignalSema(g_lock, 1);
}

void audio_preload_soon(void)
{
    g_pre_soon = 1;
}

void audio_preload_se(const char *name)
{
    int next = (g_pre_head + 1) % 16;
    if (!name || !name[0] || g_lock < 0 || next == g_pre_tail)
        return;
    for (int i = g_pre_tail; i != g_pre_head; i = (i + 1) % 16)
        if (strcmp(g_pre_q[i], name) == 0)
            return;
    snprintf(g_pre_q[g_pre_head], sizeof(g_pre_q[0]), "%s", name);
    g_pre_head = next;
}

void audio_preload_sys(void)
{
    /* The menu sounds last: they are the ones to keep if the bank is full. */
    static const unsigned char want[] = {
        SYS_MISS, SYS_EVASION, SYS_RECOVERY, SYS_ENEMY_COLLAPSE,
        SYS_ACTOR_DAMAGE, SYS_ENEMY_DAMAGE, SYS_CANCEL, SYS_CURSOR, SYS_OK};
    for (int i = 0; i < (int)sizeof(want); i++)
        audio_preload_se(g_sys_se[want[i]].name);
}
