#include "plat.h"

#include <pspctrl.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <pspgu.h>
#include <pspdmac.h>
#include <pspkernel.h>
#include <psppower.h>
#include <psprtc.h>

#include <kubridge.h>
#include <malloc.h>
#include <unistd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOG_PATH "log.txt"
#define FB_WIDTH 512

/* Log lines wait in g_log_buf; log_thread writes them once a second, so that
 * the game does not wait for the card.  A crash, a save and the end of the
 * program write them at once. */
#define LOG_BUF 8192
static int g_log = -1;
static char g_log_buf[2][LOG_BUF];
static volatile int g_log_n, g_log_side;
static SceUID g_log_sema = -1, g_log_io = -1;
static int g_fb_offset;
static uint16_t *g_fb;
static int g_log_lines;
static SceCtrlData g_pad;

static void screen_line(const char *text)
{
    if (g_log_lines < 26) {
        pspDebugScreenSetXY(0, g_log_lines);
        pspDebugScreenPrintf("%-60s", text);
        g_log_lines++;
    }
}

/* Real hardware stops a thread on invalid operations, x/0 and overflow of
 * floats unless the thread turns those traps off; PPSSPP never does. */
void plat_fpu_quiet(void)
{
    unsigned v;
    __asm__ volatile("cfc1 %0, $31" : "=r"(v));
    v = (v & ~(0x1Fu << 7) & ~(0x3Fu << 12)) | 1u << 24;
    __asm__ volatile("ctc1 %0, $31" : : "r"(v));
}

/* --- crash report --------------------------------------------------------- */
extern char _ftext[], etext[];
static unsigned g_crash[40] __attribute__((aligned(64)));
static int g_crash_fd;

static void crash_line(const char *fmt, ...)
{
    static char b[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(b) - 1)
        n = sizeof(b) - 1;
    if (g_crash_fd >= 0)
        sceIoWrite(g_crash_fd, b, (SceSize)n);
    pspDebugScreenPrintf("%s", b);
}

/* The crashed thread may hold a semaphore: wait for none. */
static void crash_log(void)
{
    if (g_log >= 0 && g_log_n > 0)
        sceIoWrite(g_log, g_log_buf[g_log_side], (SceSize)g_log_n);
    g_log_n = 0;
}

/* Runs on the crashed thread; offsets match work/fearhunger.elf. */
static void crash_report(unsigned *r)
{
    unsigned lo = (unsigned)(uintptr_t)_ftext, hi = (unsigned)(uintptr_t)etext;
    SceKernelThreadInfo ti;
    memset(&ti, 0, sizeof(ti));
    ti.size = sizeof(ti);
    sceKernelReferThreadStatus(sceKernelGetThreadId(), &ti);
    unsigned st = (unsigned)(uintptr_t)ti.stack;
    crash_log();
    g_crash_fd = sceIoOpen("crash.txt", PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    pspDebugScreenInit();
    crash_line("CRASH thread %s cause %u (%08x)\n", ti.name, r[36] >> 2 & 31, r[36]);
    crash_line("epc %08x ra %08x bad %08x fcr31 %08x sr %08x\n", r[37], r[31], r[35], r[38], r[32]);
    crash_line("text %08x..%08x plat_fpu_quiet %08x\n", lo, hi, (unsigned)(uintptr_t)plat_fpu_quiet);
    crash_line("stack %08x size %x sp %08x\n", st, (unsigned)ti.stackSize, r[29]);
    for (int i = 0; i < 32; i += 4)
        crash_line("r%02d %08x %08x %08x %08x\n", i, r[i], r[i + 1], r[i + 2], r[i + 3]);
    unsigned sp = r[29] & ~3u, end = st + (unsigned)ti.stackSize;
    int n = 0;
    if (st && sp >= st)
        for (; sp < end && n < 40; sp += 4) {
            unsigned v = *(unsigned *)(uintptr_t)sp;
            if (v >= lo && v < hi && !(v & 3))
                crash_line(++n % 6 ? "%08x " : "%08x\n", v);
        }
    crash_line("\nsaved to crash.txt\n");
    if (g_crash_fd >= 0)
        sceIoClose(g_crash_fd);
    sceIoSync("ms0:", 0);
    sceKernelDelayThread(15000000);
    sceKernelExitGame();
    sceKernelSleepThread();
}

/* --- HOME ------------------------------------------------------------------ */
static int home_cb(int a, int b, void *c)
{
    (void)a; (void)b; (void)c;
    plat_log_flush();
    sceKernelExitGame();
    return 0;
}

static int home_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    int cb = sceKernelCreateCallback("fh_home", home_cb, NULL);
    sceKernelRegisterExitCallback(cb);
    sceKernelSleepThreadCB();
    return 0;
}

