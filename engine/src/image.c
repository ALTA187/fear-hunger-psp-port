#include "image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>

#include <zlib.h>

#include "plat.h"

img_t *img_new(int w, int h)
{
    img_t *im = (img_t *)calloc(1, sizeof(img_t));
    if (!im)
        return NULL;
    size_t bytes = (size_t)w * h * 4;
    im->px = (unsigned char *)plat_alloc(bytes);
    if (!im->px) {
        free(im);
        return NULL;
    }
    memset(im->px, 0, bytes);
    im->w = w;
    im->h = h;
    return im;
}

void img_free(img_t *im)
{
    if (!im)
        return;
    plat_gpu_freeing();
    free(im->px4);
    free(im->px);
    free(im);
}

static int paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc)
        return a;
    if (pb <= pc)
        return b;
    return c;
}

/* Undoes one PNG row filter in place; prev is the previous unfiltered row. */
static int unfilter_row(int ft, unsigned char *cur, const unsigned char *prev,
                        int bpp, int stride)
{
    switch (ft) {
    case 0:
        break;
    case 1:
        for (int i = bpp; i < stride; i++)
            cur[i] = (unsigned char)(cur[i] + cur[i - bpp]);
        break;
    case 2:
        for (int i = 0; i < stride; i++)
            cur[i] = (unsigned char)(cur[i] + prev[i]);
        break;
    case 3:
        for (int i = 0; i < bpp && i < stride; i++)
            cur[i] = (unsigned char)(cur[i] + (prev[i] >> 1));
        for (int i = bpp; i < stride; i++)
            cur[i] = (unsigned char)(cur[i] + ((cur[i - bpp] + prev[i]) >> 1));
        break;
    case 4:
        for (int i = 0; i < bpp && i < stride; i++)
            cur[i] = (unsigned char)(cur[i] + prev[i]);
        for (int i = bpp; i < stride; i++)
            cur[i] = (unsigned char)(cur[i] +
                                     paeth(cur[i - bpp], prev[i], prev[i - bpp]));
        break;
    default:
        return -1;
    }
    return 0;
}

/* One sample of a row, for bit depths below 8. */
static int sample(const unsigned char *row, int x, int depth)
{
    if (depth == 8)
        return row[x];
    if (depth == 16)
        return row[x * 2];
    int per = 8 / depth;
    int mask = (1 << depth) - 1;
    int shift = 8 - depth * ((x % per) + 1);
    return (row[x / per] >> shift) & mask;
}

typedef struct {
    int ctype, depth, channels;
    unsigned char palette[256 * 3];
    unsigned char trns[256];
    int have_pal, have_trns;
} png_fmt;

/* Converts one unfiltered row to RGBA. Returns the AND of all alphas. */
static unsigned png_row(const png_fmt *f, const unsigned char *row,
                        unsigned char *dst, unsigned w)
{
    unsigned all = 255;
    if (f->ctype == 6 && f->depth == 8) {
        memcpy(dst, row, (size_t)w * 4);
        for (unsigned x = 0; x < w; x++)
            all &= dst[x * 4 + 3];
        return all;
    }
    int step = f->depth == 16 ? 2 : 1;
    int px = f->channels * step;
    for (unsigned x = 0; x < w; x++, dst += 4) {
        const unsigned char *s = row + (size_t)x * px;
        dst[3] = 255;
        if (f->ctype == 3) {
            int idx = sample(row, (int)x, f->depth);
            dst[0] = f->palette[idx * 3 + 0];
            dst[1] = f->palette[idx * 3 + 1];
            dst[2] = f->palette[idx * 3 + 2];
            if (f->have_trns)
                dst[3] = f->trns[idx];
        } else if (f->ctype == 0) {
            int v = sample(row, (int)x, f->depth);
            if (f->depth < 8)
                v = v * 255 / ((1 << f->depth) - 1);
            dst[0] = dst[1] = dst[2] = (unsigned char)v;
        } else if (f->ctype == 4) {
            dst[0] = dst[1] = dst[2] = s[0];
            dst[3] = s[step];
        } else {
            dst[0] = s[0];
            dst[1] = s[step];
            dst[2] = s[2 * step];
            if (f->ctype == 6)
                dst[3] = s[3 * step];
        }
        all &= dst[3];
    }
    return all;
}

static unsigned be32(const unsigned char *b)
{
    return ((unsigned)b[0] << 24) | ((unsigned)b[1] << 16) |
           ((unsigned)b[2] << 8) | (unsigned)b[3];
}

/* Streaming decoder: the file is read in small blocks and inflated one row at
 * a time straight into the final image.  The old version held the file, the
 * joined IDAT data and the whole raw image next to the result (~5 MB extra for
 * a 768x768 sheet), which ran the PSP heap dry on maps with many sheets. */
#define PNG_IN 16384

