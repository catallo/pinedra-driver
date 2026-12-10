/* scan.c - The analog output's refresh as a program asks for it (doc/CORE.md section 7, "Refresh set
 * by a program"; core 1.4.0, identity level 18). An emulator shows its system's frames at the
 * system's own rate: 59.94 a second for a Naomi or an NTSC console, 59.18 for a Neo Geo, 54.7 for
 * some arcade boards. The core's scanout lengthens or shortens its lines by periods of the 25 MHz
 * clock its video is sampled with (a pixel at 31 kHz, half of one at 15 kHz) and its fields by whole
 * lines, a pair of numbers for each of its five modes; HDMI follows the analog output's rate where
 * MiSTer.ini has vsync_adjust=1 or 2. This file finds the pairs (pure, the host checks it:
 * tools/scantest.c); dev.c stores them, glue.c's pnd_gl_set_refresh and PND_SCAN_HZ ask.
 *
 * For each mode, every pair within what CRTs take is tried, and the one whose rate comes nearest
 * wins (the nearer to the mode's own line, then the fewer lines changed, where two come as near):
 *   - the line rate stays between 31.0 and 31.8 kHz at 31 kHz, 15.3 and 16.0 kHz at 15 kHz;
 *   - time taken comes out of the front porches first (the scanout's rule: the picture keeps its
 *     place), and the back porches are not shortened into the lines and pixels the scanout blanks
 *     after a sync (16 lines and pixels at 31 kHz, 8 lines and 24 pixels at 15 kHz), the line by at most 256
 *     periods either way, the field by at most 64 lines fewer and 63 more (the core's fields);
 *   - a mode takes rates near its own only: the 60 Hz modes 53 to 63 a second, the 50 Hz modes 47
 *     to 53, so a player's choice of a 50 Hz TV mode (or 60) is kept: a PAL game's 50 a second
 *     leaves the 60 Hz modes as they are, as an NTSC game's 59.94 leaves the 50 Hz ones.
 * Within those bounds a rate comes within 0.01 a second of the one asked for at 15 kHz, 0.02 at 31
 * kHz (whole pixels in a narrow band of line rates: some 13 line counts fit), the rates of real
 * systems far nearer (59.94: 0.0013 at most, tools/scantest.c prints them); at their ends
 * (480p reaches about 52.8 to 62.6) the nearest one there is. Of the pairs within 0.002 of the
 * nearest, the one that changes the line least. A core before 1.6.3 (identity level 21) gets whole
 * pixels at 15 kHz (half 0): its framework shows a line half a pixel longer as lines a pixel apart
 * in turn; the rates then come within 0.03 there. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#include "scan.h"

#define SCAN_TOL 0.002                  /* frames a second that make no difference (a frame in 8 minutes) */

/* the scanout's modes as doc/CORE.md section 7 lists them: periods of 25 MHz a pixel; pixels a line;
 * lines a field (of the upper lines, interlaced); the lines and pixels time taken may remove: what
 * the front porch gives (the scanout's own room there: 480p 7 lines and 8 pixels, 15 kHz 16 pixels,
 * 18 at 50 Hz, no lines) and the back porch beyond its blanking after the syncs; the rates the mode
 * takes */
static const struct {
    int il, pp, px, lines, bp_lines, bp_px;
    double lo, hi, khz_lo, khz_hi;
} M[PND_SCAN_MODES] = {
    { 0, 1, 794, 525, 7 + 525 - 492 - 16, 8 + 794 - 749 - 16, 53, 63, 31.0, 31.8 },    /* 480p, 59.974 */
    { 1, 2, 794, 263, 0 + 263 - 246 - 8, 16 + 794 - 722 - 24, 53, 63, 15.3, 16.0 },    /* 480i, 59.974 */
    { 0, 2, 796, 262, 0 + 262 - 246 - 8, 16 + 796 - 722 - 24, 53, 63, 15.3, 16.0 },    /* 240p, 59.937 */
    { 1, 2, 800, 313, 0 + 313 - 293 - 8, 18 + 800 - 725 - 24, 47, 53, 15.3, 16.0 },    /* 576i, 50.000 */
    { 0, 2, 801, 312, 0 + 312 - 293 - 8, 18 + 801 - 725 - 24, 47, 53, 15.3, 16.0 },    /* 288p, 50.018 */
};

