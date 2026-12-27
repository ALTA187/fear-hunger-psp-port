/* System.json terms.  See terms.h. */
#include "terms.h"

#include <stdio.h>
#include <string.h>

static const char *KEYS[] = {
    "victory", "defeat", "escapeStart", "escapeFailure", "obtainExp",
    "obtainGold", "levelUp", "useItem", "partyName", "actorDamage",
    "actorRecovery", "enemyDamage", "enemyRecovery", "actionFailure"
};
#define KEY_N ((int)(sizeof(KEYS) / sizeof(KEYS[0])))
static char g_text[KEY_N][80];
static char g_currency[24] = " G";

void terms_load(const json_doc *d)
{
    int msgs = json_get(d, json_get(d, 0, "terms"), "messages");
    for (int i = 0; msgs >= 0 && i < KEY_N; i++)
        json_string(d, json_get(d, msgs, KEYS[i]), g_text[i],
                    sizeof(g_text[i]));
    int cur = json_get(d, 0, "currencyUnit");
    if (cur >= 0)
        json_string(d, cur, g_currency, sizeof(g_currency));
}

const char *game_term(const char *key)
{
    for (int i = 0; i < KEY_N; i++)
        if (strcmp(KEYS[i], key) == 0)
            return g_text[i];
    return "";
}

const char *term_currency(void)
{
    return g_currency;
}

void term_fmt(char *out, int cap, const char *fmt, const char *a,
              const char *b, const char *c)
{
    int o = 0;
    for (const char *p = fmt; *p && o < cap - 1; p++) {
        const char *ins = NULL;
        if (*p == '%' && p[1] >= '1' && p[1] <= '3')
            ins = p[1] == '1' ? a : p[1] == '2' ? b : c;
        else if (*p == '\\' && p[1] == 'G')
            ins = g_currency;
        if (!ins) {
            out[o++] = *p;
            continue;
        }
        p++;
        while (*ins && o < cap - 1)
            out[o++] = *ins++;
    }
    out[o] = 0;
}