static void crash_init(void)
{
    char path[300];
    if (!getcwd(path, 256))
        return;
    size_t n = strlen(path);
    snprintf(path + n, sizeof(path) - n, "%scrash.prx", n && path[n - 1] == '/' ? "" : "/");
    unsigned arg[2] = {(unsigned)(uintptr_t)g_crash, (unsigned)(uintptr_t)crash_report};
    SceUID id = kuKernelLoadModule(path, 0, NULL);
    int st = -1, rc = id < 0 ? -1 : sceKernelStartModule(id, sizeof(arg), arg, &st, NULL);
    plat_log("crash recorder: %s load %08x start %08x", path, (unsigned)id, (unsigned)rc);
}

static void log_write(int sync)
{
    SceUInt wait = 2000000;
    if (g_log < 0 || sceKernelWaitSema(g_log_io, 1, &wait) < 0)
        return;
    sceKernelWaitSema(g_log_sema, 1, NULL);
    int side = g_log_side, n = g_log_n;
    g_log_side = !side;
    g_log_n = 0;
    sceKernelSignalSema(g_log_sema, 1);
    if (n > 0)
        sceIoWrite(g_log, g_log_buf[side], (SceSize)n);
    if (sync)
        sceIoSync("ms0:", 0);
    sceKernelSignalSema(g_log_io, 1);
}

void plat_log_flush(void)
{
    log_write(1);
}

static int log_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    for (int s = 0;; s++) {
        sceKernelDelayThread(1000000);
        /* While starting up every line must reach the card even if we crash. */
        if (g_log_n > 0)
            log_write(s < 60);
    }
    return 0;
}

