/* Small JSON parser for RPG Maker MV data files.
 *
 * Token array parser (no DOM objects): every value, object key and container
 * becomes one fixed-size token that points into the original text. Object
 * children are stored as key/value pairs in document order.
 *
 * Strings are decoded on demand (json_string) so the hot path allocates only
 * the token array.
 */
#ifndef MVPSP_JSON_H
#define MVPSP_JSON_H

#include <stddef.h>

typedef enum {
    J_UNDEF = 0,
    J_OBJ,
    J_ARR,
    J_STR,
    J_PRIM
} jtype;

typedef struct {
    unsigned char type; /* jtype */
    int start;          /* first byte of the value in the source text */
    int end;            /* one past the last byte (strings exclude quotes) */
    int parent;         /* token index of the container, -1 for the root */
    int size;           /* container: direct children (objects: 2 per member) */
    int first_child;    /* container child list, -1 if empty */
    int last_child;
    int next;           /* next sibling, -1 if last */
} jtok;

typedef struct {
    const char *text;
    int len;
    jtok *toks;
    int count;
    int cap;
    int error;          /* 0 ok, negative on failure */
} json_doc;

/* Parses text into doc->toks. Returns 0 on success. Caller frees doc->toks. */
int json_parse(json_doc *doc, const char *text, int len);

void json_free(json_doc *doc);

/* First child token of a container, or -1. */
int json_first(const json_doc *doc, int container);

/* Next sibling token, or -1. */
int json_next(const json_doc *doc, int tok);

/* Value token for a key in an object, or -1. */
int json_get(const json_doc *doc, int obj, const char *key);

/* Convenience: object member lookup by path segment list, e.g. path {"a","b"} */
int json_get_path(const json_doc *doc, int obj, const char *const *path, int n);

/* Numbers and bools. Returns 0 on success. */
int json_int(const json_doc *doc, int tok, int *out);
int json_double(const json_doc *doc, int tok, double *out);

/* Copies a string value, unescaping \n, \t, \" and \uXXXX into UTF-8.
 * Always NUL terminates. Returns the number of bytes written (without NUL). */
int json_string(const json_doc *doc, int tok, char *out, int cap);

/* Array length / element by index (0-based). */
int json_count(const json_doc *doc, int container);
int json_at(const json_doc *doc, int container, int index);

#endif