static struct {
    int files, fhi;
    unsigned bytes, px, open, read, all;      /* open, read, all: microseconds */
} g_stat;

void img_stat_log(const char *what)
{
    if (g_stat.files)
        plat_log("images, %s: %d files (%d fhi), %u KB read, %u KB pixels, "
                 "ms: open %u read %u unpack %u", what, g_stat.files, g_stat.fhi,
                 g_stat.bytes / 1024, g_stat.px / 256, g_stat.open / 1000,
                 g_stat.read / 1000,
                 (g_stat.all - g_stat.open - g_stat.read) / 1000);
    memset(&g_stat, 0, sizeof(g_stat));
}

static FILE *stat_open(const char *path)
{
    uint32_t t = plat_time_us();
    FILE *f = fopen(path, "rb");
    g_stat.open += plat_time_us() - t;
    return f;
}

static size_t stat_read(void *buf, size_t n, FILE *f)
{
    uint32_t t = plat_time_us();
    size_t got = fread(buf, 1, n, f);
    g_stat.read += plat_time_us() - t;
    g_stat.bytes += got;
    return got;
}

/* --- .fhi ------------------------------------------------------------------
 * Run lengths instead of deflate: most of a PNG's load time was unpacking it.
 *   "FHI1", u16 width, u16 height, u16 rows per block, u16 0
 *   per block: u32 colour bytes, u32 alpha bytes (0 = alpha is 255), then both
 * Both are TGA packets, which end with their row: a byte c, then c + 1 values
 * (c < 128) or one value for c - 127 pixels.  Colour values are R, G, B. */
#define FHI_IN (132 * 1024)     /* more than any block, see convert_fh.py */

typedef struct {
    FILE *f;
    unsigned char *buf;
    size_t at, end;
    size_t left;                /* bytes of the picture not read yet */
} fhi_in;

static unsigned char *fhi_need(fhi_in *s, size_t n)
{
    if (s->end - s->at < n) {
        if (n > FHI_IN)
            return NULL;
        memmove(s->buf, s->buf + s->at, s->end - s->at);
        s->end -= s->at;
        s->at = 0;
        size_t room = FHI_IN - s->end;
        if (room > s->left)
            room = s->left;
        size_t got = stat_read(s->buf + s->end, room, s->f);
        s->end += got;
        s->left -= got;
        if (s->end < n)
            return NULL;
    }
    return s->buf + s->at;
}

