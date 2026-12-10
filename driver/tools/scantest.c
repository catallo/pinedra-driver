/* scantest.c - src/scan.c on the host (tools/scantest.sh): for rates from 40 to 70 a second in
 * thousandths and the rates of real systems, every entry decoded as the core takes it
 * (rtl/core/scanout.sv: [8:0] periods of 25 MHz a line, [15:9] lines a field, signed), the rate
 * worked out again from doc/CORE.md section 7's timing, and the bounds checked: the line rate, the
 * back porches beyond the scanout's blanking, the fields' lines, which modes take which rates. Prints
 * the tables of the named systems (the entries as tb_scanout's +scanN= takes them). Both ways: half
 * pixels at 15 kHz (cores from 1.6.3) and whole ones (older cores, whose 15 kHz lines must have an
 * even number of periods). */
#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "../src/scan.h"

/* the modes as doc/CORE.md lists them, written out again here: periods a pixel, pixels a line, lines
 * a field (the upper field's), the field sync's end, the line sync's end, interlaced */
static const struct { const char *name; int pp, px, lines, vse, hse, il, khz_lo10, khz_hi10, lo, hi; } T[5] = {
    { "480p", 1, 794, 525, 492, 749, 0, 310, 318, 53, 63 },
    { "480i", 2, 794, 263, 246, 722, 1, 153, 160, 53, 63 },
    { "240p", 2, 796, 262, 246, 722, 0, 153, 160, 53, 63 },
    { "576i", 2, 800, 313, 293, 725, 1, 153, 160, 47, 53 },
    { "288p", 2, 801, 312, 293, 725, 0, 153, 160, 47, 53 },
};

static double worst[2][5];             /* the most off within a mode's reach: whole pixels at 15 kHz, half too */

static int sx(unsigned v, int bits) { return (int)(v & (1u << (bits - 1)) ? v - (1u << bits) : v); }

