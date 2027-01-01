/* Platform boundary: PSP now, optionally a host build later. */
#ifndef MVPSP_PLAT_H
#define MVPSP_PLAT_H

#include <stddef.h>
#include <stdint.h>

/* Buttons, matching PSP_CTRL_* after mapping. */
enum {
    PB_UP = 1,
    PB_DOWN = 2,
    PB_LEFT = 4,
    PB_RIGHT = 8,
    PB_OK = 16,
    PB_CANCEL = 32,
    PB_START = 64,
    PB_MENU = 128,
    PB_L = 256,
    PB_R = 512,
    PB_JUMP = 1024,
    PB_SHIFT = 2048
};

void plat_init(void);
void plat_fpu_quiet(void);      /* every thread: bad float maths must not trap */
void plat_log(const char *fmt, ...);
void plat_log_flush(void);       /* writes the waiting lines to the card now */
void plat_exit(void);

/* Whole file into memory. Returns 0 on success. */
int plat_read_file(const char *path, void **data, int *size);
void plat_free_file(void *data);

uint32_t plat_time_ms(void);
uint32_t plat_time_us(void);
uint32_t plat_wall_ms(void);
int plat_free_mem_kb(void);
int plat_heap_free_kb(void);

/* Main-thread allocation for large blocks.  When the heap is short they call
 * the reclaim hook (which drops the least recently used image cache entry and
 * returns 0 when nothing is left) and try again.  must is 0 while only the
 * reserve is short and 1 when the allocation itself failed. */
void plat_set_reclaim(int (*fn)(int must));
void *plat_alloc(size_t bytes);
void *plat_realloc(void *p, size_t bytes);
void plat_vblank(void);
int plat_buttons(void);

/* Presents an RGB565 buffer scaled to the screen (kept for the render phase). */
void plat_present_rgb565(const uint16_t *fb, int w, int h);

/* Direct back-buffer access: write 480x272 pixels with the returned stride,
 * then call plat_end_frame(). Avoids the intermediate 480x272 copy. */
uint16_t *plat_begin_frame(int *stride);
void plat_end_frame(void);

/* The graphics chip (GE) composes one 480x272 frame from an RGBA picture:
 * + fog, x light, + or - tone; then the done rectangles without any of it.
 * fog and light are 128x128 RGBA grids with one texel per 4 pixels.  The CPU
 * may go on at once but must not touch the buffers before plat_gpu_wait(). */
/* A picture over the toned scene: its texels from (u, v) on, du and dv per
 * pixel, in the box x0..x1, y0..y1. */
#define PLAT_PICS 8
typedef struct {
    const void *px;                     /* RGBA, 16 byte aligned */
    int w, h, stride;                   /* stride: a multiple of 4, h <= 512 */
    short x0, y0, x1, y1;
    float u, v, du, dv;
    int alpha;                          /* 1..255 */
} plat_pic;

typedef struct {
    const void *px;                     /* 480x272, 16 byte aligned */
    const void *fog, *light;            /* or NULL */
    int tone[3];                        /* -255..255 */
    int pics;
    const plat_pic *pic;
    int bars;                           /* 0..256: how black the sides become */
    const void *cover;                  /* 480x272: these pixels and nothing else */
    int cover_y;                        /* from this row on; or NULL */
    const plat_pic *window;             /* last, over everything; or NULL */
    int rects;
    struct { short x0, y0, x1, y1; } rect[16];
} plat_scene;
void plat_gpu_present(const plat_scene *s);
void plat_gpu_wait(void);
void plat_gpu_freeing(void);            /* a picture's pixels are about to go */
/* The GE copies w x h RGBA pixels from (sx, sy) of a picture sw wide.  Both
 * must not be touched before plat_gpu_copy_wait(). */
void plat_gpu_copy(void *dst, int w, int h, const void *src, int sw, int sx, int sy);
void plat_gpu_copy_wait(void);
const uint32_t *plat_gpu_front(void);   /* tests: the last finished frame, stride 512 */
unsigned plat_ge_us(void);              /* time spent waiting for the GE so far */

unsigned plat_vblank_us(void);   /* time spent waiting for the display so far */
extern int plat_log_off;        /* for tests that would log too much */

#endif