static inline uint32_t get32(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static const unsigned char *fhi_colour(const unsigned char *s,
                                       const unsigned char *end, uint32_t *d,
                                       int w)
{
    while (w > 0) {
        if (end - s < 4)
            return NULL;
        int c = *s++, n = (c & 127) + 1;
        if (n > w)
            return NULL;
        w -= n;
        if (c & 128) {
            uint32_t v = s[0] | (uint32_t)s[1] << 8 | (uint32_t)s[2] << 16;
            s += 3;
            while (n--)
                *d++ = v;
            continue;
        }
        if (end - s < n * 3)
            return NULL;
        for (; n >= 4; n -= 4, s += 12, d += 4) {
            uint32_t a = get32(s), b = get32(s + 4), e = get32(s + 8);
            d[0] = a & 0xFFFFFF;
            d[1] = a >> 24 | (b & 0xFFFF) << 8;
            d[2] = b >> 16 | (e & 0xFF) << 16;
            d[3] = e >> 8;
        }
        for (; n > 0; n--, s += 3)
            *d++ = s[0] | (uint32_t)s[1] << 8 | (uint32_t)s[2] << 16;
    }
    return s;
}

static const unsigned char *fhi_alpha(const unsigned char *s,
                                      const unsigned char *end, uint32_t *d,
                                      int w, unsigned *all)
{
    while (w > 0) {
        if (end - s < 2)
            return NULL;
        int c = *s++, n = (c & 127) + 1;
        if (n > w || (!(c & 128) && end - s < n))
            return NULL;
        w -= n;
        if (c & 128) {
            uint32_t v = (uint32_t)*s << 24;
            *all &= *s++;
            if (v)
                for (int i = 0; i < n; i++)
                    d[i] |= v;
            d += n;
            continue;
        }
        while (n--) {
            *all &= *s;
            *d++ |= (uint32_t)*s++ << 24;
        }
    }
    return s;
}

/* The picture starts where f is and is `size` bytes long.  f stays open. */
static int fhi_load(img_t **out, FILE *f, size_t size, const char *path,
                    int max_h)
{
    fhi_in in = {f, (unsigned char *)plat_alloc(FHI_IN), 0, 0, size};
    const char *why = "out of memory";
    img_t *im = NULL;
    unsigned all = 255;
    int w = 0, h = 0, y = 0, rows;
    unsigned char *p;
    if (!in.buf)
        goto done;
    why = "bad file";
    if (!(p = fhi_need(&in, 12)) || memcmp(p, "FHI1", 4) != 0)
        goto done;
    w = p[4] | p[5] << 8;
    h = p[6] | p[7] << 8;
    rows = p[8] | p[9] << 8;
    in.at += 12;
    if (!w || !h || !rows || w > 8192 || h > 8192)
        goto done;
    if (max_h > 0 && h > max_h)
        h = max_h;
    im = img_new(w, h);
    if (!im) {
        why = "out of memory";
        goto done;
    }
    while (y < h) {
        if (!(p = fhi_need(&in, 8)))
            goto done;
        size_t nc = get32(p), na = get32(p + 4);
        if (nc > FHI_IN || na > FHI_IN || !(p = fhi_need(&in, 8 + nc + na)))
            goto done;
        in.at += 8 + nc + na;
        const unsigned char *c = p + 8, *a = c + nc, *ce = a, *ae = a + na;
        for (int i = 0; i < rows && y < h; i++, y++) {
            uint32_t *d = (uint32_t *)(void *)im->px + (size_t)y * w;
            if (!(c = fhi_colour(c, ce, d, w)))
                goto done;
            if (!na) {
                for (int x = 0; x < w; x++)
                    d[x] |= 0xFF000000u;
            } else if (!(a = fhi_alpha(a, ae, d, w, &all))) {
                goto done;
            }
        }
    }
    im->opaque = all == 255;
    *out = im;
    im = NULL;
    why = NULL;
    g_stat.fhi++;
done:
    if (why)
        plat_log("fhi: %s (%dx%d, row %d): %s", why, w, h, y, path);
    if (im)
        img_free(im);
    free(in.buf);
    return why ? -1 : 0;
}

static int png_load(img_t **out, FILE *f, const char *path, int max_h);

/* --- .pak ------------------------------------------------------------------
 * All pictures of one folder in one file (img/chars.pak for img/chars/), so
 * that the card is not searched for a file at every picture.  Written by
 * convert_fh.py:
 *   "FPK1", u32 count, u32 bytes of names
 *   count x { u32 name, u32 offset, u32 size }, sorted by name without case
 *   names, each ending in 0; then the .fhi files
 * The file stays open.  A folder with a .pak is not searched for loose files. */
#define PAKS 24

typedef struct {
    char path[300];
    FILE *f;                    /* NULL: there is no such .pak */
    uint32_t count, *ent;
    char *names;
} pak_t;

static pak_t g_pak[PAKS];
static int g_paks;

static FILE *pak_fopen(const char *path)
{
    FILE *f = stat_open(path);
    if (f)
        setvbuf(f, NULL, _IONBF, 0);
    return f;
}

static pak_t *pak_get(const char *path)
{
    for (int i = 0; i < g_paks; i++)
        if (strcmp(g_pak[i].path, path) == 0)
            return g_pak[i].f ? &g_pak[i] : NULL;
    if (g_paks == PAKS || strlen(path) >= sizeof(g_pak[0].path))
        return NULL;
    pak_t *p = &g_pak[g_paks++];
    strcpy(p->path, path);
    FILE *f = pak_fopen(path);
    if (!f)
        return NULL;
    uint32_t h[3];
    if (stat_read(h, 12, f) == 12 && memcmp(h, "FPK1", 4) == 0 &&
        h[1] < 100000 && h[2] < 4000000) {
        size_t table = (size_t)h[1] * 12;
        unsigned char *b = (unsigned char *)plat_alloc(table + h[2] + 1);
        if (b && stat_read(b, table + h[2], f) == table + h[2]) {
            b[table + h[2]] = 0;
            p->f = f;
            p->count = h[1];
            p->ent = (uint32_t *)(void *)b;
            p->names = (char *)b + table;
            for (uint32_t i = 0; i < p->count; i++)
                if (p->ent[i * 3] >= h[2])
                    p->ent[i * 3] = h[2];   /* the empty name */
            return p;
        }
        free(b);
    }
    plat_log("pak: FAILED %s", path);
    fclose(f);
    g_paks--;                   /* no memory, maybe: try again next time */
    return NULL;
}

/* .../img/chars/Name.png is "Name" in .../img/chars.pak.  Returns 0 when that
 * .pak does not exist, otherwise 1 with the result in *rc. */
static int pak_load(img_t **out, const char *path, int max_h, int *rc)
{
    char file[300], name[256];
    const char *slash = strrchr(path, '/');
    size_t n = strlen(path);
    if (!slash || n < 4 || strcmp(path + n - 4, ".png") != 0 ||
        (size_t)(slash - path) + 5 > sizeof(file) ||
        n - (size_t)(slash - path) > sizeof(name))
        return 0;
    snprintf(file, sizeof(file), "%.*s.pak", (int)(slash - path), path);
    snprintf(name, sizeof(name), "%.*s", (int)(path + n - 4 - (slash + 1)),
             slash + 1);
    pak_t *p = pak_get(file);
    if (!p)
        return 0;
    uint32_t lo = 0, hi = p->count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        const uint32_t *e = p->ent + mid * 3;
        int c = strcasecmp(name, p->names + e[0]);
        if (c < 0) {
            hi = mid;
        } else if (c > 0) {
            lo = mid + 1;
        } else {
            /* After the console has slept the open file may be dead. */
            if (fseek(p->f, (long)e[1], SEEK_SET) != 0 || fgetc(p->f) != 'F') {
                FILE *f = pak_fopen(file);
                if (f) {
                    fclose(p->f);
                    p->f = f;
                }
            }
            *rc = fseek(p->f, (long)e[1], SEEK_SET) != 0
                      ? -1 : fhi_load(out, p->f, e[2], path, max_h);
            return 1;
        }
    }
    *rc = IMG_MISSING;
    return 1;
}

