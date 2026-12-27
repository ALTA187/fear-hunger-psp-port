#include "text.h"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <string.h>

#include "plat.h"

static FT_Library g_lib;
static FT_Face g_face;
static int g_ready;
static int g_size = 20;
static int g_line_height;

/* Small glyph cache: FreeType rasterisation is the most expensive part of
 * drawing the battle/menu text, and the same glyphs are redrawn every frame.
 * 128 sets of 4: a direct-mapped table kept throwing out glyphs in use. */
#define GCACHE_SETS 128
#define GCACHE_WAYS 4
#define GCACHE_MAX 24
typedef struct {
    unsigned used;      /* 0 = empty, else the time of the last use */
    unsigned cp;
    int size;
    int w, h, left, top, adv;
    unsigned char bmp[GCACHE_MAX * GCACHE_MAX];
} glyph_cache_t;
static glyph_cache_t g_glyphs[GCACHE_SETS][GCACHE_WAYS];
static unsigned g_clock;

static glyph_cache_t *glyph_get(unsigned cp)
{
    glyph_cache_t *set =
        g_glyphs[(cp + (unsigned)g_size * 37u) & (GCACHE_SETS - 1)];
    glyph_cache_t *e = set;
    if (++g_clock == 0)
        g_clock = 1;
    for (int i = 0; i < GCACHE_WAYS; i++) {
        if (set[i].used && set[i].cp == cp && set[i].size == g_size &&
            set[i].w >= 0) {
            set[i].used = g_clock;
            return &set[i];
        }
        if (set[i].used < e->used)
            e = &set[i];
    }
    if (FT_Load_Char(g_face, cp, FT_LOAD_RENDER) != 0)
        return NULL;
    FT_GlyphSlot s = g_face->glyph;
    e->used = g_clock;
    e->cp = cp;
    e->size = g_size;
    e->w = (int)s->bitmap.width;
    e->h = (int)s->bitmap.rows;
    e->left = s->bitmap_left;
    e->top = s->bitmap_top;
    e->adv = (int)(s->advance.x >> 6);
    if (e->w <= GCACHE_MAX && e->h <= GCACHE_MAX) {
        for (int y = 0; y < e->h; y++)
            memcpy(e->bmp + (size_t)y * GCACHE_MAX,
                   s->bitmap.buffer + (size_t)y * s->bitmap.pitch,
                   (size_t)e->w);
    } else {
        e->w = -1;   /* too large to cache; caller uses the live glyph slot */
    }
    return e;
}

/* MV Window_Base.textColor, sampled at (96 + (n%8)*12 + 6,
 * 144 + (n/8)*12 + 6) in the game's img/system/Window.png. */
static const unsigned g_palette[32] = {
    0xFFFFFFFF, 0x20A3D2FF, 0xFC7A51FF, 0x69CC47FF,
    0x9DCDFFFF, 0xCCC3FAFF, 0xFFFBA5FF, 0x827E7DFF,
    0xC3C0C1FF, 0x277EDAFF, 0xFF3C09FF, 0x069C11FF,
    0x4797DEFF, 0xA499FCFF, 0xFFD541FF, 0x000000FF,
    0x6580A0FF, 0xD6E079FF, 0xFF1F24FF, 0x241F3CFF,
    0x4E3227FF, 0x8A2712FF, 0x51302BFF, 0x8D2813FF,
    0x81FE84FF, 0xC57F89FF, 0x7D84FFFF, 0x3FC0EBFF,
    0x009E42FF, 0x00E269FF, 0xA262E0FF, 0xC681FFFF,
};

unsigned text_color(int index)
{
    if (index < 0 || index >= 32)
        return g_palette[0];
    return g_palette[index];
}

int text_init(const char *ttf_path, int pixel_size)
{
    if (g_ready)
        return 0;
    if (FT_Init_FreeType(&g_lib) != 0)
        return -1;
    if (FT_New_Face(g_lib, ttf_path, 0, &g_face) != 0) {
        FT_Done_FreeType(g_lib);
        return -1;
    }
    g_size = pixel_size;
    if (FT_Set_Pixel_Sizes(g_face, 0, (FT_UInt)pixel_size) != 0) {
        FT_Done_Face(g_face);
        FT_Done_FreeType(g_lib);
        return -1;
    }
    g_line_height = (int)(g_face->size->metrics.height >> 6);
    if (g_line_height < pixel_size)
        g_line_height = pixel_size + 4;
    g_ready = 1;
    return 0;
}

void text_free(void)
{
    if (g_ready) {
        FT_Done_Face(g_face);
        FT_Done_FreeType(g_lib);
        g_ready = 0;
    }
}

int text_line_height(void)
{
    return g_line_height;
}

int text_size(void)
{
    return g_size;
}

int text_set_size(int pixel_size)
{
    int prev = g_size;
    if (!g_ready || pixel_size <= 0 || pixel_size == g_size)
        return prev;
    if (FT_Set_Pixel_Sizes(g_face, 0, (FT_UInt)pixel_size) != 0)
        return prev;
    g_size = pixel_size;
    g_line_height = (int)(g_face->size->metrics.height >> 6);
    if (g_line_height < pixel_size)
        g_line_height = pixel_size + 2;
    return prev;
}

void text_preload(int pixel_size, const char *chars)
{
    if (!g_ready)
        return;
    int prev = text_set_size(pixel_size);
    if (chars)
        text_width(chars);
    else
        for (unsigned c = ' '; c < 127; c++)
            glyph_get(c);
    text_set_size(prev);
}