void plat_init(void)
{
    plat_fpu_quiet();
    int home = sceKernelCreateThread("fh_home", home_thread, 0x11, 0x1000,
                                     THREAD_ATTR_USER, NULL);
    if (home >= 0)
        sceKernelStartThread(home, 0, NULL);
    pspDebugScreenInit();
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    scePowerSetClockFrequency(333, 333, 166);
    g_fb_offset = 0;
    g_fb = (uint16_t *)sceGeEdramGetAddr();
    sceDisplaySetMode(0, 480, 272);
    sceDisplaySetFrameBuf((void *)((uintptr_t)g_fb + g_fb_offset),
                          FB_WIDTH, PSP_DISPLAY_PIXEL_FORMAT_565,
                          PSP_DISPLAY_SETBUF_NEXTFRAME);
    /* Audio threads log BGM/SE/BGS switches; newlib stdio is not reentrant, so
     * serialize every log write (FILE* + debug screen) behind one semaphore. */
    g_log_sema = sceKernelCreateSema("mvpsp_log", 0, 1, 1, NULL);
    g_log_io = sceKernelCreateSema("mvpsp_logio", 0, 1, 1, NULL);
    g_log = sceIoOpen(LOG_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    int th = sceKernelCreateThread("fh_log", log_thread, 0x19, 0x1000,
                                   THREAD_ATTR_USER, NULL);
    if (th >= 0)
        sceKernelStartThread(th, 0, NULL);
    g_log_lines = 0;
    plat_log("plat: init ok, cwd log %s", LOG_PATH);
    plat_log("mem: free %d KB, max block %d KB",
             sceKernelTotalFreeMemSize() / 1024, sceKernelMaxFreeMemSize() / 1024);
    plat_log("mem: heap free %d KB", plat_heap_free_kb());
    crash_init();
}

int plat_log_off;

void plat_log(const char *fmt, ...)
{
    char buf[1024];
    if (plat_log_off)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (g_log_sema >= 0)
        sceKernelWaitSema(g_log_sema, 1, NULL);
    int n = (int)strlen(buf);
    while (g_log >= 0 && g_log_n + n + 1 > LOG_BUF) {   /* many lines at once */
        sceKernelSignalSema(g_log_sema, 1);
        log_write(0);
        sceKernelWaitSema(g_log_sema, 1, NULL);
    }
    if (g_log >= 0) {
        memcpy(g_log_buf[g_log_side] + g_log_n, buf, (size_t)n);
        g_log_buf[g_log_side][g_log_n + n] = '\n';
        g_log_n += n + 1;
    }
    /* Only what stops the game: the screen stays clean otherwise. */
    if (g_log_lines < 22 && strstr(buf, "FAILED"))
        screen_line(buf);
    if (g_log_sema >= 0)
        sceKernelSignalSema(g_log_sema, 1);
}

void plat_exit(void)
{
    plat_log_flush();
    sceKernelExitGame();
    sceKernelExitDeleteThread(0);
}

int plat_read_file(const char *path, void **data, int *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        plat_log("io: cannot open %s", path);
        return -1;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) {
        fclose(f);
        plat_log("io: empty %s", path);
        return -1;
    }
    void *buf = plat_alloc((size_t)n);
    if (!buf) {
        fclose(f);
        plat_log("io: out of memory for %s (%ld bytes)", path, n);
        return -1;
    }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) {
        free(buf);
        plat_log("io: short read %s", path);
        return -1;
    }
    *data = buf;
    *size = (int)n;
    return 0;
}

void plat_free_file(void *data)
{
    free(data);
}

uint32_t plat_time_ms(void)
{
    return (uint32_t)(sceKernelGetSystemTimeWide() / 1000);
}

uint32_t plat_time_us(void)
{
    return (uint32_t)sceKernelGetSystemTimeWide();
}

uint32_t plat_wall_ms(void)
{
    u64 tick = 0;
    if (sceRtcGetCurrentTick(&tick) < 0 || tick == 0)
        return plat_time_ms();
    return (uint32_t)(tick / 1000);
}

int plat_free_mem_kb(void)
{
    return sceKernelTotalFreeMemSize() / 1024;
}

/* Heap that malloc can still hand out (in total, not in one block).
 * sceKernelTotalFreeMemSize() only sees what is left outside the newlib heap
 * (always ~0.7 MB), so it says nothing about out-of-memory. */
int plat_heap_free_kb(void)
{
    static int total;
    if (!total) {
        /* One-time probe at boot, while the heap is still one free block. */
        size_t lo = 0, hi = 64u << 20;
        while (hi - lo > 65536) {
            size_t mid = (lo + hi) / 2;
            void *volatile p = malloc(mid);   /* volatile: keep the probe */
            if (p) {
                free(p);
                lo = mid;
            } else {
                hi = mid;
            }
        }
        total = (int)((lo + (size_t)mallinfo().uordblks) / 1024);
    }
    return total - (int)(mallinfo().uordblks / 1024);
}

/* Kept free for small and audio-thread allocations (Tremor does not check
 * every malloc), so image caches never eat the heap down to zero. */
#define HEAP_RESERVE_KB 1024

static int (*g_reclaim)(int must);

void plat_set_reclaim(int (*fn)(int must))
{
    g_reclaim = fn;
}

void *plat_realloc(void *p, size_t bytes)
{
    if (g_reclaim && bytes >= 65536) {
        while (plat_heap_free_kb() < (int)(bytes / 1024) + HEAP_RESERVE_KB &&
               g_reclaim(0))
            ;
    }
    for (;;) {
        void *n = realloc(p, bytes);
        if (n || !g_reclaim || !g_reclaim(1))
            return n;
    }
}

