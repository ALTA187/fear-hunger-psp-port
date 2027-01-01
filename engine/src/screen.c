#include "screen.h"

#include <stdint.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat.h"

#define PICTURE_DIR "img/pictures"

typedef struct {
    int used;
    int id;
    char name[64];
    img_t *img;

    int origin;      /* 0 upper-left, 1 center */
    int blend;       /* 0 normal, 1 add, 2 multiply, 3 screen */

    float x, y;
    float sx, sy;    /* scale in percent */
    float opacity;   /* 0..255 */

    float tx, ty, tsx, tsy, top;
    int duration;

    int tone[4];        /* r, g, b, gray */
    int tone_target[4];
    int tone_duration;

    float angle;
    int rotation_speed;
} pic_t;

static pic_t P[MV_MAX_PICTURES];

static struct {
    mv_tone tone, tone_target;
    int tone_duration;

    int flash_r, flash_g, flash_b, flash_a;
    int flash_duration;

    int shake_power, shake_speed, shake_duration, shake, shake_dir;
} E;

static struct {
    char type[8];
    float power, target;
    int duration;
    struct {
        float ax, ay;
        int opacity;
    } sp[100];
    int n;
} W;

static char screen_dir[256];
static unsigned rng_state = 0x1F2E3D4C;

static unsigned rnd(void)
{
    rng_state = rng_state * 1103515245u + 12345u;
    return (rng_state >> 16) & 0x7FFF;
}