static int load_any(img_t **out, const char *path, int max_h, int quiet)
{
    char fhi[512];
    uint32_t t = plat_time_us();
    size_t n = strlen(path);
    FILE *f = NULL;
    int rc;
    if (pak_load(out, path, max_h, &rc)) {
        if (rc == IMG_MISSING && !quiet)
            plat_log("png: cannot read %s", path);
        goto loaded;
    }
    if (n > 4 && n < sizeof(fhi) && strcmp(path + n - 4, ".png") == 0) {
        memcpy(fhi, path, n - 4);
        memcpy(fhi + n - 4, ".fhi", 5);
        f = stat_open(fhi);
    }
    if (f) {
        setvbuf(f, NULL, _IONBF, 0);
        rc = fhi_load(out, f, (size_t)-1, fhi, max_h);
        fclose(f);
    } else {
        f = stat_open(path);
        if (!f && !quiet)
            plat_log("png: cannot read %s", path);
        rc = f ? png_load(out, f, path, max_h) : IMG_MISSING;
    }
loaded:
    if (rc == 0) {
        g_stat.files++;
        g_stat.px += (unsigned)((*out)->w * (*out)->h);
    }
    g_stat.all += plat_time_us() - t;
    return rc;
}

int img_load_png(img_t **out, const char *path)
{
    return load_any(out, path, 0, 0);
}

int img_load_png_rows(img_t **out, const char *path, int max_h)
{
    return load_any(out, path, max_h, 0);
}

int img_load_if(img_t **out, const char *path)
{
    return load_any(out, path, 0, 1);
}