void *plat_alloc(size_t bytes)
{
    return plat_realloc(NULL, bytes);
}

void plat_vblank(void)
{
    sceDisplayWaitVblankStart();
}

/* The analog stick pushes one direction, the one it leans to most.  The
 * middle is ignored: a worn stick does not rest at exactly 128. */
#define STICK_DEAD 56

static int stick_buttons(int lx, int ly)
{
    int x = lx - 128, y = ly - 128;
    int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    if (ax < STICK_DEAD && ay < STICK_DEAD)
        return 0;
    if (ax > ay)
        return x < 0 ? PB_LEFT : PB_RIGHT;
    return y < 0 ? PB_UP : PB_DOWN;
}

int plat_buttons(void)
{
    sceCtrlPeekBufferPositive(&g_pad, 1);
    unsigned b = g_pad.Buttons;
    int out = 0;
    if (b & PSP_CTRL_UP)
        out |= PB_UP;
    if (b & PSP_CTRL_DOWN)
        out |= PB_DOWN;
    if (b & PSP_CTRL_LEFT)
        out |= PB_LEFT;
    if (b & PSP_CTRL_RIGHT)
        out |= PB_RIGHT;
    if (b & PSP_CTRL_CROSS)
        out |= PB_OK;
    if (b & PSP_CTRL_CIRCLE)
        out |= PB_CANCEL;
    if (b & PSP_CTRL_SQUARE)
        out |= PB_SHIFT;
    if (b & PSP_CTRL_START)
        out |= PB_START;
    if (b & PSP_CTRL_SELECT)
        out |= PB_MENU;
    if (b & PSP_CTRL_TRIANGLE)
        out |= PB_JUMP;
    if (b & PSP_CTRL_LTRIGGER)
        out |= PB_L;
    if (b & PSP_CTRL_RTRIGGER)
        out |= PB_R;
    if (!(out & (PB_UP | PB_DOWN | PB_LEFT | PB_RIGHT)))  /* D-pad wins */
        out |= stick_buttons(g_pad.Lx, g_pad.Ly);
    return out;
}

void plat_present_rgb565(const uint16_t *fb, int w, int h)
{
    uint16_t *dst =
        (uint16_t *)((uintptr_t)g_fb + (g_fb_offset ? 0 : FB_WIDTH * 272 * 2));
    for (int y = 0; y < 272; y++) {
        int sy = y * h / 272;
        const uint16_t *src = fb + (size_t)sy * w;
        uint16_t *row = dst + (size_t)y * FB_WIDTH;
        for (int x = 0; x < 480; x++)
            row[x] = src[x * w / 480];
    }
    sceDisplaySetFrameBuf(dst, FB_WIDTH, PSP_DISPLAY_PIXEL_FORMAT_565,
                          PSP_DISPLAY_SETBUF_NEXTFRAME);
    g_fb_offset = g_fb_offset ? 0 : FB_WIDTH * 272 * 2;
    sceDisplayWaitVblankStart();
}

static unsigned g_vblank_us, g_ge_us;
static unsigned g_flip_vc;              /* vblank count at the last flip */
static int g_flipped, g_cpu_page;       /* g_cpu_page: the CPU made the shown frame */

/* A flip shows at the next vblank; only then is the other page free. */
static void flip_wait(void)
{
    if (g_flipped && sceDisplayGetVcount() == g_flip_vc) {
        uint32_t t = plat_time_us();
        sceDisplayWaitVblankStart();
        g_vblank_us += plat_time_us() - t;
    }
    g_flipped = 0;
}

static void flip(void *page, int format)
{
    flip_wait();                        /* never two flips in one vblank */
    sceDisplaySetFrameBuf(page, FB_WIDTH, format, PSP_DISPLAY_SETBUF_NEXTFRAME);
    g_flip_vc = sceDisplayGetVcount();
    g_flipped = 1;
}