static unsigned utf8_next(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    unsigned cp = *p;
    int n = 0;
    if (cp < 0x80) {
        n = 1;
    } else if ((cp & 0xE0) == 0xC0) {
        cp &= 0x1F;
        n = 2;
    } else if ((cp & 0xF0) == 0xE0) {
        cp &= 0x0F;
        n = 3;
    } else if ((cp & 0xF8) == 0xF0) {
        cp &= 0x07;
        n = 4;
    } else {
        *s += 1;
        return '?';
    }
    for (int i = 1; i < n; i++) {
        if ((p[i] & 0xC0) != 0x80) {
            *s += i;
            return '?';
        }
        cp = (cp << 6) | (p[i] & 0x3F);
    }
    *s += n;
    return cp;
}

int text_width(const char *utf8)
{
    if (!g_ready || !utf8)
        return 0;
    int x = 0;
    const char *s = utf8;
    while (*s && *s != '\n') {
        unsigned cp = utf8_next(&s);
        glyph_cache_t *e = glyph_get(cp);
        if (e)
            x += e->adv;
    }
    return x;
}

static int draw_run(img_t *dst, int x, int y, const char *utf8,
                    unsigned rgba, int num, int den)
{
    unsigned r = (rgba >> 24) & 0xFF;
    unsigned g = (rgba >> 16) & 0xFF;
    unsigned b = (rgba >> 8) & 0xFF;
    unsigned ca = rgba & 0xFF;
    int start_x = x;
    const char *s = utf8;
    while (*s && *s != '\n') {
        unsigned cp = utf8_next(&s);
        glyph_cache_t *gc = glyph_get(cp);
        if (!gc)
            continue;
        const unsigned char *buf;
        int bw, bh, pitch, left, top, adv;
        if (gc->w >= 0) {
            buf = gc->bmp;
            bw = gc->w;
            bh = gc->h;
            pitch = GCACHE_MAX;
            left = gc->left;
            top = gc->top;
            adv = gc->adv;
        } else {
            FT_GlyphSlot slot = g_face->glyph;
            buf = slot->bitmap.buffer;
            bw = (int)slot->bitmap.width;
            bh = (int)slot->bitmap.rows;
            pitch = (int)slot->bitmap.pitch;
            left = slot->bitmap_left;
            top = slot->bitmap_top;
            adv = (int)(slot->advance.x >> 6);
        }
        int dw = bw;
        if (num != den && bw > 0) {
            dw = (bw * num + den / 2) / den;
            if (dw < 1)
                dw = 1;
        }
        int bx = x + (num != den ? left * num / den : left);
        int by = y - top;
        for (int row = 0; row < bh; row++) {
            int dy = by + row;
            if (dy < 0 || dy >= dst->h)
                continue;
            unsigned char *dp = dst->px + ((size_t)dy * dst->w) * 4;
            for (int col = 0; col < dw; col++) {
                int dx = bx + col;
                if (dx < 0 || dx >= dst->w)
                    continue;
                int sc = (num != den && bw > 0) ? col * den / num : col;
                if (sc >= bw)
                    sc = bw - 1;
                unsigned a = buf[(size_t)row * pitch + sc];
                if (!a)
                    continue;
                if (ca != 255)
                    a = a * ca / 255;
                unsigned char *p = dp + (size_t)dx * 4;
                unsigned ia = 255 - a;
                if (p[3] == 255) {
                    unsigned u = r * a + p[0] * ia;
                    unsigned v = g * a + p[1] * ia;
                    unsigned w = b * a + p[2] * ia;
                    p[0] = (unsigned char)((u + 1 + (u >> 8)) >> 8);
                    p[1] = (unsigned char)((v + 1 + (v >> 8)) >> 8);
                    p[2] = (unsigned char)((w + 1 + (w >> 8)) >> 8);
                    continue;
                }
                unsigned oa = a + p[3] * ia / 255;
                if (oa == 0)
                    continue;
                p[0] = (unsigned char)((r * a + p[0] * p[3] * ia / 255) / oa);
                p[1] = (unsigned char)((g * a + p[1] * p[3] * ia / 255) / oa);
                p[2] = (unsigned char)((b * a + p[2] * p[3] * ia / 255) / oa);
                p[3] = (unsigned char)oa;
            }
        }
        if (num != den)
            adv = adv * num / den;
        x += adv;
    }
    return x - start_x;
}

int text_draw_line(img_t *dst, int x, int y, const char *utf8, unsigned rgba)
{
    if (!g_ready || !utf8)
        return 0;
    return draw_run(dst, x, y, utf8, rgba, 1, 1);
}

int text_draw_line_fit(img_t *dst, int x, int y, const char *utf8,
                       unsigned rgba, int maxw)
{
    if (!g_ready || !utf8)
        return 0;
    if (maxw <= 0)
        return text_draw_line(dst, x, y, utf8, rgba);
    int w = text_width(utf8);
    if (w <= maxw || w <= 0)
        return text_draw_line(dst, x, y, utf8, rgba);
    return draw_run(dst, x, y, utf8, rgba, maxw, w);
}

int text_width_fit(const char *utf8, int maxw)
{
    int w = text_width(utf8);
    return (maxw > 0 && w > maxw) ? maxw : w;
}
