#include "ui.h"

#include <stdint.h>

#include <stddef.h>

#define UI_BACK 192

static int mix(int a, int b, int t)
{
    return a + (b - a) * t / 255;
}

static unsigned clamp255(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (unsigned)v;
}

/* The PSP frame buffer is 16-bit RGB, so alpha is lost at present time.
 * Everything here is pre-blended into the destination image instead. */
static void blend_px(img_t *dst, int x, int y, int r, int g, int b, int a)
{
    if (!dst || x < 0 || y < 0 || x >= dst->w || y >= dst->h)
        return;
    if (a <= 0)
        return;
    unsigned char *d = dst->px + ((size_t)y * dst->w + x) * 4;
    if (a >= 255) {
        d[0] = (unsigned char)clamp255(r);
        d[1] = (unsigned char)clamp255(g);
        d[2] = (unsigned char)clamp255(b);
        d[3] = 255;
        return;
    }
    int ia = 255 - a;
    d[0] = (unsigned char)((r * a + d[0] * ia) / 255);
    d[1] = (unsigned char)((g * a + d[1] * ia) / 255);
    d[2] = (unsigned char)((b * a + d[2] * ia) / 255);
    d[3] = 255;
}

static void blend_rect(img_t *dst, int x, int y, int w, int h, int r, int g,
                       int b, int a)
{
    if (a <= 0 || a >= 255 || x < 0 || y < 0 || x + w > dst->w ||
        y + h > dst->h) {
        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++)
                blend_px(dst, x + i, y + j, r, g, b, a);
        return;
    }
    unsigned ia = 255 - (unsigned)a;
    /* Red and blue share a word: two multiplies a pixel instead of three. */
    uint32_t rba = (uint32_t)(r * a) | (uint32_t)(b * a) << 16;
    uint32_t ga = (uint32_t)(g * a);
    for (int j = 0; j < h; j++) {
        uint32_t *d = (uint32_t *)(void *)dst->px +
                      (size_t)(y + j) * dst->w + x;
        for (int i = 0; i < w; i++) {
            uint32_t c = d[i];
            uint32_t p = rba + (c & 0x00FF00FF) * ia;   /* each half < 65536 */
            uint32_t q = ga + (c >> 8 & 0xFF) * ia;
            p = (p + 0x00010001 + (p >> 8 & 0x00FF00FF)) >> 8 & 0x00FF00FF;
            q = (q + 1 + (q >> 8)) & 0xFF00;
            d[i] = p | q | 0xFF000000u;
        }
    }
}

void ui_window(img_t *dst, int x, int y, int w, int h, unsigned base)
{
    if (!dst || w <= 0 || h <= 0)
        return;
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > dst->w)
        w = dst->w - x;
    if (y + h > dst->h)
        h = dst->h - y;
    if (w <= 0 || h <= 0)
        return;

    /* Window.png's backdrop with the windowTone, at 192 of 255. */
    int r = (int)((base >> 24) & 0xFF);
    int g = (int)((base >> 16) & 0xFF);
    int b = (int)((base >> 8) & 0xFF);
    blend_rect(dst, x + 1, y + 1, w - 2, h - 2, r, g, b, UI_BACK);
    ui_frame(dst, x, y, w, h);
}

/* --- skin ------------------------------------------------------------------ */
static img_t *g_skin;

void ui_skin_load(const char *path)
{
    if (!g_skin && img_load_png(&g_skin, path) < 0)
        g_skin = NULL;
}