static int png_load(img_t **out, FILE *f, const char *path, int max_h)
{
    int rc = -1;
    unsigned w = 0, h = 0, y = 0, alpha = 255;
    int stride = 0, bpp = 1, zinit = 0, zend = 0;
    const char *why = "truncated";
    unsigned char hdr[25];
    unsigned char *in = NULL, *rows = NULL, *cur = NULL, *prev = NULL;
    img_t *im = NULL;
    png_fmt fmt;
    z_stream zs;

    setvbuf(f, NULL, _IONBF, 0);   /* reads below are already block sized */
    memset(&fmt, 0, sizeof(fmt));
    memset(fmt.trns, 255, sizeof(fmt.trns));
    memset(&zs, 0, sizeof(zs));

    in = (unsigned char *)plat_alloc(PNG_IN);
    if (!in) {
        why = "out of memory";
        goto done;
    }
    if (fread(hdr, 1, 8, f) != 8 ||
        memcmp(hdr, "\x89PNG\r\n\x1a\n", 8) != 0) {
        why = "not a png";
        goto done;
    }

    while (!zend && y <= h) {
        if (fread(hdr, 1, 8, f) != 8)
            break;
        unsigned len = be32(hdr);
        const char *type = (const char *)hdr + 4;
        if (memcmp(type, "IHDR", 4) == 0) {
            unsigned char d[13];
            if (len != 13 || fread(d, 1, 13, f) != 13)
                break;
            w = be32(d);
            h = be32(d + 4);
            fmt.depth = d[8];
            fmt.ctype = d[9];
            if (d[12]) {
                why = "interlaced not supported";
                goto done;
            }
            switch (fmt.ctype) {
            case 0: case 3: fmt.channels = 1; break;
            case 2: fmt.channels = 3; break;
            case 4: fmt.channels = 2; break;
            case 6: fmt.channels = 4; break;
            default: why = "colour type unsupported"; goto done;
            }
            if (!w || !h || w > 8192 || h > 8192) {
                why = "bad size";
                goto done;
            }
            if (max_h > 0 && h > (unsigned)max_h)
                h = (unsigned)max_h;
            stride = (int)((w * (unsigned)fmt.channels *
                            (unsigned)fmt.depth + 7) / 8);
            bpp = fmt.channels * fmt.depth / 8;
            if (bpp < 1)
                bpp = 1;
            im = img_new((int)w, (int)h);
            rows = (unsigned char *)plat_alloc(((size_t)stride + 1) * 2);
            if (!im || !rows) {
                why = "out of memory";
                goto done;
            }
            memset(rows, 0, ((size_t)stride + 1) * 2);
            cur = rows;
            prev = rows + stride + 1;
            if (inflateInit(&zs) != Z_OK) {
                why = "out of memory";
                goto done;
            }
            zinit = 1;
            zs.next_out = cur;
            zs.avail_out = (uInt)stride + 1;
            if (fseek(f, 4, SEEK_CUR) != 0)
                break;
        } else if (memcmp(type, "IDAT", 4) == 0) {
            if (!zinit)
                break;
            if (fmt.ctype == 3 && !fmt.have_pal) {
                why = "paletted without PLTE";
                goto done;
            }
            while (len > 0 && !zend) {
                unsigned n = len > PNG_IN ? PNG_IN : len;
                if (stat_read(in, n, f) != n)
                    goto done;
                len -= n;
                zs.next_in = in;
                zs.avail_in = n;
                while (zs.avail_in > 0 && !zend) {
                    int zr = inflate(&zs, Z_NO_FLUSH);
                    if (zr != Z_OK && zr != Z_STREAM_END) {
                        why = "inflate failed";
                        goto done;
                    }
                    if (zs.avail_out == 0) {
                        if (unfilter_row(cur[0], cur + 1, prev + 1, bpp,
                                         stride) < 0) {
                            why = "bad row filter";
                            goto done;
                        }
                        alpha &= png_row(&fmt, cur + 1,
                                         im->px + (size_t)y * w * 4, w);
                        unsigned char *t = prev;
                        prev = cur;
                        cur = t;
                        zs.next_out = cur;
                        zs.avail_out = (uInt)stride + 1;
                        if (++y == h)
                            zend = 1;   /* all rows done, skip the trailer */
                    }
                    if (zr == Z_STREAM_END)
                        zend = 1;
                }
            }
            if (!zend && fseek(f, 4, SEEK_CUR) != 0)
                break;
        } else if (memcmp(type, "IEND", 4) == 0) {
            break;
        } else {
            unsigned n = 0;
            if (memcmp(type, "PLTE", 4) == 0) {
                n = len > sizeof(fmt.palette) ? sizeof(fmt.palette) : len;
                if (fread(fmt.palette, 1, n, f) != n)
                    break;
                fmt.have_pal = 1;
            } else if (memcmp(type, "tRNS", 4) == 0) {
                n = len > sizeof(fmt.trns) ? sizeof(fmt.trns) : len;
                if (fread(fmt.trns, 1, n, f) != n)
                    break;
                fmt.have_trns = 1;
            }
            if (fseek(f, (long)(len - n) + 4, SEEK_CUR) != 0)
                break;
        }
    }
    if (h && y == h) {
        im->opaque = alpha == 255;
        *out = im;
        im = NULL;
        rc = 0;
    }

done:
    if (rc < 0)
        plat_log("png: %s (%ux%u, row %u): %s", why, w, h, y, path);
    if (zinit)
        inflateEnd(&zs);
    free(rows);
    free(in);
    if (im)
        img_free(im);
    fclose(f);
    return rc;
}

static inline unsigned div255(unsigned v)
{
    return (v + 1u + (v >> 8)) >> 8;
}