uint16_t *plat_begin_frame(int *stride)
{
    plat_gpu_wait();
    flip_wait();
    uint16_t *dst =
        (uint16_t *)((uintptr_t)g_fb + (g_fb_offset ? 0 : FB_WIDTH * 272 * 2));
    if (stride)
        *stride = FB_WIDTH;
    return dst;
}

void plat_end_frame(void)
{
    uint16_t *dst =
        (uint16_t *)((uintptr_t)g_fb + (g_fb_offset ? 0 : FB_WIDTH * 272 * 2));
    flip(dst, PSP_DISPLAY_PIXEL_FORMAT_565);
    g_cpu_page = 1;
    g_fb_offset = g_fb_offset ? 0 : FB_WIDTH * 272 * 2;
}

/* --- graphics chip --------------------------------------------------------
 * VRAM: two 16 bit pages for the CPU (above), then two 32 bit pages here. */
#define GPU_PAGE(i) (FB_WIDTH * 272 * 2 * 2 + (i) * FB_WIDTH * 272 * 4)

typedef struct { float u, v, x, y, z; } gpu_vert;
#define GPU_VERT (GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_2D)

static unsigned g_gpu_list[8192] __attribute__((aligned(64)));
static int g_gpu_ready, g_gpu_busy, g_gpu_page;

/* One textured rectangle: texel = pixel * k + o.  The scene is cut into
 * columns of 32 pixels, which suit the GE's small texture cache. */
static void gpu_quad(int x0, int y0, int x1, int y1, float k, float o, int step)
{
    int n = (x1 - x0 + step - 1) / step;
    gpu_vert *v = (gpu_vert *)sceGuGetMemory((int)(n * 2 * (int)sizeof(gpu_vert)));
    gpu_vert *p = v;
    for (int x = x0; x < x1; x += step, p += 2) {
        int e = x + step < x1 ? x + step : x1;
        p[0].x = (float)x;
        p[0].y = (float)y0;
        p[0].u = (float)x * k + o;
        p[0].v = (float)y0 * k + o;
        p[1].x = (float)e;
        p[1].y = (float)y1;
        p[1].u = (float)e * k + o;
        p[1].v = (float)y1 * k + o;
        p[0].z = p[1].z = 0;
    }
    sceGuDrawArray(GU_SPRITES, GPU_VERT, n * 2, NULL, v);
}

static void gpu_fill(unsigned rgb)
{
    struct { short x, y, z; } *v = sceGuGetMemory(2 * 6);
    v[0].x = v[0].y = v[0].z = v[1].z = 0;
    v[1].x = 480;
    v[1].y = 272;
    sceGuColor(0xFF000000u | rgb);
    sceGuDrawArray(GU_SPRITES, GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, NULL, v);
}

static void gpu_scene_tex(const void *px)
{
    sceGuTexMode(GU_PSM_8888, 0, 0, 0);
    sceGuTexImage(0, 512, 512, 480, px);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    sceGuDisable(GU_BLEND);
}

static void gpu_grid_tex(const void *px)
{
    sceGuTexImage(0, 128, 128, 128, px);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuEnable(GU_BLEND);
}

/* One picture, in strips of 32 pixels like gpu_quad(). */
static int g_gpu_pics;                  /* the GE still reads them */

