/* RGBA8888 images and a PNG loader (zlib inflate + the five PNG filters).
 *
 * MV assets are 8-bit RGB/RGBA, non-interlaced. Paletted images are supported
 * too because some fan-made tilesets are exported that way. 16-bit samples are
 * reduced to their high byte.
 */
#ifndef MVPSP_IMAGE_H
#define MVPSP_IMAGE_H

typedef struct {
    int w;
    int h;
    int opaque;        /* 1 when every pixel has alpha 255 */
    unsigned char *px; /* RGBA, row major */
    unsigned char *px4;    /* or NULL: a copy with rows of (w + 3) & ~3, for the GE */
} img_t;

/* Limits img_blit_scaled_ex() and img_blit_rot_ex() to a box of the target. */
void img_clip(int x0, int y0, int x1, int y1);
void img_clip_off(void);

img_t *img_new(int w, int h);
void img_free(img_t *im);

/* Decodes the picture at path (x.png).  x.fhi, the converter's quickly loaded
 * copy, is used when it is there.  Returns 0 on success, negative on error;
 * IMG_MISSING when there is no such file. */
#define IMG_MISSING (-2)
int img_load_png(img_t **out, const char *path);

/* Same, but keeps only the first max_h rows (0 = all of them). */
int img_load_png_rows(img_t **out, const char *path, int max_h);

/* Same as img_load_png(), without a log line when there is no such file. */
int img_load_if(img_t **out, const char *path);

/* Logs what the pictures loaded since the last call cost, and starts anew. */
void img_stat_log(const char *what);

/* Writes an 8-bit RGBA PNG. Returns 0 on success. */
int img_save_png(const img_t *im, const char *path);

/* Source-over blit, clipped to both images. */
void img_blit(img_t *dst, const img_t *src, int sx, int sy, int sw, int sh,
              int dx, int dy);

/* Nearest-neighbour scaled source-over blit (message faces). */
void img_blit_scaled(img_t *dst, const img_t *src, int sx, int sy, int sw,
                     int sh, int dx, int dy, int dw, int dh);

/* Same, with alpha opacity (0..255), horizontal flip and optional additive
 * blending (MV animation cellules use blend mode 1 for glows). */
void img_blit_scaled_ex(img_t *dst, const img_t *src, int sx, int sy, int sw,
                        int sh, int dx, int dy, int dw, int dh, int opacity,
                        int flip, int additive);

/* Rotated/scaled blit around a destination centre (MV animation cellules).
 * angle is in degrees, positive clockwise. */
void img_blit_rot_ex(img_t *dst, const img_t *src, int sx, int sy, int sw,
                     int sh, int cx, int cy, int dw, int dh, int angle,
                     int opacity, int flip, int additive);

void img_fill(img_t *dst, int x, int y, int w, int h, unsigned rgba);

#endif