static int clamp255(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

/* --- pictures ----------------------------------------------------------- */

static pic_t *find_picture(int id)
{
    for (int i = 0; i < MV_MAX_PICTURES; i++)
        if (P[i].used && P[i].id == id)
            return &P[i];
    return NULL;
}

/* Small pictures of the last erased slots: the Hexen table and other event
 * menus show and erase the same ones over and over. */
#define KEEP_N 10
#define KEEP_PIXELS 65536
static struct { char name[sizeof(((pic_t *)0)->name)]; img_t *img; } g_keep[KEEP_N];
static int g_keep_at;

static void picture_keep(pic_t *p)
{
    if (p->img->w * p->img->h > KEEP_PIXELS || !p->name[0]) {
        img_free(p->img);
        return;
    }
    if (g_keep[g_keep_at].img)
        img_free(g_keep[g_keep_at].img);
    memcpy(g_keep[g_keep_at].name, p->name, sizeof(p->name));
    g_keep[g_keep_at].img = p->img;
    g_keep_at = (g_keep_at + 1) % KEEP_N;
}

static img_t *picture_kept(const char *name)
{
    for (int i = 0; i < KEEP_N; i++)
        if (g_keep[i].img && !strcmp(g_keep[i].name, name)) {
            img_t *im = g_keep[i].img;
            g_keep[i].img = NULL;
            return im;
        }
    return NULL;
}

static void free_picture(pic_t *p)
{
    if (p->img) {
        picture_keep(p);
        p->img = NULL;
    }
    p->used = 0;
}

static void load_picture_image(pic_t *p)
{
    if (!p->name[0] || p->img)
        return;
    if ((p->img = picture_kept(p->name)) != NULL)
        return;
    char path[512];
    snprintf(path, sizeof(path), "%s/%s/%s.png", screen_dir, PICTURE_DIR,
             p->name);
    if (img_load_png(&p->img, path) < 0) {
        plat_log("picture %d: cannot load %s", p->id, path);
        p->img = NULL;
    } else {
        plat_log("picture %d: %s %dx%d", p->id, p->name, p->img->w, p->img->h);
    }
}

void screen_show_picture(int id, const char *name, int origin, int x, int y,
                         int scale_x, int scale_y, int opacity, int blend)
{
    if (id < 1)
        return;
    pic_t *p = find_picture(id);
    if (!p) {
        for (int i = 0; i < MV_MAX_PICTURES; i++) {
            if (!P[i].used) {
                p = &P[i];
                memset(p, 0, sizeof(*p));
                p->used = 1;
                p->id = id;
                break;
            }
        }
    }
    if (!p)
        return;
    img_t *same = NULL;                 /* shown again: no need to load it */
    if (p->img && name && !strcmp(p->name, name)) {
        same = p->img;
        p->img = NULL;
    }
    free_picture(p);
    p->img = same;
    p->used = 1;
    p->id = id;
    snprintf(p->name, sizeof(p->name), "%s", name ? name : "");
    p->origin = origin ? 1 : 0;
    p->blend = blend;
    p->x = p->tx = x;
    p->y = p->ty = y;
    p->sx = p->tsx = scale_x ? scale_x : 100;
    p->sy = p->tsy = scale_y ? scale_y : 100;
    p->opacity = p->top = opacity;
    p->duration = 0;
    p->tone[0] = p->tone[1] = p->tone[2] = p->tone[3] = 0;
    p->tone_target[0] = p->tone_target[1] = p->tone_target[2] =
        p->tone_target[3] = 0;
    p->tone_duration = 0;
    p->angle = 0;
    p->rotation_speed = 0;
    load_picture_image(p);
}

void screen_move_picture(int id, int origin, int x, int y, int scale_x,
                         int scale_y, int opacity, int blend, int duration)
{
    pic_t *p = find_picture(id);
    if (!p)
        return;
    p->origin = origin ? 1 : 0;
    p->blend = blend;
    p->tx = x;
    p->ty = y;
    p->tsx = scale_x ? scale_x : 100;
    p->tsy = scale_y ? scale_y : 100;
    p->top = opacity;
    p->duration = duration > 0 ? duration : 0;
    if (p->duration == 0) {
        p->x = p->tx;
        p->y = p->ty;
        p->sx = p->tsx;
        p->sy = p->tsy;
        p->opacity = p->top;
    }
}

void screen_rotate_picture(int id, int speed)
{
    pic_t *p = find_picture(id);
    if (p)
        p->rotation_speed = speed;
}

void screen_tint_picture(int id, const mv_tone *tone, int duration)
{
    pic_t *p = find_picture(id);
    if (!p)
        return;
    p->tone_target[0] = tone->r;
    p->tone_target[1] = tone->g;
    p->tone_target[2] = tone->b;
    p->tone_target[3] = tone->gray;
    p->tone_duration = duration > 0 ? duration : 0;
    if (p->tone_duration == 0) {
        for (int i = 0; i < 4; i++)
            p->tone[i] = p->tone_target[i];
    }
}

void screen_erase_picture(int id)
{
    pic_t *p = find_picture(id);
    if (p)
        free_picture(p);
}

int screen_picture_moving(int id)
{
    pic_t *p = find_picture(id);
    return p && p->duration > 0;
}

static void apply_tone_pixel(unsigned char *d, int tr, int tg, int tb, int gray)
{
    int r = clamp255(d[0] + tr);
    int g = clamp255(d[1] + tg);
    int b = clamp255(d[2] + tb);
    if (gray > 0) {
        int luma = (r * 77 + g * 150 + b * 29) >> 8;
        int k = 255 - gray;
        r = luma + ((r - luma) * k) / 255;
        g = luma + ((g - luma) * k) / 255;
        b = luma + ((b - luma) * k) / 255;
    }
    d[0] = (unsigned char)clamp255(r);
    d[1] = (unsigned char)clamp255(g);
    d[2] = (unsigned char)clamp255(b);
}

/* Draws one picture with scale, rotation, opacity, blend and tone. */
static int clip_on, clip[4];             /* screen_draw_pictures_in() */

static void draw_picture(img_t *dst, const pic_t *p)
{
    if (!p->img || p->opacity <= 0.5)
        return;
    float w = p->img->w * p->sx / 100.0f;
    float h = p->img->h * p->sy / 100.0f;
    if (w < 1 || h < 1)
        return;

    /* The images are already 272/624 of their size; the picture area is
     * centred on the wider PSP screen. */
    float ox = p->x * (272 / 624.0f) + 62, oy = p->y * (272 / 624.0f);
    float left = p->origin ? ox - w / 2.0f : ox;
    float top = p->origin ? oy - h / 2.0f : oy;
    float cx = left + w / 2.0f;
    float cy = top + h / 2.0f;

    float rad = p->angle * 3.14159265f / 180.0f;
    float ca = cosf(rad), sa = sinf(rad);
    int rotated = p->angle != 0.0f;
    float hw = w / 2.0f, hh = h / 2.0f;
    float rw = fabsf(hw * ca) + fabsf(hh * sa);
    float rh = fabsf(hw * sa) + fabsf(hh * ca);
    int x0 = (int)floorf(cx - rw);
    int y0 = (int)floorf(cy - rh);
    int x1 = (int)ceilf(cx + rw);
    int y1 = (int)ceilf(cy + rh);
    if (x1 < 0 || y1 < 0 || x0 >= dst->w || y0 >= dst->h)
        return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > dst->w) x1 = dst->w;
    if (y1 > dst->h) y1 = dst->h;
    if (clip_on) {
        if (x0 < clip[0]) x0 = clip[0];
        if (y0 < clip[1]) y0 = clip[1];
        if (x1 > clip[2]) x1 = clip[2];
        if (y1 > clip[3]) y1 = clip[3];
        if (x0 >= x1 || y0 >= y1)
            return;
    }

    int op = (int)(p->opacity + 0.5f);
    const unsigned char *src = p->img->px;
    int sw = p->img->w, sh = p->img->h;
    float step_x = (float)sw / w;
    float step_y = (float)sh / h;

    /* fast path: no rotation, picture tone or special blend */
    if (!rotated && p->blend == 0 && dst->w <= 512 &&
        !(p->tone[0] | p->tone[1] | p->tone[2] | p->tone[3])) {
        static short col[512];
        int n = 0, first = x0;
        for (int x = x0; x < x1; x++) {
            float px = (float)x + 0.5f - left;
            if (px < 0 || px >= w) {
                if (n == 0)
                    first = x + 1;
                continue;
            }
            int sx = (int)(px * step_x);
            col[n++] = (short)(sx >= sw ? sw - 1 : sx);
        }
        for (int y = y0; y < y1; y++) {
            float py = (float)y + 0.5f - top;
            if (py < 0 || py >= h)
                continue;
            int sy = (int)(py * step_y);
            if (sy >= sh)
                sy = sh - 1;
            const uint32_t *row = (const uint32_t *)(const void *)src +
                                  (size_t)sy * sw;
            uint32_t *d = (uint32_t *)(void *)dst->px + (size_t)y * dst->w + first;
            for (int i = 0; i < n; i++, d++) {
                uint32_t c = row[col[i]];
                uint32_t a = c >> 24;
                if (!a)
                    continue;
                if (op < 255)
                    a = a * (uint32_t)op / 255;
                if (a >= 255) {
                    *d = c;
                    continue;
                }
                a += a >> 7;            /* 0..256, two channels at a time */
                uint32_t b = *d, k = 256 - a;
                uint32_t rb = ((c & 0xFF00FFu) * a + (b & 0xFF00FFu) * k) >> 8;
                uint32_t gg = ((c >> 8 & 0xFFu) * a + (b >> 8 & 0xFFu) * k);
                *d = 0xFF000000u | (rb & 0xFF00FFu) | (gg & 0xFF00u);
            }
        }
        return;
    }

    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            float u = (float)x + 0.5f - cx;
            float v = (float)y + 0.5f - cy;
            float lu = u, lv = v;
            if (rotated) {
                lu = u * ca + v * sa;
                lv = -u * sa + v * ca;
            }
            /* local coordinates inside the scaled picture */
            float px = lu + hw;
            float py = lv + hh;
            if (px < 0 || py < 0 || px >= w || py >= h)
                continue;
            int sx = (int)(px * step_x);
            int sy = (int)(py * step_y);
            if (sx < 0) sx = 0;
            if (sx >= sw) sx = sw - 1;
            if (sy < 0) sy = 0;
            if (sy >= sh) sy = sh - 1;
            const unsigned char *s = src + ((size_t)sy * sw + sx) * 4;
            int a = s[3] * op / 255;
            if (a <= 0)
                continue;
            int sr = s[0], sg = s[1], sb = s[2];
            if (p->tone[0] || p->tone[1] || p->tone[2] || p->tone[3]) {
                unsigned char tmp[3] = {(unsigned char)sr, (unsigned char)sg,
                                        (unsigned char)sb};
                apply_tone_pixel(tmp, p->tone[0], p->tone[1], p->tone[2],
                                 p->tone[3]);
                sr = tmp[0];
                sg = tmp[1];
                sb = tmp[2];
            }
            unsigned char *d = dst->px + ((size_t)y * dst->w + x) * 4;
            if (p->blend == 1) {
                d[0] = (unsigned char)clamp255(d[0] + sr * a / 255);
                d[1] = (unsigned char)clamp255(d[1] + sg * a / 255);
                d[2] = (unsigned char)clamp255(d[2] + sb * a / 255);
            } else if (p->blend == 2) {
                d[0] = (unsigned char)((d[0] * (255 - a) + d[0] * sr * a / 255) / 255);
                d[1] = (unsigned char)((d[1] * (255 - a) + d[1] * sg * a / 255) / 255);
                d[2] = (unsigned char)((d[2] * (255 - a) + d[2] * sb * a / 255) / 255);
            } else if (p->blend == 3) {
                d[0] = (unsigned char)clamp255(d[0] + (255 - d[0]) * sr * a / 65025);
                d[1] = (unsigned char)clamp255(d[1] + (255 - d[1]) * sg * a / 65025);
                d[2] = (unsigned char)clamp255(d[2] + (255 - d[2]) * sb * a / 65025);
            } else {
                d[0] = (unsigned char)((sr * a + d[0] * (255 - a)) / 255);
                d[1] = (unsigned char)((sg * a + d[1] * (255 - a)) / 255);
                d[2] = (unsigned char)((sb * a + d[2] * (255 - a)) / 255);
            }
        }
    }
}

