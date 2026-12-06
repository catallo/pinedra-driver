/* naobench.c - The driver's cost of a frame like a Naomi port's fight (a player's numbers,
 * 2026-11-19: 130 to 200 draws and about 27 texture uploads a frame, 4-bit textures with a
 * 16-entry ARGB4444 bank of a palette RAM chosen per draw, 5 to 9 banks a frame, CPU-bound):
 *
 *     naobench [core] [t] [MODE] [TILE] [wN]
 *         core: on the Pinedra core (loaded, no game running), else emulated
 *         t:    with the driver thread (as the games run)
 *         MODE: draws (no uploads), rgba (each upload a TILE x TILE RGBA8 picture, as the port
 *               expands its tiles today), pal (4-bit indices as bytes, the bank set per draw
 *               with glColorTableEXT, GL_RGBA4, GL_BGRA, 4_4_4_4_REV, changing even on one
 *               texture), palfix (each texture keeps its bank), all of them by default
 *         TILE: the uploaded textures' size (64)
 *         wN:   N us of the game's own work before each draw (a busy loop on the thread's CPU
 *               clock): with the driver thread, a game that does not fill the queue (one that
 *               does waits for the driver thread, and its calls seem dear); the game's thread's
 *               figures are without it
 *
 * Each frame: 160 draws of a strip of six vertices from client arrays (position, color, texture
 * coordinates) over 48 textures, 27 of them defined anew (glTexImage2D) before their draw. Prints
 * the frame's CPU time (the process's: the driver thread's too) and what a draw and an upload cost
 * (against MODE draws), with the thread also the game's thread's alone. Run with PND_VSYNC=0 on the
 * core. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);

#define NTEX 48
#define DRAWS 160
#define UPLOADS 27
#define FRAMES 120

/* the process's CPU time (both threads with the driver thread): the frames' wall time on the core is
 * the display's or the core's, not the driver's */
static double now(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
/* the calling thread's alone: with the driver thread, what the game's thread pays */
static double now_self(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static double self_ms, faults;
static double work_us;                  /* the game's own work before each draw (wN) */
static double work_per_us;              /* loop turns a microsecond, measured once */

static void spin(unsigned long n)
{
    for (volatile unsigned long i = 0; i < n; i++)
        ;
}

/* a loop of turns counted beforehand: reading the thread's clock is a system call of 2.5 us on
 * the A9, too coarse to stop by */
static void game_work(void)
{
    if (work_us <= 0)
        return;
    if (!work_per_us) {
        double t0 = now_self();
        spin(20000000);
        work_per_us = 20000000 / ((now_self() - t0) * 1e6);
    }
    spin((unsigned long)(work_us * work_per_us));
}

/* the process's page faults so far: emulated, the window's pages are the C library's, each touched
 * the first time a fault (the core's memory has none) */
static double minflt(void) { struct rusage r; getrusage(RUSAGE_SELF, &r); return (double)r.ru_minflt; }

static GLfloat pos[6 * 3], tc[6 * 2];
static GLubyte col[6 * 4];

static double run(int mode, int tile, GLuint *tex, const uint8_t *rgba, const uint8_t *idx, const uint16_t *palram)
{
    double t0 = 0, s0 = 0, f0 = 0;
    for (int f = 0; f < FRAMES + 10; f++) {
        if (f == 10)
            t0 = now(), s0 = now_self(), f0 = minflt();     /* the first ten: the textures defined, the queues full */
        glClear(GL_COLOR_BUFFER_BIT);
        for (int d = 0; d < DRAWS; d++) {
            int k = (d * 7 + f) % NTEX;
            glBindTexture(GL_TEXTURE_2D, tex[k]);
            int up = mode != 0 && d % 6 == 0 && d / 6 < UPLOADS;       /* 27 of the draws */
            if (mode == 1 && (up || f == 0))
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tile, tile, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                             rgba + (size_t)((d + f) % 4) * tile * tile * 4);
            if (mode >= 2) {
                /* pal: the bank changes from draw to draw, even on one texture (the worst case);
                 * palfix: each texture keeps its bank, 7 banks a frame */
                int bank = mode == 2 ? (d + f / 30) % 7 : k % 7;
                glColorTableEXT(GL_TEXTURE_2D, GL_RGBA4, 16, GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV,
                                palram + 16 * bank);
                if (up || f == 0)
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX4_EXT, tile, tile, 0, GL_COLOR_INDEX,
                                 GL_UNSIGNED_BYTE, idx + (size_t)((d + f) % 4) * tile * tile);
            }
            if (mode == 0 && f == 0)
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tile, tile, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            game_work();
            glPushMatrix();
            glTranslatef(-0.9f + 0.011f * (float)d, -0.5f + 0.1f * (float)(d % 9), 0.0f);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 6);
            glPopMatrix();
        }
        pnd_gl_swap();
    }
    glFinish();                         /* with the driver thread: its work on these frames done */
    self_ms = (now_self() - s0) / FRAMES * 1000.0 - work_us * DRAWS / 1000.0;
    faults = (minflt() - f0) / FRAMES;
    return (now() - t0) / FRAMES * 1000.0 - work_us * DRAWS / 1000.0;
}