static void gpu_picture(const plat_pic *q)
{
    enum { STEP = 32 };
    sceGuTexMode(GU_PSM_8888, 0, 0, 0);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuColor((unsigned)q->alpha << 24 | 0xFFFFFFu);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    for (int base = 0; base < q->w; base += 256) {
        /* A texture is 512 texels wide at most: a wide picture is drawn in
         * parts of 256, each with the texels after it for the last strip. */
        int last = base + 256 >= q->w, x0 = q->x0, x1 = q->x1;
        while (x0 < x1 && q->u + ((float)(x0 - q->x0) + 0.5f) * q->du < (float)base)
            x0++;
        while (!last && x1 > x0 &&
               q->u + ((float)(x1 - 1 - q->x0) + 0.5f) * q->du >= (float)(base + 256))
            x1--;
        if (x0 >= x1)
            continue;
        sceGuTexImage(0, 512, 512, q->stride, (const unsigned *)q->px + base);
        int n = (x1 - x0 + STEP - 1) / STEP;
        gpu_vert *v = sceGuGetMemory((int)(n * 2 * (int)sizeof(gpu_vert))), *p = v;
        for (int x = x0; x < x1; x += STEP, p += 2) {
            int e = x + STEP < x1 ? x + STEP : x1;
            p[0].x = (float)x;
            p[1].x = (float)e;
            p[0].y = (float)q->y0;
            p[1].y = (float)q->y1;
            p[0].u = q->u + (float)(x - q->x0) * q->du - (float)base;
            p[1].u = q->u + (float)(e - q->x0) * q->du - (float)base;
            p[0].v = q->v;
            p[1].v = q->v + (float)(q->y1 - q->y0) * q->dv;
            p[0].z = p[1].z = 0;
        }
        sceGuDrawArray(GU_SPRITES, GPU_VERT, n * 2, NULL, v);
    }
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
}

static void gpu_bars(int black)
{
    struct { short x, y, z; } *v = sceGuGetMemory(4 * 6);
    memset(v, 0, 4 * 6);
    v[1].x = 62;
    v[2].x = 418;
    v[3].x = 480;
    v[1].y = v[3].y = 272;
    unsigned k = (unsigned)(256 - black);
    k = k > 255 ? 255 : k;
    sceGuDisable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_FIX, GU_FIX, 0, k * 0x10101u);
    sceGuColor(0xFF000000u);
    sceGuDrawArray(GU_SPRITES, GU_VERTEX_16BIT | GU_TRANSFORM_2D, 4, NULL, v);
    sceGuEnable(GU_TEXTURE_2D);
}

void plat_gpu_freeing(void)
{
    if (g_gpu_pics)
        plat_gpu_wait();
}

void plat_gpu_copy(void *dst, int w, int h, const void *src, int sw, int sx, int sy)
{
    plat_gpu_wait();
    if (!g_gpu_ready) {
        sceGuInit();
        g_gpu_ready = 1;
    }
    /* Out of the cache: an old line written back later would spoil the copy. */
    sceKernelDcacheWritebackInvalidateAll();
    sceGuStart(GU_DIRECT, g_gpu_list);
    sceGuCopyImage(GU_PSM_8888, sx, sy, w, h, sw, (void *)(uintptr_t)src, 0, 0, w, dst);
    sceGuTexSync();
    sceGuFinish();
}

void plat_gpu_copy_wait(void)
{
    sceGuSync(GU_SYNC_FINISH, GU_SYNC_WAIT);
}