int screen_has_pictures(void)
{
    for (int i = 0; i < MV_MAX_PICTURES; i++)
        if (P[i].used && P[i].img && P[i].opacity > 0.5f)
            return 1;
    return 0;
}

unsigned screen_pictures_key(void)
{
    unsigned h = 2166136261u;
    if (!screen_has_pictures())
        return 0;
    for (int i = 0; i < MV_MAX_PICTURES; i++) {
        const unsigned *w = (const unsigned *)(const void *)&P[i];
        for (unsigned k = 0; P[i].used && k < sizeof(P[i]) / 4; k++)
            h = (h ^ w[k]) * 16777619u;
        h += (unsigned)P[i].used;
    }
    return h ? h : 1;
}

/* How much of the 4:3 picture area is hidden by p: 0 or its opacity. */
static int picture_covers(const pic_t *p)
{
    if (!p->img || p->opacity <= 0.5f || p->blend || p->angle != 0)
        return 0;
    float w = p->img->w * p->sx / 100, h = p->img->h * p->sy / 100;
    float x = p->x * (272 / 624.0f), y = p->y * (272 / 624.0f);
    if (p->origin) {
        x -= w / 2;
        y -= h / 2;
    }
    /* The whole width and at least half of the height (the intro's landscape
     * leaves the top to the map's parallax). */
    float top = y > 0 ? y : 0, end = y + h < 272 ? y + h : 272;
    if (x > 2 || x + w < 352 || end - top < 136)
        return 0;
    /* How opaque the sides are; a landscape is looked at below its skyline. */
    int row = y <= 2 && y + h >= 270 ? p->img->h / 2 : p->img->h * 3 / 4;
    const unsigned char *m = p->img->px + (size_t)row * p->img->w * 4;
    int l = m[2 * 4 + 3], r = m[(p->img->w - 3) * 4 + 3];
    return (int)(p->opacity * (l < r ? l : r) / 255);
}