void img_blit(img_t *dst, const img_t *src, int sx, int sy, int sw, int sh,
              int dx, int dy)
{
    if (!dst || !src || sw <= 0 || sh <= 0)
        return;
    int x0 = 0, y0 = 0;
    if (sx < 0) {
        x0 = -sx;
        sw += sx;
    }
    if (sy < 0) {
        y0 = -sy;
        sh += sy;
    }
    if (dx + x0 < 0)
        x0 = -dx;
    if (dy + y0 < 0)
        y0 = -dy;
    if (sx + sw > src->w)
        sw = src->w - sx;
    if (sy + sh > src->h)
        sh = src->h - sy;
    int n = sw - x0;
    int rows = sh - y0;
    if (dx + x0 >= dst->w || dy + y0 >= dst->h)
        return;
    if (dx + x0 + n > dst->w)
        n = dst->w - (dx + x0);
    if (dy + y0 + rows > dst->h)
        rows = dst->h - (dy + y0);
    if (n <= 0 || rows <= 0)
        return;

    if (src->opaque) {
        size_t bytes = (size_t)n * 4;
        for (int y = 0; y < rows; y++) {
            const unsigned char *sp =
                src->px + (size_t)(sy + y0 + y) * src->w * 4 +
                (size_t)(sx + x0) * 4;
            unsigned char *dp =
                dst->px + (size_t)(dy + y0 + y) * dst->w * 4 +
                (size_t)(dx + x0) * 4;
            memcpy(dp, sp, bytes);
        }
        return;
    }

    for (int y = 0; y < rows; y++) {
        const uint32_t *sp32 = (const uint32_t *)(const void *)
            (src->px + (size_t)(sy + y0 + y) * src->w * 4 +
             (size_t)(sx + x0) * 4);
        uint32_t *dp32 = (uint32_t *)(void *)
            (dst->px + (size_t)(dy + y0 + y) * dst->w * 4 +
             (size_t)(dx + x0) * 4);
        for (int x = 0; x < n; x++) {
            uint32_t s = sp32[x];
            unsigned sa = s >> 24;
            if (sa == 0)
                continue;
            if (sa == 255) {
                dp32[x] = s;
                continue;
            }
            uint32_t d = dp32[x];
            unsigned da = d >> 24;
            if (da == 0) {
                dp32[x] = s;
                continue;
            }
            unsigned ia = 255 - sa;
            if (da == 255) {
                /* Opaque destination (windows/text over the composed screen). */
                unsigned r = s & 0xFF, g = (s >> 8) & 0xFF, b = (s >> 16) & 0xFF;
                unsigned dr = d & 0xFF, dg = (d >> 8) & 0xFF, db = (d >> 16) & 0xFF;
                dr = div255(r * sa + dr * ia);
                dg = div255(g * sa + dg * ia);
                db = div255(b * sa + db * ia);
                dp32[x] = dr | (dg << 8) | (db << 16) | 0xFF000000u;
                continue;
            }
            /* integer source-over onto a translucent destination */
            unsigned oa = sa + (da * ia) / 255;
            if (oa == 0)
                oa = 1;
            unsigned r = s & 0xFF, g = (s >> 8) & 0xFF, b = (s >> 16) & 0xFF;
            unsigned dr = d & 0xFF, dg = (d >> 8) & 0xFF, db = (d >> 16) & 0xFF;
            dr = (r * sa + dr * da * ia / 255) / oa;
            dg = (g * sa + dg * da * ia / 255) / oa;
            db = (b * sa + db * da * ia / 255) / oa;
            dp32[x] = dr | (dg << 8) | (db << 16) | (oa << 24);
        }
    }
}

/* floor(x / 255) for 0 <= x < 65535, without a multiply or divide. */
#define DIV255(x) (((x) + 1 + ((x) >> 8)) >> 8)

static inline void px_over(unsigned char *d, const unsigned char *s,
                           unsigned sa)
{
    unsigned da = d[3];
    if (sa == 255 || da == 0) {
        d[0] = s[0];
        d[1] = s[1];
        d[2] = s[2];
        d[3] = (unsigned char)sa;
        return;
    }
    unsigned ia = 255 - sa;
    if (da == 255) {                    /* the screen: always opaque */
        unsigned r = s[0] * sa + d[0] * ia;
        unsigned g = s[1] * sa + d[1] * ia;
        unsigned b = s[2] * sa + d[2] * ia;
        d[0] = (unsigned char)DIV255(r);
        d[1] = (unsigned char)DIV255(g);
        d[2] = (unsigned char)DIV255(b);
        return;
    }
    unsigned oa = sa + (da * ia) / 255;
    if (oa == 0)
        oa = 1;
    d[0] = (unsigned char)((s[0] * sa + d[0] * da * ia / 255) / oa);
    d[1] = (unsigned char)((s[1] * sa + d[1] * da * ia / 255) / oa);
    d[2] = (unsigned char)((s[2] * sa + d[2] * da * ia / 255) / oa);
    d[3] = (unsigned char)oa;
}

static inline void px_add(unsigned char *d, const unsigned char *s,
                          unsigned sa)
{
    unsigned r = s[0] * sa, g = s[1] * sa, b = s[2] * sa;
    r = d[0] + DIV255(r);
    g = d[1] + DIV255(g);
    b = d[2] + DIV255(b);
    unsigned a = d[3] + sa;
    d[0] = (unsigned char)(r > 255 ? 255 : r);
    d[1] = (unsigned char)(g > 255 ? 255 : g);
    d[2] = (unsigned char)(b > 255 ? 255 : b);
    d[3] = (unsigned char)(a > 255 ? 255 : a);
}

void img_blit_scaled(img_t *dst, const img_t *src, int sx, int sy, int sw,
                     int sh, int dx, int dy, int dw, int dh)
{
    img_blit_scaled_ex(dst, src, sx, sy, sw, sh, dx, dy, dw, dh, 255, 0, 0);
}

static int g_clip[4] = {0, 0, 1 << 20, 1 << 20};

void img_clip(int x0, int y0, int x1, int y1)
{
    g_clip[0] = x0;
    g_clip[1] = y0;
    g_clip[2] = x1;
    g_clip[3] = y1;
}

void img_clip_off(void)
{
    img_clip(0, 0, 1 << 20, 1 << 20);
}