int main(int argc, char **argv)
{
    int core = 0, threaded = 0, only = -1, tile = 64;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "core"))
            core = 1;
        else if (!strcmp(argv[i], "t"))
            threaded = 1;
        else if (!strcmp(argv[i], "draws"))
            only = 0;
        else if (!strcmp(argv[i], "rgba"))
            only = 1;
        else if (!strcmp(argv[i], "pal"))
            only = 2;
        else if (!strcmp(argv[i], "palfix"))
            only = 3;
        else if (argv[i][0] == 'w')
            work_us = atof(argv[i] + 1);
        else
            tile = atoi(argv[i]);
    }
    pnd_dev *dev = dev_open(!core, 0);
    if (!dev)
        return 1;
    pnd_gl_config cfg = { 640, 480, 1, 1, 2, { 1.0, 1.0 }, NULL, NULL, 0, 1, 0, 0, 0, 0, 0 };
    pnd_gl_create(dev, &cfg);
    if (threaded && !pnd_thread_start(1))      /* on core 1, as the games have it (glue.c) */
        return 2;
    static uint8_t rgba[4][256 * 256 * 4], idx[4][256 * 256];
    static uint16_t palram[1024];
    if (tile > 256)
        tile = 256;
    for (int p = 0; p < 4; p++)
        for (int i = 0; i < tile * tile; i++) {
            idx[p][i] = (uint8_t)((i * 5 + p) & 15);
            for (int c = 0; c < 4; c++)
                rgba[p][4 * i + c] = (uint8_t)(i * (c + 3) + p * 40);
        }
    for (int i = 0; i < 1024; i++)
        palram[i] = (uint16_t)(i * 2741 + 0x1234);
    for (int v = 0; v < 6; v++) {
        pos[3 * v] = 0.1f * (float)(v / 2), pos[3 * v + 1] = 0.1f * (float)(v & 1), pos[3 * v + 2] = 0;
        tc[2 * v] = (float)(v / 2) * 0.5f, tc[2 * v + 1] = (float)(v & 1);
        col[4 * v] = 255, col[4 * v + 1] = (GLubyte)(v * 40), col[4 * v + 2] = 128, col[4 * v + 3] = 255;
    }
    GLuint tex[NTEX];
    glGenTextures(NTEX, tex);
    for (int k = 0; k < NTEX; k++) {
        glBindTexture(GL_TEXTURE_2D, tex[k]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(3, GL_FLOAT, 0, pos);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
    glTexCoordPointer(2, GL_FLOAT, 0, tc);
    static const char *names[4] = { "draws", "rgba", "pal", "palfix" };
    double ms[4] = { 0, 0, 0, 0 }, sms[4] = { 0, 0, 0, 0 };
    for (int m = 0; m < 4; m++) {
        if (only >= 0 && m != only && m != 0)
            continue;
        ms[m] = run(m, tile, tex, &rgba[0][0], &idx[0][0], palram);
        sms[m] = self_ms;
        printf("%-6s %s%s tile %d: %.2f ms a frame", names[m], core ? "core" : "emulated",
               threaded ? ", thread" : "", tile, ms[m]);
        if (m == 0)
            printf(" (%.1f us a draw)", ms[0] * 1000.0 / DRAWS);
        else
            printf(" (%.1f us an upload beyond the draws)", (ms[m] - ms[0]) * 1000.0 / UPLOADS);
        if (threaded) {
            printf(", the game's thread %.2f ms", sms[m]);
            if (m == 0)
                printf(" (%.1f us a draw)", sms[0] * 1000.0 / DRAWS);
            else
                printf(" (%.1f us an upload)", (sms[m] - sms[0]) * 1000.0 / UPLOADS);
        }
        if (faults >= 1)
            printf(" [%.0f page faults a frame]", faults);
        printf("\n");
    }
    if (threaded)
        pnd_thread_stop();
    const pnd_gl_stats *s = pnd_gl_get_stats();
    printf("paletted: %u expansions, %u images bound again; %u uploads straight from the pixels or indices\n",
           s->pal_expansions, s->pal_reuses, s->tex_direct);
    return 0;
}
