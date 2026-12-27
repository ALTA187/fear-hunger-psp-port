#include "json.h"
#include "plat.h"

#include <stdlib.h>
#include <string.h>

static void skip_ws(const char *s, int len, int *p)
{
    while (*p < len) {
        char c = s[*p];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            (*p)++;
        else
            break;
    }
}

static int push(json_doc *d, int type, int start, int end, int parent)
{
    if (d->count == d->cap) {
        int ncap = d->cap ? d->cap + d->cap / 2 + 32 : 512;
        jtok *n = (jtok *)plat_realloc(d->toks, (size_t)ncap * sizeof(jtok));
        if (!n)
            return -1;
        d->toks = n;
        d->cap = ncap;
    }
    int i = d->count++;
    jtok *t = &d->toks[i];
    t->type = (unsigned char)type;
    t->start = start;
    t->end = end;
    t->parent = parent;
    t->size = 0;
    t->first_child = -1;
    t->last_child = -1;
    t->next = -1;
    if (parent >= 0) {
        jtok *p = &d->toks[parent];
        if (p->last_child >= 0)
            d->toks[p->last_child].next = i;
        else
            p->first_child = i;
        p->last_child = i;
        p->size++;
    }
    return i;
}

static int parse_value(json_doc *d, int *p, int parent);

static int parse_string(json_doc *d, int *p, int parent)
{
    const char *s = d->text;
    int len = d->len;
    int start = ++(*p);
    while (*p < len) {
        char c = s[*p];
        if (c == '\\') {
            if (*p + 1 >= len)
                return -1;
            *p += 2;
            continue;
        }
        if (c == '"')
            break;
        (*p)++;
    }
    if (*p >= len)
        return -1;
    int end = *p;
    (*p)++;
    return push(d, J_STR, start, end, parent);
}

static int parse_object(json_doc *d, int *p, int parent)
{
    const char *s = d->text;
    int obj = push(d, J_OBJ, *p, -1, parent);
    if (obj < 0)
        return -1;
    (*p)++;
    skip_ws(s, d->len, p);
    if (*p < d->len && s[*p] == '}') {
        (*p)++;
        return obj;
    }
    for (;;) {
        skip_ws(s, d->len, p);
        if (*p >= d->len || s[*p] != '"')
            return -1;
        if (parse_string(d, p, obj) < 0)
            return -1;
        skip_ws(s, d->len, p);
        if (*p >= d->len || s[*p] != ':')
            return -1;
        (*p)++;
        if (parse_value(d, p, obj) < 0)
            return -1;
        skip_ws(s, d->len, p);
        if (*p >= d->len)
            return -1;
        if (s[*p] == ',') {
            (*p)++;
            continue;
        }
        if (s[*p] == '}') {
            (*p)++;
            return obj;
        }
        return -1;
    }
}

static int parse_array(json_doc *d, int *p, int parent)
{
    const char *s = d->text;
    int arr = push(d, J_ARR, *p, -1, parent);
    if (arr < 0)
        return -1;
    (*p)++;
    skip_ws(s, d->len, p);
    if (*p < d->len && s[*p] == ']') {
        (*p)++;
        return arr;
    }
    for (;;) {
        if (parse_value(d, p, arr) < 0)
            return -1;
        skip_ws(s, d->len, p);
        if (*p >= d->len)
            return -1;
        if (s[*p] == ',') {
            (*p)++;
            continue;
        }
        if (s[*p] == ']') {
            (*p)++;
            return arr;
        }
        return -1;
    }
}

static int parse_prim(json_doc *d, int *p, int parent)
{
    const char *s = d->text;
    int start = *p;
    while (*p < d->len) {
        char c = s[*p];
        if (c == ',' || c == ']' || c == '}' || c == ' ' || c == '\t' ||
            c == '\n' || c == '\r')
            break;
        (*p)++;
    }
    if (*p == start)
        return -1;
    return push(d, J_PRIM, start, *p, parent);
}

static int parse_value(json_doc *d, int *p, int parent)
{
    skip_ws(d->text, d->len, p);
    if (*p >= d->len)
        return -1;
    switch (d->text[*p]) {
    case '{':
        return parse_object(d, p, parent);
    case '[':
        return parse_array(d, p, parent);
    case '"':
        return parse_string(d, p, parent);
    default:
        return parse_prim(d, p, parent);
    }
}