static int check(double hz, int half, int quiet)
{
    uint16_t e[5];
    double got[5];
    int bad = 0, mask = pnd_scan_table(hz, half, e, got), n = __builtin_popcount((unsigned)mask);
    for (int m = 0; m < 5; m++) {
        int ld = sx(e[m] & 0x1FF, 9), nd = sx(e[m] >> 9, 7);
        int lp = T[m].pp * T[m].px + ld, lines = T[m].lines + nd;
        double r = T[m].il ? 50e6 / ((double)lp * (2 * lines - 1)) : 25e6 / ((double)lp * lines);
        double khz = 25e3 / lp;
        int takes = hz >= T[m].lo && hz <= T[m].hi;
        if (takes != (mask >> m & 1)) {
            printf("FAIL %.3f %s: the mask says %d\n", hz, T[m].name, mask >> m & 1);
            bad++;
        }
        int guard = T[m].pp == 1 ? 16 : 8, hguard = T[m].pp == 1 ? 16 : 24;
        if (fabs(r - got[m]) > 1e-9) {
            printf("FAIL %.3f %s: the entry %04x gives %.6f, scan.c says %.6f\n", hz, T[m].name, e[m], r, got[m]);
            bad++;
        }
        if (!takes && e[m]) {
            printf("FAIL %.3f %s: an entry %04x for a rate the mode does not take\n", hz, T[m].name, e[m]);
            bad++;
        }
        if (takes && e[m] == 0 && fabs(r - hz) > (T[m].pp == 1 ? 0.02 : 0.01)) {    /* its own is near enough */
            printf("FAIL %.3f %s: no entry, the mode's own %.4f\n", hz, T[m].name, r);
            bad++;
        }
        if (e[m] && (khz * 10 < T[m].khz_lo10 - 1e-9 || khz * 10 > T[m].khz_hi10 + 1e-9)) {
            printf("FAIL %.3f %s: line rate %.3f kHz\n", hz, T[m].name, khz);
            bad++;
        }
        /* the back porches beyond the blanking after the syncs: time taken comes out of the front
         * porches first (480p 7 lines and 8 pixels, 15 kHz 16 pixels or 18 at 50 Hz, no lines), the
         * rest out of them; the syncs move by what the front porches give (rtl/core/scanout.sv) */
        int lpx = ld >= 0 ? ld / T[m].pp : -((-ld + T[m].pp - 1) / T[m].pp);   /* floor, as the core's shift */
        int hfp = T[m].pp == 1 ? 8 : T[m].lo < 50 ? 18 : 16, vfp = T[m].pp == 1 ? 7 : 0;
        int hsh = lpx < -hfp ? -hfp : lpx, vsh = nd < -vfp ? -vfp : nd;
        int bp_lines = T[m].lines + nd - (T[m].vse + vsh), bp_px = T[m].px + lpx - (T[m].hse + hsh);
        if (bp_lines < guard) {
            printf("FAIL %.3f %s: %d lines after the field sync\n", hz, T[m].name, bp_lines);
            bad++;
        }
        if (bp_px < hguard) {
            printf("FAIL %.3f %s: %d pixels after the line sync\n", hz, T[m].name, bp_px);
            bad++;
        }
        if (!half && T[m].pp == 2 && (ld & 1)) {        /* a core before 1.6.3: whole pixels at 15 kHz */
            printf("FAIL %.3f %s: %d periods added to a line, half a pixel, for a core before 1.6.3\n", hz, T[m].name, ld);
            bad++;
        }
        if (ld < -256 || ld > 255 || nd < -64 || nd > 63) {
            printf("FAIL %.3f %s: entry out of the core's fields\n", hz, T[m].name);
            bad++;
        }
        /* inside the mode's reach the rate comes this near: within 0.01 at 15 kHz (the nearest pair
         * there is and scan.c's 0.002 for a line kept nearer), 0.02 at 31 kHz (whole pixels in a
         * narrow band of line rates), 0.03 with whole pixels at 15 kHz; the worst of each mode is
         * printed at the end */
        double tol = T[m].pp == 1 ? 0.02 : half ? 0.01 : 0.03;
        int inner = hz > T[m].lo + 1 && hz < T[m].hi - 1 && !(m == 0 && (hz < 53.2 || hz > 62.4));
        if (e[m] && inner && fabs(r - hz) > worst[half][m])
            worst[half][m] = fabs(r - hz);
        if (e[m] && fabs(r - hz) > tol && inner) {
            printf("FAIL %.3f %s: %.5f, %.5f off\n", hz, T[m].name, r, r - hz);
            bad++;
        }
        if (!quiet)
            printf("  %s %04x  ld %+4d nd %+3d  %4d periods x %3d lines  %.3f kHz  %8.4f Hz%s\n", T[m].name, e[m], ld,
                   nd, lp, lines, khz, r, e[m] ? "" : "  (its own)");
    }
    if (!quiet)
        printf("  %d modes take it\n", n);
    return bad;
}

int main(void)
{
    static const struct { const char *what; double hz; } S[] = {
        { "Naomi, NTSC consoles (59.94)", 59.94 }, { "Dreamcast in 480i", 59.94 }, { "Neo Geo", 59.185 }, { "CPS-1/2", 59.637 },
        { "NES, SNES", 60.0988 }, { "Mega Drive", 59.922 }, { "an arcade board at 54.7", 54.706 },
        { "a PAL console", 50.0 }, { "an Amiga in PAL", 49.92 }, { "60 exactly", 60.0 },
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof S / sizeof S[0]; i++) {
        printf("%s: %.4f\n", S[i].what, S[i].hz);
        bad += check(S[i].hz, 1, 0);
        printf("  with whole pixels at 15 kHz (a core before 1.6.3):\n");
        bad += check(S[i].hz, 0, 0);
    }
    for (int k = 40000; k <= 70000; k++)
        bad += check(k / 1000.0, 1, 1) + check(k / 1000.0, 0, 1);
    for (int m = 0; m < 5; m++)
        printf("%s: at most %.4f off within its reach, %.4f with whole pixels\n", T[m].name, worst[1][m], worst[0][m]);
    printf(bad ? "scantest: %d failures\n" : "scantest: ok\n", bad);
    return bad != 0;
}