int screen_small_pictures(int dst_w, int dst_h, int *x0, int *y0, int *x1, int *y1)
{
    int ax = dst_w, ay = dst_h, bx = 0, by = 0;
    for (int i = 0; i < MV_MAX_PICTURES; i++) {
        const pic_t *p = &P[i];
        if (!p->used || !p->img || p->opacity <= 0.5f)
            continue;
        if (picture_covers(p))
            return 0;           /* it brings black bars with it */
        /* the same placing as draw_picture(); a turned one by its diagonal */
        float w = p->img->w * p->sx / 100.0f, h = p->img->h * p->sy / 100.0f;
        float cx = p->x * (272 / 624.0f) + 62 + (p->origin ? 0 : w / 2.0f);
        float cy = p->y * (272 / 624.0f) + (p->origin ? 0 : h / 2.0f);
        float rw = p->angle != 0.0f ? (fabsf(w) + fabsf(h)) / 2 : w / 2.0f;
        float rh = p->angle != 0.0f ? (fabsf(w) + fabsf(h)) / 2 : h / 2.0f;
        int l = (int)floorf(cx - rw), t = (int)floorf(cy - rh);
        int r = (int)ceilf(cx + rw), b = (int)ceilf(cy + rh);
        if (l < ax) ax = l;
        if (t < ay) ay = t;
        if (r > bx) bx = r;
        if (b > by) by = b;
    }
    if (ax < 0) ax = 0;
    if (ay < 0) ay = 0;
    if (bx > dst_w) bx = dst_w;
    if (by > dst_h) by = dst_h;
    if (bx <= ax || by <= ay) {             /* all of them off the screen */
        ax = ay = bx = by = 0;
    }
    if ((bx - ax) * (by - ay) > dst_w * dst_h / 4)
        return 0;
    *x0 = ax;
    *y0 = ay;
    *x1 = bx;
    *y1 = by;
    return 1;
}

/* How black the pictures make the sides, 0..256. */
static int side_bars(void)
{
    static int bars;            /* the sides are black already */
    int pillar = 0, wide = 0;
    /* Sprite children are drawn in picture-id order. */
    for (int id = 1; id <= MV_MAX_PICTURES; id++) {
        pic_t *p = find_picture(id);
        if (!p)
            continue;
        int c = picture_covers(p);
        if (c > pillar)
            pillar = c;
        /* Two wide pictures at once (ending E slides two half transparent ones
         * over each other) keep the bars that an opaque one brought. */
        if (p->img && p->opacity > 0.5f &&
            p->img->w * p->sx >= 35200 && p->img->h * p->sy >= 13600)
            wide++;
    }
    if (pillar >= 200)
        bars = 1;
    else if (wide < 2)
        bars = 0;
    if (bars && wide >= 2)
        pillar = 255;
    return pillar + (pillar >> 7);
}

void screen_draw_pictures_in(img_t *dst, int x0, int y0, int x1, int y1)
{
    clip_on = 1;
    clip[0] = x0;
    clip[1] = y0;
    clip[2] = x1;
    clip[3] = y1;
    for (int id = 1; id <= MV_MAX_PICTURES; id++) {
        pic_t *p = find_picture(id);
        if (p)
            draw_picture(dst, p);
    }
    clip_on = 0;
    int black = side_bars();
    if (!black)
        return;
    /* A full-screen picture is 4:3: black bars hide the map beside it. */
    unsigned k = 256 - (unsigned)black;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            if (x >= 62 && x < 418) {
                x = 417;
                continue;
            }
            unsigned char *d = dst->px + ((size_t)y * dst->w + x) * 4;
            d[0] = (unsigned char)(d[0] * k >> 8);
            d[1] = (unsigned char)(d[1] * k >> 8);
            d[2] = (unsigned char)(d[2] * k >> 8);
        }
}

void screen_draw_pictures(img_t *dst)
{
    screen_draw_pictures_in(dst, 0, 0, dst->w, dst->h);
}

/* Which pixels first..last+1 of n have their middle inside at..at + size. */
static void pixel_span(float at, float size, int n, short *first, short *end)
{
    int a = (int)ceilf(at - 0.5f), b = (int)ceilf(at + size - 0.5f);
    *first = (short)(a < 0 ? 0 : a > n ? n : a);
    *end = (short)(b < 0 ? 0 : b > n ? n : b);
}