void plat_gpu_present(const plat_scene *s)
{
    plat_gpu_wait();
    flip_wait();
    if (!g_gpu_ready) {
        sceGuInit();
        g_gpu_ready = 1;
    }
    sceKernelDcacheWritebackAll();
    sceGuStart(GU_DIRECT, g_gpu_list);
    sceGuDrawBufferList(GU_PSM_8888, (void *)(uintptr_t)GPU_PAGE(g_gpu_page), FB_WIDTH);
    sceGuOffset(2048 - 240, 2048 - 136);
    sceGuViewport(2048, 2048, 480, 272);
    sceGuSendCommandi(21, 0);           /* drawing region, else set by sceGuDispBuffer */
    sceGuSendCommandi(22, 271 << 10 | 479);
    sceGuScissor(0, 0, 480, 272);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_ALPHA_TEST);
    sceGuDisable(GU_CULL_FACE);
    sceGuDisable(GU_DITHER);
    sceGuDepthMask(GU_TRUE);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuTexFlush();
    int cy = s->cover ? s->cover_y : 272;
    unsigned add = 0, sub = 0;
    if (cy <= 0)
        goto cover;
    sceGuScissor(0, 0, 480, cy);
    gpu_scene_tex(s->px);
    gpu_quad(0, 0, 480, cy, 1.0f, 0.0f, 32);
    /* Grid point i stands at the left edge of pixel 4i: the middle of texel i. */
    if (s->fog) {
        gpu_grid_tex(s->fog);
        sceGuBlendFunc(GU_ADD, GU_FIX, GU_FIX, 0xFFFFFF, 0xFFFFFF);
        gpu_quad(0, 0, 480, 272, 0.25f, 0.375f, 480);
    }
    if (s->light) {
        gpu_grid_tex(s->light);
        sceGuBlendFunc(GU_ADD, GU_DST_COLOR, GU_FIX, 0, 0);
        gpu_quad(0, 0, 480, 272, 0.25f, 0.375f, 480);
    }
    for (int c = 0; c < 3; c++) {
        int t = s->tone[c];
        if (t > 0)
            add |= (unsigned)(t > 255 ? 255 : t) << (8 * c);
        else if (t < 0)
            sub |= (unsigned)(t < -255 ? 255 : -t) << (8 * c);
    }
    if (add | sub) {
        sceGuDisable(GU_TEXTURE_2D);
        sceGuEnable(GU_BLEND);
        if (add) {
            sceGuBlendFunc(GU_ADD, GU_FIX, GU_FIX, 0xFFFFFF, 0xFFFFFF);
            gpu_fill(add);
        }
        if (sub) {
            sceGuBlendFunc(GU_REVERSE_SUBTRACT, GU_FIX, GU_FIX, 0xFFFFFF, 0xFFFFFF);
            gpu_fill(sub);
        }
        sceGuEnable(GU_TEXTURE_2D);
    }
    for (int i = 0; i < s->pics; i++)
        gpu_picture(&s->pic[i]);
    if (s->bars)
        gpu_bars(s->bars);
    sceGuScissor(0, 0, 480, 272);
cover:
    if (s->cover) {
        gpu_scene_tex(s->cover);
        gpu_quad(0, cy, 480, 272, 1.0f, 0.0f, 32);
    }
    g_gpu_pics = s->pics + (s->window != NULL);
    if (s->rects && (s->fog || s->light || add || sub || s->pics || s->bars || s->cover)) {
        gpu_scene_tex(s->px);
        for (int i = 0; i < s->rects; i++)
            gpu_quad(s->rect[i].x0, s->rect[i].y0, s->rect[i].x1, s->rect[i].y1,
                     1.0f, 0.0f, 32);
    }
    if (s->window)
        gpu_picture(s->window);
    sceGuFinish();
    g_gpu_busy = 1;
}

void plat_gpu_wait(void)
{
    if (!g_gpu_busy)
        return;
    uint32_t t = plat_time_us();
    sceGuSync(GU_SYNC_FINISH, GU_SYNC_WAIT);
    g_ge_us += plat_time_us() - t;
    g_gpu_busy = g_gpu_pics = 0;
    flip((void *)((uintptr_t)g_fb + GPU_PAGE(g_gpu_page)), PSP_DISPLAY_PIXEL_FORMAT_8888);
    g_gpu_page ^= 1;
    g_cpu_page = 0;
}

/* By DMA, so that it is what the GE wrote (also in an emulator). */
const uint32_t *plat_gpu_front(void)
{
    static uint32_t *copy;
    unsigned bytes = FB_WIDTH * 272 * 4;
    plat_gpu_wait();
    if (g_cpu_page)
        return NULL;
    if (!copy && !(copy = memalign(64, bytes)))
        return NULL;
    sceKernelDcacheWritebackInvalidateRange(copy, bytes);
    sceDmacMemcpy(copy, (void *)((uintptr_t)g_fb + GPU_PAGE(g_gpu_page ^ 1)), bytes);
    sceKernelDcacheInvalidateRange(copy, bytes);
    return copy;
}

unsigned plat_ge_us(void)
{
    return g_ge_us;
}

unsigned plat_vblank_us(void)
{
    return g_vblank_us;
}