/* Source over, also onto translucent pixels. */
static void over_px(img_t *dst, int x, int y, const unsigned char *s, int sa)
{
    if (sa <= 0 || x < 0 || y < 0 || x >= dst->w || y >= dst->h)
        return;
    unsigned char *d = dst->px + ((size_t)y * dst->w + x) * 4;
    if (d[3] == 255) {          /* onto the scene: no divisions needed */
        unsigned ia = 255 - (unsigned)sa;
        for (int k = 0; k < 3; k++) {
            unsigned p = s[k] * (unsigned)sa + d[k] * ia;
            d[k] = (unsigned char)((p + 1 + (p >> 8)) >> 8);    /* p / 255 */
        }
        return;
    }
    int da = d[3] * (255 - sa) / 255, a = sa + da;
    for (int k = 0; k < 3; k++)
        d[k] = (unsigned char)((s[k] * sa + d[k] * da) / a);
    d[3] = (unsigned char)a;
}

/* Nine pieces of the size x size block at sx,sy with corners of c pixels. */
static void nine(img_t *dst, int x, int y, int w, int h, int sx, int sy, int size,
                 int c, int inside, int gain)
{
    int cx = c * 2 > w ? w / 2 : c, cy = c * 2 > h ? h / 2 : c;
    if (!g_skin || w <= 0 || h <= 0)
        return;
    static short column[480];       /* skin column of each pixel across */
    for (int i = 0; i < w && i < 480; i++)
        column[i] = (short)(i < cx ? i : i >= w - cx ? size - (w - i)
                  : c + (i - cx) * (size - 2 * c) / (w - 2 * cx));
    for (int j = 0; j < h; j++) {
        int edge = j < cy || j >= h - cy;
        int v = j < cy ? j : j >= h - cy ? size - (h - j)
              : c + (j - cy) * (size - 2 * c) / (h - 2 * cy);
        const unsigned char *row = g_skin->px + ((size_t)(sy + v) * g_skin->w + sx) * 4;
        for (int i = 0; i < w; i++) {
            if (!edge && !inside && i == cx)
                i = w - cx;
            int u = i < 480 ? column[i] : i >= w - cx ? size - (w - i)
                  : c + (i - cx) * (size - 2 * c) / (w - 2 * cx);
            const unsigned char *s = row + u * 4;
            if (s[3])
                over_px(dst, x + i, y + j, s, gain == 255 ? s[3] : s[3] * gain / 255);
        }
    }
}

void ui_frame(img_t *dst, int x, int y, int w, int h)
{
    nine(dst, x, y, w, h, 0, 0, 42, 10, 0, 255);
}

void ui_cursor_row(img_t *dst, int x, int y, int w, int h)
{
    nine(dst, x, y, w, h, 42, 0, 21, 2, 1, 190);
}

void ui_gauge(img_t *dst, int x, int y, int w, int h, int value, int max,
              unsigned c1, unsigned c2)
{
    if (!dst || w <= 0 || h <= 0)
        return;
    img_fill(dst, x, y, w, h, 0x241F3CFF);      /* palette 19 */
    if (max <= 0 || value <= 0)
        return;
    int fill = value >= max ? w : (int)((long long)value * w / max);
    for (int i = 0; i < fill; i++) {
        int t = i * 255 / w;
        img_fill(dst, x + i, y, 1, h,
                 (unsigned)mix((int)(c1 >> 24), (int)(c2 >> 24), t) << 24 |
                 (unsigned)mix((int)(c1 >> 16 & 255), (int)(c2 >> 16 & 255), t) << 16 |
                 (unsigned)mix((int)(c1 >> 8 & 255), (int)(c2 >> 8 & 255), t) << 8 | 255u);
    }
}

void ui_cursor(img_t *dst, int x, int cy, unsigned fill, unsigned edge)
{
    /* Two right-pointing chevrons, like GALV_CursorImage's WindowCursor. */
    static const int len[9] = {1, 2, 3, 4, 5, 4, 3, 2, 1};
    for (int k = 0; k < 2; k++) {
        int bx = x + k * 6;
        for (int i = 0; i < 9; i++) {
            int y = cy - 4 + i;
            int n = len[i];
            if (n <= 0)
                continue;
            img_fill(dst, bx, y, n, 1, edge);
            if (n > 1)
                img_fill(dst, bx + 1, y, n - 1, 1, fill);
        }
    }
}