int screen_gpu_pictures(plat_pic *out, int max, int *bars)
{
    int n = 0;
    for (int id = 1; id <= MV_MAX_PICTURES; id++) {
        pic_t *p = find_picture(id);
        if (!p || !p->img || p->opacity <= 0.5f)
            continue;
        if (p->blend || p->angle != 0.0f || p->tone[0] || p->tone[1] || p->tone[2] ||
            p->tone[3] || p->img->h > 512 || p->img->w > 1024)
            return -1;
        /* the same placing as draw_picture() */
        img_t *im = p->img;
        float w = im->w * p->sx / 100.0f, h = im->h * p->sy / 100.0f;
        if (w < 1 || h < 1)
            continue;
        float ox = p->x * (272 / 624.0f) + 62, oy = p->y * (272 / 624.0f);
        float left = p->origin ? ox - w / 2.0f : ox;
        float top = p->origin ? oy - h / 2.0f : oy;
        plat_pic q;
        pixel_span(left, w, 480, &q.x0, &q.x1);
        pixel_span(top, h, 272, &q.y0, &q.y1);
        if (q.x0 >= q.x1 || q.y0 >= q.y1)
            continue;
        if (n == max)
            return -1;
        q.w = im->w;
        q.h = im->h;
        q.stride = (im->w + 3) & ~3;
        if ((im->w & 3) || ((uintptr_t)im->px & 15)) {
            if (!im->px4 && (im->px4 = plat_alloc((size_t)q.stride * im->h * 4)) != NULL)
                for (int y = 0; y < im->h; y++) {
                    memcpy(im->px4 + (size_t)y * q.stride * 4,
                           im->px + (size_t)y * im->w * 4, (size_t)im->w * 4);
                    memset(im->px4 + ((size_t)y * q.stride + im->w) * 4, 0,
                           (size_t)(q.stride - im->w) * 4);
                }
            if (!im->px4 || ((uintptr_t)im->px4 & 15))
                return -1;
            q.px = im->px4;
        } else {
            q.px = im->px;
        }
        q.du = (float)im->w / w;
        q.dv = (float)im->h / h;
        /* A little to the right: centred pictures are often sampled exactly
         * between two texels, where draw_picture() takes the second. */
        q.u = ((float)q.x0 - left) * q.du + 0.02f;
        q.v = ((float)q.y0 - top) * q.dv + 0.02f;
        q.alpha = (int)(p->opacity + 0.5f);
        if (q.alpha > 255)
            q.alpha = 255;
        out[n++] = q;
    }
    *bars = side_bars();
    return n;
}

/* --- weather ------------------------------------------------------------ */

static void weather_add(void)
{
    if (W.n >= 100)
        return;
    W.sp[W.n].ax = (float)(rnd() % 680) - 100;
    W.sp[W.n].ay = (float)(rnd() % 572) - 200;
    W.sp[W.n].opacity = 160 + (int)(rnd() % 60);
    W.n++;
}

static void weather_update(void)
{
    if (W.duration > 0) {
        int d = W.duration;
        W.power = (W.power * (d - 1) + W.target) / d;
        W.duration--;
        if (W.duration == 0 && W.target == 0)
            snprintf(W.type, sizeof(W.type), "none");
    }
    int maxn = (int)(W.power * 10);
    if (maxn > 100)
        maxn = 100;
    while (W.n < maxn)
        weather_add();
    if (W.n > maxn)
        W.n = maxn;

    for (int i = 0; i < W.n; i++) {
        if (strcmp(W.type, "rain") == 0) {
            W.sp[i].ax -= 6.0f * sinf(3.14159265f / 16.0f);
            W.sp[i].ay += 6.0f * cosf(3.14159265f / 16.0f);
            W.sp[i].opacity -= 6;
        } else if (strcmp(W.type, "storm") == 0) {
            W.sp[i].ax -= 8.0f * sinf(3.14159265f / 8.0f);
            W.sp[i].ay += 8.0f * cosf(3.14159265f / 8.0f);
            W.sp[i].opacity -= 8;
        } else if (strcmp(W.type, "snow") == 0) {
            W.sp[i].ax -= 3.0f * sinf(3.14159265f / 16.0f);
            W.sp[i].ay += 3.0f * cosf(3.14159265f / 16.0f);
            W.sp[i].opacity -= 3;
        }
        if (W.sp[i].opacity < 40) {
            W.sp[i].ax = (float)(rnd() % 680) - 100;
            W.sp[i].ay = (float)(rnd() % 572) - 200;
            W.sp[i].opacity = 160 + (int)(rnd() % 60);
        }
    }
}

void screen_change_weather(const char *type, int power, int duration)
{
    if (power < 0)
        power = 0;
    if (power > 9)
        power = 9;
    if ((type && strcmp(type, "none") != 0) || duration == 0)
        snprintf(W.type, sizeof(W.type), "%s", type ? type : "none");
    W.target = (type && strcmp(type, "none") != 0) ? power : 0;
    W.duration = duration > 0 ? duration : 0;
    if (W.duration == 0)
        W.power = W.target;
    plat_log("screen: weather %s power %d in %d", W.type, (int)W.target,
             duration);
}

int screen_weather_busy(void)
{
    return W.duration > 0;
}

static unsigned char white_tab[256][256];
static unsigned char white_ready[256];

/* dst -> dst blended with white at alpha a, as a 256-entry lookup table. */
static const unsigned char *white_row(int a)
{
    if (a <= 0)
        a = 0;
    if (a > 255)
        a = 255;
    if (!white_ready[a]) {
        for (int d = 0; d < 256; d++)
            white_tab[a][d] = (unsigned char)((255 * a + d * (255 - a)) / 255);
        white_ready[a] = 1;
    }
    return white_tab[a];
}

enum { SH_RAIN, SH_STORM, SH_SNOW, SH_COUNT };
static short shape_off[SH_COUNT][512][2];
static unsigned short shape_n[SH_COUNT];
static int shapes_ready;