void img_blit_scaled_ex(img_t *dst, const img_t *src, int sx, int sy, int sw,
                        int sh, int dx, int dy, int dw, int dh, int opacity,
                        int flip, int additive)
{
    if (!dst || !src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 ||
        opacity <= 0)
        return;
    int x0 = dx < 0 ? -dx : 0, x1 = dx + dw > dst->w ? dst->w - dx : dw;
    int y0 = dy < 0 ? -dy : 0, y1 = dy + dh > dst->h ? dst->h - dy : dh;
    if (x0 < g_clip[0] - dx) x0 = g_clip[0] - dx;
    if (y0 < g_clip[1] - dy) y0 = g_clip[1] - dy;
    if (x1 > g_clip[2] - dx) x1 = g_clip[2] - dx;
    if (y1 > g_clip[3] - dy) y1 = g_clip[3] - dy;
    /* The source column of every target column, computed once per call. */
    static int offs[512];
    for (int cx = x0; cx < x1; cx += 512) {
        int n = x1 - cx > 512 ? 512 : x1 - cx;
        for (int i = 0; i < n; i++) {
            int px = flip ? dw - 1 - (cx + i) : cx + i;
            int vx = sx + (int)((long)px * sw / dw);
            offs[i] = vx < 0 || vx >= src->w ? -1 : vx * 4;
        }
        for (int y = y0; y < y1; y++) {
            int vy = sy + (int)((long)y * sh / dh);
            if (vy < 0 || vy >= src->h)
                continue;
            const unsigned char *sp = src->px + (size_t)vy * src->w * 4;
            unsigned char *d = dst->px +
                               ((size_t)(dy + y) * dst->w + dx + cx) * 4;
            for (int i = 0; i < n; i++, d += 4) {
                if (offs[i] < 0)
                    continue;
                const unsigned char *s = sp + offs[i];
                unsigned sa = s[3];
                if (sa == 0)
                    continue;
                if (opacity != 255) {
                    sa = sa * (unsigned)opacity / 255;
                    if (sa == 0)
                        continue;
                }
                if (additive)
                    px_add(d, s, sa);
                else
                    px_over(d, s, sa);
            }
        }
    }
}

void img_blit_rot_ex(img_t *dst, const img_t *src, int sx, int sy, int sw,
                     int sh, int cx, int cy, int dw, int dh, int angle,
                     int opacity, int flip, int additive)
{
    if (!dst || !src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 ||
        opacity <= 0)
        return;
    float rad = (float)angle * 3.14159265f / 180.0f;
    float co = cosf(rad), si = sinf(rad);
    float hw = dw / 2.0f, hh = dh / 2.0f;
    int r = (int)(sqrtf((float)dw * dw + (float)dh * dh) / 2.0f) + 1;
    int x0 = cx - r, x1 = cx + r;
    int y0 = cy - r, y1 = cy + r;
    if (x0 < g_clip[0]) x0 = g_clip[0];
    if (y0 < g_clip[1]) y0 = g_clip[1];
    if (x1 > g_clip[2]) x1 = g_clip[2];
    if (y1 > g_clip[3]) y1 = g_clip[3];
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > dst->w) x1 = dst->w;
    if (y1 > dst->h) y1 = dst->h;

    for (int y = y0; y < y1; y++) {
        unsigned char *dp = dst->px + (size_t)y * dst->w * 4;
        float ry = (y + 0.5f) - cy;
        for (int x = x0; x < x1; x++) {
            float rx = (x + 0.5f) - cx;
            float u = rx * co + ry * si;
            float v = -rx * si + ry * co;
            if (u < -hw || u >= hw || v < -hh || v >= hh)
                continue;
            float uu = flip ? -u : u;
            int vx = sx + (int)((uu + hw) * sw / dw);
            int vy = sy + (int)((v + hh) * sh / dh);
            if (vx < sx || vx >= sx + sw || vy < sy || vy >= sy + sh)
                continue;
            const unsigned char *s = src->px +
                                     ((size_t)vy * src->w + vx) * 4;
            unsigned char *d = dp + (size_t)x * 4;
            unsigned sa = s[3] * (unsigned)opacity / 255;
            if (sa == 0)
                continue;
            if (additive)
                px_add(d, s, sa);
            else
                px_over(d, s, sa);
        }
    }
}

