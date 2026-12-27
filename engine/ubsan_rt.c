/* Test builds only: reports what real hardware would fault on. */
#include <stdio.h>
#include <math.h>
#include "src/plat.h"
typedef struct { const char *file; unsigned line, col; } loc_t;
static void rep(const char *what, loc_t *l, unsigned long v)
{
    if (l->col == ~0u) return;
    unsigned line = l->line, col = l->col;
    l->col = ~0u;
    plat_log("UBSAN %s %s:%u:%u value %lx", what, l->file, line, col, v);
}
#define H(n, w) void __ubsan_handle_##n(void *d, unsigned long a, unsigned long b) { (void)b; rep(w, d, a); }
H(divrem_overflow, "div")
H(float_cast_overflow, "fcast")
H(out_of_bounds, "bounds")
void __ubsan_handle_type_mismatch_v1(void *d, unsigned long a) { rep("align/null", d, a); }
void __ubsan_handle_nonnull_arg(void *d) { rep("nonnull", d, 0); }
void __ubsan_handle_pointer_overflow(void *d, unsigned long a, unsigned long b) { (void)b; rep("ptr", d, a); }