static void add_shape_point(int s, int x, int y)
{
    if (shape_n[s] < 512) {
        shape_off[s][shape_n[s]][0] = (short)x;
        shape_off[s][shape_n[s]][1] = (short)y;
        shape_n[s]++;
    }
}

static void build_shapes(void)
{
    if (shapes_ready)
        return;
    shapes_ready = 1;

    /* rain: (0,0) -> (-12,59), 1 px */
    {
        int dx = -12, dy = 59, n = 59;
        for (int i = 0; i <= n; i++)
            add_shape_point(SH_RAIN, dx * i / n, dy * i / n);
    }
    /* storm: (0,0) -> (-38,92), 2 px thick */
    {
        int dx = -38, dy = 92, n = 92;
        for (int i = 0; i <= n; i++) {
            int x = dx * i / n, y = dy * i / n;
            for (int oy = 0; oy < 2; oy++)
                for (int ox = 0; ox < 2; ox++)
                    add_shape_point(SH_STORM, x + ox, y + oy);
        }
    }
    /* snow: 9x9 disc */
    for (int y = -4; y <= 4; y++)
        for (int x = -4; x <= 4; x++)
            if (x * x + y * y <= 16)
                add_shape_point(SH_SNOW, x, y);
}

static void draw_shape(img_t *dst, int shape, int x, int y, int alpha)
{
    if (alpha <= 0)
        return;
    const unsigned char *tab = white_row(alpha);
    const short (*off)[2] = shape_off[shape];
    int n = shape_n[shape];
    for (int i = 0; i < n; i++) {
        int tx = x + off[i][0], ty = y + off[i][1];
        if (tx < 0 || ty < 0 || tx >= dst->w || ty >= dst->h)
            continue;
        unsigned char *d = dst->px + ((size_t)ty * dst->w + tx) * 4;
        d[0] = tab[d[0]];
        d[1] = tab[d[1]];
        d[2] = tab[d[2]];
    }
}

const unsigned char *screen_weather_dim_table(int *dim)
{
    static unsigned char tab[256];
    static int last = -1;
    int d = (int)(W.power * 6);
    if (d > 255)
        d = 255;
    if (d < 0)
        d = 0;
    if (dim)
        *dim = d;
    if (d != last) {
        for (int i = 0; i < 256; i++)
            tab[i] = (unsigned char)((80 * d + i * (255 - d)) / 255);
        last = d;
    }
    return tab;
}

void screen_draw_weather(img_t *dst)
{
    if (W.power <= 0.01 && W.n == 0)
        return;
    build_shapes();

    int shape;
    if (strcmp(W.type, "rain") == 0)
        shape = SH_RAIN;
    else if (strcmp(W.type, "storm") == 0)
        shape = SH_STORM;
    else if (strcmp(W.type, "snow") == 0)
        shape = SH_SNOW;
    else
        return;

    for (int i = 0; i < W.n; i++)
        draw_shape(dst, shape, (int)W.sp[i].ax, (int)W.sp[i].ay,
                   W.sp[i].opacity);
}

/* --- screen tone / flash / shake ---------------------------------------- */

void screen_start_tint(const mv_tone *tone, int duration)
{
    E.tone_target = *tone;
    E.tone_duration = duration > 0 ? duration : 0;
    if (E.tone_duration == 0)
        E.tone = *tone;
    /* Background events set the same tone every second: log changes only. */
    static mv_tone logged;
    static int any;
    if (!any || tone->r != logged.r || tone->g != logged.g ||
        tone->b != logged.b || tone->gray != logged.gray)
        plat_log("screen: tint %d,%d,%d gray %d in %d", tone->r, tone->g,
                 tone->b, tone->gray, duration);
    logged = *tone;
    any = 1;
}

void screen_set_tone(const mv_tone *tone)
{
    E.tone = E.tone_target = *tone;
    E.tone_duration = 0;
}

void screen_start_flash(int r, int g, int b, int a, int duration)
{
    E.flash_r = r;
    E.flash_g = g;
    E.flash_b = b;
    E.flash_a = a;
    E.flash_duration = duration > 0 ? duration : 0;
    if (E.flash_duration == 0)
        E.flash_a = 0;
    plat_log("screen: flash %d,%d,%d,%d in %d", r, g, b, a, duration);
}

void screen_start_shake(int power, int speed, int duration)
{
    E.shake_power = power;
    E.shake_speed = speed;
    E.shake_duration = duration > 0 ? duration : 0;
    E.shake = 0;
    E.shake_dir = 1;
    plat_log("screen: shake power %d speed %d in %d", power, speed, duration);
}

int screen_effect_busy(void)
{
    return E.tone_duration > 0 || E.flash_duration > 0 ||
           E.shake_duration > 0;
}

int screen_tone_is_black(void)
{
    return E.tone.r <= -255 && E.tone.g <= -255 && E.tone.b <= -255 &&
           E.tone.gray == 0;
}

/* MV's WebGL ToneFilter: saturate, then add the tone.  Every output channel is
 * a weighted sum of the inputs, so three tables hold the packed contributions
 * (10-bit fields, 8.2 fixed point) and three more add the tone and clamp. */
static uint32_t tone_mix[3][256];
static unsigned char tone_out[3][1024];

