/* mattest.c - glTranslate's and glScale's matrix products (gl_state.c, mat_translate and mat_scale:
 * the terms with a zero factor left out, 0.5.31) against the full product (mat_mult) with the same
 * matrix: the same bits, for random matrices and vectors with zeros of both signs, infinities, NaNs,
 * subnormals and any bit pattern among their elements. Prints the count of products and of those
 * that differ; status 1 when one does. Host and ARM (the A9's VFP):
 *
 *     mattest            8,000,000 products, some seconds */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/gl_int.h"
static uint64_t st = 88172645463325252ull;
static uint64_t rnd(void) { st ^= st << 13; st ^= st >> 7; st ^= st << 17; return st; }
static double val(void)
{
    switch (rnd() % 12) {
    case 0: return 0.0;
    case 1: return -0.0;
    case 2: return 1.0;
    case 3: return INFINITY;
    case 4: return -INFINITY;
    case 5: return NAN;
    case 6: return 4.9e-324 * (double)(rnd() % 100);          /* subnormal */
    case 7: return -1e308;
    case 8: { uint64_t u = rnd(); double d; memcpy(&d, &u, 8); return d; }   /* any bits */
    default: return ((double)(rnd() % 2000001) - 1000000.0) / 997.0;
    }
}
int main(void)
{
    long bad = 0, n = 0;
    for (long it = 0; it < 4000000; it++) {
        mstack a, b;
        memset(&a, 0, sizeof a);
        a.n = 1;
        int specials = rnd() % 4;       /* 0: all ordinary values */
        for (int i = 0; i < 16; i++)
            a.s[0].m[i] = specials ? val() : ((double)(rnd() % 2000001) - 1000000.0) / 997.0 * (rnd() % 7 == 0 ? 0.0 : 1.0) * (rnd() % 2 ? 1 : -1);
        double x = rnd() % 3 ? ((double)(rnd() % 20001) - 10000.0) / 7.0 : val();
        double y = rnd() % 3 ? ((double)(rnd() % 20001) - 10000.0) / 7.0 : val();
        double z = rnd() % 3 ? ((double)(rnd() % 20001) - 10000.0) / 7.0 : val();
        for (int op = 0; op < 2; op++) {
            b = a;
            double m[16];
            if (op == 0) {
                double t[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1 };
                memcpy(m, t, sizeof m);
                mat_translate(&a, x, y, z);
            } else {
                double t[16] = { x, 0, 0, 0, 0, y, 0, 0, 0, 0, z, 0, 0, 0, 0, 1 };
                memcpy(m, t, sizeof m);
                mat_scale(&a, x, y, z);
            }
            mat_mult(&b, m);
            n++;
            if (memcmp(a.s[0].m, b.s[0].m, sizeof b.s[0].m) || a.ident[0] != b.ident[0]) {
                if (bad++ < 5) {
                    printf("op %d differs\n", op);
                    for (int i = 0; i < 16; i++) printf("  %d: %a %a\n", i, a.s[0].m[i], b.s[0].m[i]);
                }
            }
            a = b;
        }
    }
    printf("%ld products, %ld differ\n", n, bad);
    return bad != 0;
}
