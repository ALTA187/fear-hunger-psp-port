/* Compiled event lists (.evb), written by tools/convert_fh.py. */
#ifndef MVPSP_EVB_H
#define MVPSP_EVB_H

#include <stdint.h>

typedef struct {
    uint16_t code;
    uint8_t indent, n;
    uint32_t p;                 /* first parameter word */
} evb_cmd;

/* Columns of a map page. */
enum {
    PG_SW1, PG_SW2, PG_VAR, PG_VARVAL, PG_SELF, PG_ITEM, PG_ACTOR, PG_TRIGGER,
    PG_PRIO, PG_MOVETYPE, PG_SPEED, PG_FREQ, PG_FLAGS, PG_SHEET, PG_INDEX,
    PG_DIR, PG_PATTERN, PG_TILE, PG_LIST, PG_ROUTE, PG_COLS
};

typedef struct {
    void *blob;
    int refs;
    int nlists, ncmds, nwords, nevents, npages, ntiles, strbytes;
    const uint32_t (*lists)[2];
    const evb_cmd *cmds;
    const uint32_t *words;
    const int32_t (*events)[5];
    const int32_t (*pages)[PG_COLS];
    const int16_t *tiles;
    const int32_t (*lights)[4];     /* per event: radius, rgb, id, fire */
    const char *strs;
} evb_t;

/* Returns a file with one reference, or NULL. */
evb_t *evb_load(const char *path);
evb_t *evb_ref(evb_t *e);
void evb_unref(evb_t *e);

/* Parameter words: value << 2 | tag. */
static inline int evb_int(uint32_t w) { return (w & 3) ? 0 : (int32_t)w >> 2; }
const char *evb_str(const evb_t *e, uint32_t w);            /* "" if no string */
const uint32_t *evb_arr(const evb_t *e, uint32_t w, int *n);

#endif