static void tone_tables(void)
{
    static mv_tone built;
    static int ready;
    if (ready && memcmp(&built, &E.tone, sizeof(built)) == 0)
        return;
    built = E.tone;
    ready = 1;
    static const float LUM[3] = {0.213f, 0.715f, 0.072f};
    int add[3] = {E.tone.r, E.tone.g, E.tone.b};
    float keep = 1.0f - E.tone.gray / 255.0f;
    for (int c = 0; c < 3; c++) {
        for (int i = 0; i < 256; i++) {
            float l = LUM[c] * (1.0f - keep) * i * 4.0f;
            uint32_t own = (uint32_t)(l + keep * i * 4.0f + 0.3f);
            uint32_t other = (uint32_t)(l + 0.3f);
            tone_mix[c][i] = (c == 0 ? own : other) |
                             ((c == 1 ? own : other) << 11) |
                             ((c == 2 ? own : other) << 22);
        }
        for (int i = 0; i < 1024; i++)
            tone_out[c][i] = (unsigned char)clamp255((i + 2) / 4 + add[c]);
    }
}

#define LUT_SLICE 8192
static uint16_t tone_lut[2][65536];

const unsigned short *screen_tone_lut(void)
{
    static mv_tone done, target;    /* tone of the finished / unfinished one */
    static int cur, next = -1, ready;
    if (!E.tone.r && !E.tone.g && !E.tone.b && !E.tone.gray)
        return NULL;
    if (ready && next < 0 && memcmp(&done, &E.tone, sizeof(done)) == 0)
        return tone_lut[cur];
    if (next < 0 || memcmp(&target, &E.tone, sizeof(target)) != 0) {
        target = E.tone;
        next = 0;
    }
    int step = LUT_SLICE;
    if (!ready || abs(done.r - target.r) > 6 || abs(done.g - target.g) > 6 ||
        abs(done.b - target.b) > 6 || abs(done.gray - target.gray) > 6)
        step = 65536;
    tone_tables();
    uint16_t *lut = tone_lut[!cur];
    for (int end = next + step < 65536 ? next + step : 65536; next < end;
         next++) {
        unsigned r = next & 31, g = (next >> 5) & 63, b = next >> 11;
        uint32_t t = tone_mix[0][r << 3 | r >> 2] + tone_mix[1][g << 2 | g >> 4] +
                     tone_mix[2][b << 3 | b >> 2];
        lut[next] = (uint16_t)((tone_out[0][t & 0x3FF] >> 3) |
                               (tone_out[1][(t >> 11) & 0x3FF] >> 2) << 5 |
                               (tone_out[2][t >> 22] >> 3) << 11);
    }
    if (next >= 65536) {
        cur = !cur;
        done = target;
        ready = 1;
        next = -1;
    }
    return tone_lut[cur];
}

/* The tone as three offsets; 0 when it also takes colour away (gray). */
int screen_tone_plain(int rgb[3])
{
    rgb[0] = E.tone.r;
    rgb[1] = E.tone.g;
    rgb[2] = E.tone.b;
    return E.tone.gray == 0;
}

int screen_has_weather(void)
{
    return W.power > 0.01 || W.n != 0;
}

unsigned screen_tone_key(void)
{
    if (!E.tone.r && !E.tone.g && !E.tone.b && !E.tone.gray)
        return 0;
    return 0x80000000u ^ ((unsigned)(E.tone.r & 511) |
                          (unsigned)(E.tone.g & 511) << 9 |
                          (unsigned)(E.tone.b & 511) << 18) ^
           (unsigned)E.tone.gray << 23;
}

void screen_apply_tone_additive(unsigned char *rgba, int pixels)
{
    int gray = E.tone.gray;
    if (gray <= 0)
        return;
    for (int i = 0; i < pixels; i++, rgba += 4) {
        int l = (rgba[0] * 54 + rgba[1] * 183 + rgba[2] * 19) >> 8;
        for (int c = 0; c < 3; c++)
            rgba[c] = (unsigned char)((l * gray + rgba[c] * (255 - gray)) / 255);
    }
}

void screen_apply_tone(unsigned char *rgba, int pixels)
{
    if (!E.tone.r && !E.tone.g && !E.tone.b && !E.tone.gray)
        return;
    tone_tables();
    uint32_t *p = (uint32_t *)(void *)rgba, *end = p + pixels;
    uint32_t last = *p & 0xFFFFFFu, res = 0;
    int have = 0;
    for (; p < end; p++) {
        uint32_t v = *p, rgb = v & 0xFFFFFFu;
        if (rgb != last || !have) {     /* flat areas repeat their colour */
            uint32_t t = tone_mix[0][v & 0xFF] + tone_mix[1][(v >> 8) & 0xFF] +
                         tone_mix[2][(v >> 16) & 0xFF];
            res = tone_out[0][t & 0x3FF] |
                  ((uint32_t)tone_out[1][(t >> 11) & 0x3FF] << 8) |
                  ((uint32_t)tone_out[2][t >> 22] << 16);
            last = rgb;
            have = 1;
        }
        *p = res | (v & 0xFF000000u);
    }
}

/* Same, but leaves a rectangle (the message/menu window) untouched, like
 * MV's separate window layer above the screen tone. */
