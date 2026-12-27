#include "evb.h"
#include "plat.h"

#include <stdlib.h>
#include <string.h>

evb_t *evb_load(const char *path)
{
    void *data = NULL;
    int size = 0;
    if (plat_read_file(path, &data, &size) < 0)
        return NULL;
    const uint32_t *h = data;
    evb_t *e = calloc(1, sizeof(*e));
    if (!e || size < 36 || memcmp(h, "EVB1", 4) != 0) {
        plat_log("evb: bad file %s", path);
        free(e);
        plat_free_file(data);
        return NULL;
    }
    e->blob = data;
    e->refs = 1;
    e->nlists = h[1];
    e->ncmds = h[2];
    e->nwords = h[3];
    e->nevents = h[4];
    e->npages = h[5];
    e->ntiles = h[6];
    e->strbytes = h[7];
    const char *p = (const char *)data + 36;
    e->lists = (const void *)p;   p += e->nlists * 8;
    e->cmds = (const void *)p;    p += e->ncmds * 8;
    e->words = (const void *)p;   p += e->nwords * 4;
    e->events = (const void *)p;  p += e->nevents * 20;
    e->pages = (const void *)p;   p += e->npages * PG_COLS * 4;
    e->tiles = (const void *)p;   p += e->ntiles * 2;
    e->lights = (const void *)p;  p += h[8] * 16;
    e->strs = p;                  p += e->strbytes;
    if (p != (const char *)data + size) {
        plat_log("evb: %s is truncated", path);
        evb_unref(e);
        return NULL;
    }
    return e;
}

evb_t *evb_ref(evb_t *e)
{
    if (e)
        e->refs++;
    return e;
}

void evb_unref(evb_t *e)
{
    if (e && --e->refs == 0) {
        plat_free_file(e->blob);
        free(e);
    }
}

const char *evb_str(const evb_t *e, uint32_t w)
{
    return (w & 3) == 1 && (int)(w >> 2) < e->strbytes ? e->strs + (w >> 2) : "";
}

const uint32_t *evb_arr(const evb_t *e, uint32_t w, int *n)
{
    *n = 0;
    if ((w & 3) != 2 || (int)(w >> 2) >= e->nwords)
        return NULL;
    *n = (int)e->words[w >> 2];
    return e->words + (w >> 2) + 1;
}