/* fields a second with a line of lp periods and n lines a field */
static double rate(int m, int lp, int n)
{
    return M[m].il ? 50e6 / ((double)lp * (2 * n - 1)) : 25e6 / ((double)lp * n);
}

double pnd_scan_default(int m)
{
    return rate(m, M[m].pp * M[m].px, M[m].lines);
}

int pnd_scan_table(double hz, int half, uint16_t e[PND_SCAN_MODES], double got[PND_SCAN_MODES])
{
    int set = 0;
    for (int m = 0; m < PND_SCAN_MODES; m++) {
        int l0 = M[m].pp * M[m].px;
        e[m] = 0;
        got[m] = rate(m, l0, M[m].lines);
        if (!(hz >= M[m].lo && hz <= M[m].hi))
            continue;
        /* the line's bounds: the CRT's line rate, the back porch beyond the blanking, the field */
        int lmin = (int)ceil(25e3 / M[m].khz_hi), lmax = (int)floor(25e3 / M[m].khz_lo);
        if (lmin < l0 - M[m].pp * M[m].bp_px)
            lmin = l0 - M[m].pp * M[m].bp_px;
        if (lmin < l0 - 256)
            lmin = l0 - 256;
        if (lmax > l0 + 255)
            lmax = l0 + 255;
        /* whole pixels at 15 kHz for a core before 1.6.3: its framework takes a pixel every other
         * period of a clock that runs free, so a line half a pixel longer came out a period longer
         * and shorter in turn, and on a CRT every other line stood half a pixel aside (vertical
         * edges wobbled at 480i, stood jagged at 240p) */
        int step = !half && M[m].pp == 2 ? 2 : 1;
        if (step == 2)
            lmin += lmin & 1, lmax -= lmax & 1;     /* the modes' own lines are even */
        int nmin = M[m].lines - (M[m].bp_lines < 64 ? M[m].bp_lines : 64), nmax = M[m].lines + 63;
        /* two passes over the pairs: the nearest rate there is, then of the pairs within SCAN_TOL of
         * it the one with the line nearest the mode's own, then the fewest lines changed (a line's
         * rate kept is the CRT's picture kept: its width and place move with it on some sets) */
        double emin = 1e9, best = 1e9;
        int bl = l0, bn = M[m].lines, bcost = 0;
        for (int pass = 0; pass < 2; pass++)
            for (int n = nmin; n <= nmax; n++) {
                /* the line nearest the rate for this many lines, and the ones beside it */
                double ideal = M[m].il ? 50e6 / (hz * (2 * n - 1)) : 25e6 / (hz * n);
                int c = step * (int)lround(ideal / step);
                for (int k = c - step; k <= c + step; k += step) {
                    int lp = k < lmin ? lmin : k > lmax ? lmax : k;     /* at the bounds: the nearest within */
                    double err = fabs(rate(m, lp, n) - hz);
                    if (pass == 0) {
                        if (err < emin)
                            emin = err;
                        continue;
                    }
                    int cost = abs(lp - l0) * 1000 + abs(n - M[m].lines);
                    if (err <= emin + SCAN_TOL && (best > 1e8 || cost < bcost))
                        best = err, bl = lp, bn = n, bcost = cost;
                }
            }
        if (best > 1e8)
            continue;
        e[m] = (uint16_t)(((unsigned)(bn - M[m].lines) & 0x7F) << 9 | ((unsigned)(bl - l0) & 0x1FF));
        got[m] = rate(m, bl, bn);
        set |= 1 << m;
    }
    return set;
}
