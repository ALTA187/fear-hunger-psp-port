/* The game's own wording: System.json terms and currency unit. */
#ifndef MVPSP_TERMS_H
#define MVPSP_TERMS_H

#include "json.h"

void terms_load(const json_doc *system);
/* terms.messages entry ("victory", ...); "" when unknown. */
const char *game_term(const char *key);
const char *term_currency(void);          /* " Rupiah" */
/* Replaces %1..%3 and \\G. */
void term_fmt(char *out, int cap, const char *fmt, const char *a,
              const char *b, const char *c);

#endif