void screen_apply_tone_rect(unsigned char *rgba, int w, int h, int x0, int y0,
                            int x1, int y1)
{
    if (!E.tone.r && !E.tone.g && !E.tone.b && !E.tone.gray)
        return;
    for (int y = 0; y < h; y++) {
        int in_y = y >= y0 && y < y1;
        for (int x = 0; x < w; x++) {
            if (in_y && x >= x0 && x < x1)
                continue;
            apply_tone_pixel(rgba + ((size_t)y * w + x) * 4, E.tone.r,
                             E.tone.g, E.tone.b, E.tone.gray);
        }
    }
}

void screen_flash_rgba(int *r, int *g, int *b, int *a)
{
    *r = E.flash_r;
    *g = E.flash_g;
    *b = E.flash_b;
    *a = E.flash_a;
}

int screen_shake_x(void)
{
    return E.shake;
}

/* --- per-frame update --------------------------------------------------- */

static void update_pictures(void)
{
    for (int i = 0; i < MV_MAX_PICTURES; i++) {
        pic_t *p = &P[i];
        if (!p->used)
            continue;
        if (p->duration > 0) {
            int d = p->duration;
            p->x = (p->x * (float)(d - 1) + p->tx) / (float)d;
            p->y = (p->y * (float)(d - 1) + p->ty) / (float)d;
            p->sx = (p->sx * (float)(d - 1) + p->tsx) / (float)d;
            p->sy = (p->sy * (float)(d - 1) + p->tsy) / (float)d;
            p->opacity = (p->opacity * (float)(d - 1) + p->top) / (float)d;
            p->duration--;
        }
        if (p->tone_duration > 0) {
            int d = p->tone_duration;
            for (int k = 0; k < 4; k++)
                p->tone[k] = (p->tone[k] * (d - 1) + p->tone_target[k]) / d;
            p->tone_duration--;
        }
        if (p->rotation_speed > 0)
            p->angle += (float)p->rotation_speed / 2.0f;
    }
}

static void update_tone(void)
{
    if (E.tone_duration <= 0)
        return;
    int d = E.tone_duration;
    E.tone.r = (E.tone.r * (d - 1) + E.tone_target.r) / d;
    E.tone.g = (E.tone.g * (d - 1) + E.tone_target.g) / d;
    E.tone.b = (E.tone.b * (d - 1) + E.tone_target.b) / d;
    E.tone.gray = (E.tone.gray * (d - 1) + E.tone_target.gray) / d;
    E.tone_duration--;
}

static void update_flash(void)
{
    if (E.flash_duration <= 0)
        return;
    int d = E.flash_duration;
    E.flash_a = E.flash_a * (d - 1) / d;
    E.flash_duration--;
    if (E.flash_duration == 0)
        E.flash_a = 0;
}

static void update_shake(void)
{
    if (E.shake_duration > 0 || E.shake != 0) {
        int delta = E.shake_power * E.shake_speed * E.shake_dir / 10;
        if (E.shake_duration <= 1 && E.shake * (E.shake + delta) < 0)
            E.shake = 0;
        else
            E.shake += delta;
        if (E.shake > E.shake_power * 2)
            E.shake_dir = -1;
        if (E.shake < -E.shake_power * 2)
            E.shake_dir = 1;
        E.shake_duration--;
    }
}

void screen_update(void)
{
    update_pictures();
    update_tone();
    update_flash();
    update_shake();
    weather_update();
}

/* --- lifecycle ---------------------------------------------------------- */

void screen_init(const char *game_dir)
{
    memset(P, 0, sizeof(P));
    memset(&E, 0, sizeof(E));
    memset(&W, 0, sizeof(W));
    snprintf(W.type, sizeof(W.type), "none");
    snprintf(screen_dir, sizeof(screen_dir), "%s", game_dir ? game_dir : ".");
}

void screen_free(void)
{
    for (int i = 0; i < MV_MAX_PICTURES; i++)
        if (P[i].used)
            free_picture(&P[i]);
}

/* Pictures, tone and weather for the save file (Game_Screen). */
int screen_save(FILE *f)
{
    int head[3] = {(int)sizeof(P), (int)sizeof(E), (int)sizeof(W)};
    int ok = fwrite(head, sizeof(head), 1, f) == 1;
    for (int i = 0; i < MV_MAX_PICTURES; i++) {
        pic_t copy = P[i];
        copy.img = NULL;
        ok &= fwrite(&copy, sizeof(copy), 1, f) == 1;
    }
    ok &= fwrite(&E, sizeof(E), 1, f) == 1 && fwrite(&W, sizeof(W), 1, f) == 1;
    return ok ? 0 : -1;
}

int screen_load(FILE *f)
{
    int head[3];
    if (fread(head, sizeof(head), 1, f) != 1 || head[0] != (int)sizeof(P) ||
        head[1] != (int)sizeof(E) || head[2] != (int)sizeof(W))
        return -1;
    for (int i = 0; i < MV_MAX_PICTURES; i++)
        free_picture(&P[i]);
    if (fread(P, sizeof(P), 1, f) != 1 || fread(&E, sizeof(E), 1, f) != 1 ||
        fread(&W, sizeof(W), 1, f) != 1) {
        memset(P, 0, sizeof(P));
        return -1;
    }
    for (int i = 0; i < MV_MAX_PICTURES; i++) {
        P[i].img = NULL;
        if (P[i].used)
            load_picture_image(&P[i]);
    }
    return 0;
}
