/* fogtabtest.c - the fast path's fog tables (gl_fast.c, 0.5.80): the table made by the search that starts
 * at the fog formula's edge of each step against the blind search over all patterns (0.5.67 to 0.5.79), for
 * fog that falls with the distance: linear with start <= end, exp and exp2 with a density of 0 or more.
 * Settings: the edges (a density of 0, start = end, a negative start, the largest floats) and 30,000
 * random ones over many orders of magnitude, Duke Nukem 3D's range among them. Emulated, without the driver
 * thread. Prints how many settings and the time a table takes each way; status 0 when every table is the
 * same both ways. */
#define _GNU_SOURCE
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int fog_table_check(int how);

static unsigned long long seed = 20261213;
static double rnd01(void)
{
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return (double)(seed >> 11) / 9007199254740992.0;
}
/* log-uniform in [lo, hi] */
static double logu(double lo, double hi) { return lo * pow(hi / lo, rnd01()); }

static long checked, differ;

static void check(GLenum mode, double density, double start, double end)
{
    glFogi(GL_FOG_MODE, (GLint)mode);
    glFogf(GL_FOG_DENSITY, (GLfloat)density);
    glFogf(GL_FOG_START, (GLfloat)start);
    glFogf(GL_FOG_END, (GLfloat)end);
    checked++;
    if (!fog_table_check(0)) {
        if (differ++ < 10)
            printf("fogtabtest: differs: mode 0x%x density %g start %g end %g\n", mode, density, start, end);
    }
}

static double ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

int main(void)
{
    pnd_dev *dev = dev_open(1, 0);
    pnd_gl_config cfg = { 320, 240, 1, 1, 2, { 1.0, 1.0 }, NULL, NULL, 0, 1, 0, 0, 0, 0, 0 };
    pnd_gl_create(dev, &cfg);
    glEnable(GL_FOG);
    /* the edges */
    const double dens[] = { 0.0, 1e-30, 1e-12, 1e-6, 0.0001, 0.001, 0.0035, 0.01, 0.1, 0.5, 1.0, 2.0, 10.0, 1e3, 1e6,
                            1e12, 1e30, 3e38 };
    for (unsigned i = 0; i < sizeof dens / sizeof dens[0]; i++) {
        check(GL_EXP, dens[i], 0, 1);
        check(GL_EXP2, dens[i], 0, 1);
    }
    const double se[][2] = { { 0, 0 }, { 1, 1 }, { 0, 1 }, { -5, 5 }, { -100, -50 }, { 0, 1e-30 }, { 0, 3e38 },
                             { 1e30, 3e38 }, { 100, 100.5 }, { 0.5, 2048 }, { 1000, 1000 }, { -3e38, 3e38 } };
    for (unsigned i = 0; i < sizeof se / sizeof se[0]; i++)
        check(GL_LINEAR, 1.0, se[i][0], se[i][1]);
    /* random ones */
    for (int i = 0; i < 10000; i++) {
        check(GL_EXP, logu(1e-9, 1e6), 0, 1);
        check(GL_EXP2, logu(1e-9, 1e6), 0, 1);
        double s = rnd01() < 0.2 ? 0.0 : (rnd01() < 0.5 ? -1 : 1) * logu(1e-3, 1e6);
        double d = rnd01() < 0.05 ? 0.0 : logu(1e-6, 1e7);
        check(GL_LINEAR, 1.0, s, s + d);
    }
    /* the time of a table each way, on exp fog of Duke's kind */
    glFogi(GL_FOG_MODE, GL_EXP2);
    glFogf(GL_FOG_DENSITY, 0.0035f);
    int n = 500;
    double t0 = ms();
    for (int i = 0; i < n; i++)
        fog_table_check(1);
    double t1 = ms();
    for (int i = 0; i < n; i++)
        fog_table_check(2);
    double t2 = ms();
    printf("fogtabtest: %ld fog settings, %ld tables differ; a table %.4f ms from the formula, %.4f ms blind on this "
           "machine\n", checked, differ, (t1 - t0) / n, (t2 - t1) / n);
    if (differ) {
        printf("fogtabtest: FAILED\n");
        return 1;
    }
    printf("fogtabtest: ok\n");
    return 0;
}