void img_fill(img_t *dst, int x, int y, int w, int h, unsigned rgba){
    unsigned char c[4] = {(unsigned char)(rgba >> 24),
                          (unsigned char)(rgba >> 16),
                          (unsigned char)(rgba >> 8), (unsigned char)rgba};
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > dst->w ? dst->w : x + w;
    int y1 = y + h > dst->h ? dst->h : y + h;
    if (x0 >= x1 || y0 >= y1)
        return;

    if (c[3] == 255) {
        /* PSP is little-endian: store R,G,B,A as the low-to-high bytes. */
        unsigned v = (unsigned)c[0] | ((unsigned)c[1] << 8) |
                     ((unsigned)c[2] << 16) | ((unsigned)c[3] << 24);
        for (int yy = y0; yy < y1; yy++) {
            unsigned *row = (unsigned *)(void *)(dst->px +
                                                 (size_t)yy * dst->w * 4);
            for (int xx = x0; xx < x1; xx++)
                row[xx] = v;
        }
        return;
    }

    for (int yy = y0; yy < y1; yy++) {
        unsigned char *p = dst->px + (size_t)yy * dst->w * 4 + (size_t)x0 * 4;
        for (int xx = x0; xx < x1; xx++, p += 4) {
            unsigned sa = c[3], da = p[3];
            unsigned ia = 255 - sa;
            unsigned oa = sa + da * ia / 255;
            if (oa == 0)
                continue;
            p[0] = (unsigned char)((c[0] * sa + p[0] * da * ia / 255) / oa);
            p[1] = (unsigned char)((c[1] * sa + p[1] * da * ia / 255) / oa);
            p[2] = (unsigned char)((c[2] * sa + p[2] * da * ia / 255) / oa);
            p[3] = (unsigned char)oa;
        }
    }
}

static void put32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static int write_chunk(FILE *f, const char *type, const unsigned char *data,
                      unsigned len)
{
    unsigned char hdr[8];
    put32(hdr, len);
    memcpy(hdr + 4, type, 4);
    if (fwrite(hdr, 1, 8, f) != 8)
        return -1;
    if (len && fwrite(data, 1, len, f) != len)
        return -1;
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, (const Bytef *)type, 4);
    if (len)
        crc = crc32(crc, (const Bytef *)data, len);
    unsigned char cb[4];
    put32(cb, (unsigned)crc);
    if (fwrite(cb, 1, 4, f) != 4)
        return -1;
    return 0;
}

int img_save_png(const img_t *im, const char *path)
{
    size_t stride = (size_t)im->w * 4;
    unsigned char rowbuf[4096];
    unsigned char outbuf[16384];

    if (stride + 1 > sizeof(rowbuf)) {
        plat_log("png write: image too wide (%d)", im->w);
        return -1;
    }

    FILE *f = fopen(path, "wb");
    if (!f) {
        plat_log("png write: fopen failed: %s", path);
        return -1;
    }
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    int ok = fwrite(sig, 1, 8, f) == 8;
    unsigned char ihdr[13];
    put32(ihdr, (unsigned)im->w);
    put32(ihdr + 4, (unsigned)im->h);
    ihdr[8] = 8;  /* bit depth */
    ihdr[9] = 6;  /* RGBA */
    ihdr[10] = 0;
    ihdr[11] = 0;
    ihdr[12] = 0;
    ok = ok && write_chunk(f, "IHDR", ihdr, 13) == 0;

    /* Streaming deflate: one IDAT chunk per full output buffer, so the writer
     * never needs the whole image compressed in memory. */
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (ok && deflateInit(&zs, 6) != Z_OK)
        ok = 0;

    for (int y = 0; ok && y < im->h; y++) {
        rowbuf[0] = 0; /* filter: none */
        memcpy(rowbuf + 1, im->px + (size_t)y * stride, stride);
        zs.next_in = rowbuf;
        zs.avail_in = (uInt)(stride + 1);
        while (ok && zs.avail_in > 0) {
            zs.next_out = outbuf;
            zs.avail_out = sizeof(outbuf);
            int zr = deflate(&zs, Z_NO_FLUSH);
            if (zr != Z_OK) {
                ok = 0;
                break;
            }
            size_t produced = sizeof(outbuf) - zs.avail_out;
            if (produced > 0 && write_chunk(f, "IDAT", outbuf, (unsigned)produced) != 0)
                ok = 0;
        }
    }

    if (ok) {
        int zr;
        do {
            zs.next_out = outbuf;
            zs.avail_out = sizeof(outbuf);
            zr = deflate(&zs, Z_FINISH);
            if (zr != Z_OK && zr != Z_STREAM_END)
                ok = 0;
            size_t produced = sizeof(outbuf) - zs.avail_out;
            if (produced > 0 && write_chunk(f, "IDAT", outbuf, (unsigned)produced) != 0)
                ok = 0;
        } while (ok && zr != Z_STREAM_END);
        deflateEnd(&zs);
    }

    ok = ok && write_chunk(f, "IEND", NULL, 0) == 0;
    fclose(f);
    if (!ok)
        plat_log("png write: failed: %s", path);
    return ok ? 0 : -1;
}

#ifndef __psp__
void img_paks_drop(void)                /* for the PC test of damaged files */
{
    for (int i = 0; i < g_paks; i++)
        if (g_pak[i].f) {
            fclose(g_pak[i].f);
            free(g_pak[i].ent);
        }
    g_paks = 0;
}
#endif