int json_parse(json_doc *doc, const char *text, int len)
{
    memset(doc, 0, sizeof(*doc));
    doc->text = text;
    doc->len = len;
    int p = 0;
    /* Optional UTF-8 BOM. */
    if (len >= 3 && (unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        p = 3;
    if (parse_value(doc, &p, -1) < 0) {
        doc->error = -1;
        return -1;
    }
    return 0;
}

void json_free(json_doc *doc)
{
    free(doc->toks);
    doc->toks = NULL;
    doc->count = doc->cap = 0;
}

int json_first(const json_doc *doc, int container)
{
    if (container < 0 || container >= doc->count)
        return -1;
    return doc->toks[container].first_child;
}

int json_next(const json_doc *doc, int tok)
{
    if (tok < 0 || tok >= doc->count)
        return -1;
    return doc->toks[tok].next;
}

int json_count(const json_doc *doc, int container)
{
    if (container < 0 || container >= doc->count)
        return 0;
    const jtok *t = &doc->toks[container];
    if (t->type == J_OBJ)
        return t->size / 2;
    if (t->type == J_ARR)
        return t->size;
    return 0;
}

int json_at(const json_doc *doc, int container, int index)
{
    if (index < 0)
        return -1;
    int t = json_first(doc, container);
    if (t < 0)
        return -1;
    /* Arrays of plain values (tile data, flags) sit in consecutive tokens. */
    const jtok *c = &doc->toks[container];
    if (c->last_child - c->first_child == c->size - 1)
        return index < c->size ? t + index : -1;
    for (int i = 0; i < index && t >= 0; i++)
        t = json_next(doc, t);
    return t;
}

static int key_equals(const json_doc *doc, int tok, const char *key)
{
    const jtok *t = &doc->toks[tok];
    int n = t->end - t->start;
    if (n != (int)strlen(key))
        return 0;
    return memcmp(doc->text + t->start, key, (size_t)n) == 0;
}

int json_get(const json_doc *doc, int obj, const char *key)
{
    if (obj < 0 || obj >= doc->count || doc->toks[obj].type != J_OBJ)
        return -1;
    for (int t = json_first(doc, obj); t >= 0; t = json_next(doc, t)) {
        if (!key_equals(doc, t, key))
            continue;
        return json_next(doc, t);
    }
    return -1;
}

int json_get_path(const json_doc *doc, int obj, const char *const *path, int n)
{
    int t = obj;
    for (int i = 0; i < n && t >= 0; i++)
        t = json_get(doc, t, path[i]);
    return t;
}

int json_int(const json_doc *doc, int tok, int *out)
{
    if (tok < 0 || tok >= doc->count)
        return -1;
    const jtok *t = &doc->toks[tok];
    char buf[32];
    int n = t->end - t->start;
    if (n <= 0 || n >= (int)sizeof(buf) || t->type != J_PRIM)
        return -1;
    memcpy(buf, doc->text + t->start, (size_t)n);
    buf[n] = 0;
    if (!strcmp(buf, "true")) {
        *out = 1;
        return 0;
    }
    if (!strcmp(buf, "false")) {
        *out = 0;
        return 0;
    }
    char *endp = NULL;
    long v = strtol(buf, &endp, 10);
    if (endp == buf)
        return -1;
    *out = (int)v;
    return 0;
}

int json_double(const json_doc *doc, int tok, double *out)
{
    if (tok < 0 || tok >= doc->count)
        return -1;
    const jtok *t = &doc->toks[tok];
    char buf[64];
    int n = t->end - t->start;
    if (n <= 0 || n >= (int)sizeof(buf) || t->type != J_PRIM)
        return -1;
    memcpy(buf, doc->text + t->start, (size_t)n);
    buf[n] = 0;
    char *endp = NULL;
    double v = strtod(buf, &endp);
    if (endp == buf)
        return -1;
    *out = v;
    return 0;
}

static int hex4(const char *s)
{
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        int d;
        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (c >= 'a' && c <= 'f')
            d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            d = c - 'A' + 10;
        else
            return -1;
        v = (v << 4) | d;
    }
    return v;
}

static int put_utf8(char *out, int cap, int n, unsigned cp)
{
    if (cp < 0x80) {
        if (n + 1 > cap)
            return -1;
        out[n++] = (char)cp;
    } else if (cp < 0x800) {
        if (n + 2 > cap)
            return -1;
        out[n++] = (char)(0xC0 | (cp >> 6));
        out[n++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        if (n + 3 > cap)
            return -1;
        out[n++] = (char)(0xE0 | (cp >> 12));
        out[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[n++] = (char)(0x80 | (cp & 0x3F));
    } else {
        if (n + 4 > cap)
            return -1;
        out[n++] = (char)(0xF0 | (cp >> 18));
        out[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[n++] = (char)(0x80 | (cp & 0x3F));
    }
    return n;
}

int json_string(const json_doc *doc, int tok, char *out, int cap)
{
    if (cap <= 0)
        return 0;
    if (tok < 0 || tok >= doc->count) {
        out[0] = 0;
        return 0;
    }
    const jtok *t = &doc->toks[tok];
    const char *s = doc->text;
    int n = 0;
    for (int i = t->start; i < t->end; i++) {
        char c = s[i];
        if (c != '\\') {
            if (n + 1 >= cap)
                break;
            out[n++] = c;
            continue;
        }
        i++;
        if (i >= t->end)
            break;
        char e = s[i];
        char lit = 0;
        switch (e) {
        case '"': lit = '"'; break;
        case '\\': lit = '\\'; break;
        case '/': lit = '/'; break;
        case 'b': lit = '\b'; break;
        case 'f': lit = '\f'; break;
        case 'n': lit = '\n'; break;
        case 'r': lit = '\r'; break;
        case 't': lit = '\t'; break;
        case 'u':
            if (i + 4 < t->end) {
                int cp = hex4(s + i + 1);
                i += 4;
                if (cp < 0)
                    break;
                if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < t->end &&
                    s[i + 1] == '\\' && s[i + 2] == 'u') {
                    int lo = hex4(s + i + 3);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        i += 6;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                }
                n = put_utf8(out, cap - 1, n, (unsigned)cp);
                if (n < 0) {
                    n = 0;
                    goto done;
                }
            }
            continue;
        default:
            lit = e;
            break;
        }
        if (n + 1 >= cap)
            break;
        out[n++] = lit;
    }
done:
    out[n] = 0;
    return n;
}
