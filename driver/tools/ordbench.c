/* ordbench.c - The driver's cost of ordered translucency on window-space vertices (driver 0.5.44,
 * SPEC 4.6, 4.7): a frame of the size the feature was made for, about 4,000 triangles from client
 * arrays (x, y, depth and rhw as floats, BGRA colors, texture coordinates), in draws of 10
 * triangles with a texture change every 8 draws. The scene: seven tenths flat sprites at some 40
 * depths (the effects' layers, each a little apart), two tenths nearly flat, one tenth deep in depth
 * across them (2 to 8 times its depth); `hard`: a third flat at random depths, a sixth deep, the rest
 * both shallow and deep (each a group of its own and cut), a worst case for the groups and cuts.
 *
 *     ordbench [core] [t] [MODE] [N] [sK] [hard]
 *         core: on the Pinedra core (loaded, no game running), else emulated
 *         t:    with the driver thread (as the games run)
 *         MODE: ord (ordered, window-space; the default), win (window-space, drawn at once),
 *               clip (the same triangles in clip coordinates, drawn at once: the fast path)
 *         N:    triangles a frame (4000)
 *         sK:   a texture change every K draws (8; s0: none), which in the set's order makes a state
 *               change between about every second triangle and the next
 *         file=PATH [fr=K]: the triangles from a recorded program's frames instead (all frames in turn, or
 *               frame K only): "PNDO", u32 version 1, then per frame u32 frame, u32 n and n records of
 *               u32 class, u32 flags, 3 x { f32 x, y, window z, rhw; u32 ARGB; f32 u, v }; runs of one
 *               class drawn in draws of up to 64 triangles, a class change binding another texture
 *         game, game28: with file=, drawn as the program the files come from draws:
 *               glDrawElements of GL_UNSIGNED_INT indices in draws of up to 64 triangles of one
 *               class, a record's corners equal to the record before's sharing their vertices; one
 *               interleaved array of 36 bytes a vertex (x, y, z, rhw; unit 0's s, t; RGBA bytes;
 *               unit 1's s, t: here unit 0's again), as in the program's frames with fog, or 28
 *               (game28: unit 1's pointer on unit 0's coordinates); both units' coordinate arrays
 *               enabled, unit 1's texture off (the program turns it on for its fogged classes,
 *               which the files do not carry; a record's flag word says a flat triangle)
 *
 * Prints the driver's CPU time a frame and a triangle (the process's: with the thread, both threads'),
 * for MODE ord also the set's end apart (glDisable of the capability: the order, the cuts and the
 * packing) and the triangles the set drew. Run with PND_VSYNC=0 on the core. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);
void pnd_thread_sync(void);
void prof_start(void);                  /* PND_PROF=FILE: the driver's sampling profiler (src/prof.c) */

#define FRAMES 60
#define PER_DRAW 10

static double now(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static uint32_t rng = 12345;
static float frand(void) { rng = rng * 1664525u + 1013904223u; return (float)(rng >> 8) / 16777216.0f; }

typedef struct { float x, y, z, w; } wpos;

int main(int argc, char **argv)
{
    int core = 0, threaded = 0, mode = 0, n = 4000, every = 8, hard = 0, only = -1, game = 0;
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "core"))
            core = 1;
        else if (!strcmp(argv[i], "t"))
            threaded = 1;
        else if (!strcmp(argv[i], "ord"))
            mode = 0;
        else if (!strcmp(argv[i], "win"))
            mode = 1;
        else if (!strcmp(argv[i], "clip"))
            mode = 2;
        else if (argv[i][0] == 's')
            every = atoi(argv[i] + 1);
        else if (!strcmp(argv[i], "hard"))
            hard = 1;
        else if (!strcmp(argv[i], "game"))
            game = 1;
        else if (!strcmp(argv[i], "game28"))
            game = 2;
        else if (!strncmp(argv[i], "file=", 5))
            path = argv[i] + 5;
        else if (!strncmp(argv[i], "fr=", 3))
            only = atoi(argv[i] + 3);
        else
            n = atoi(argv[i]);
    }
    pnd_dev *dev = dev_open(!core, 0);
    if (!dev)
        return 1;
    pnd_gl_config cfg = { 640, 480, 1, 1, 2, { 1.0, 1.0 }, NULL, NULL, 0, 1, 0, 0, 0, 0, 0 };
    pnd_gl_create(dev, &cfg);
    prof_start();
    if (threaded && !pnd_thread_start(1))
        return 2;
    static uint8_t tex[2][64 * 64 * 4];
    for (int t = 0; t < 2; t++)
        for (int i = 0; i < 64 * 64 * 4; i++)
            tex[t][i] = (uint8_t)(i * (t + 3));
    GLuint ids[2];
    glGenTextures(2, ids);
    for (int t = 0; t < 2; t++) {
        glBindTexture(GL_TEXTURE_2D, ids[t]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex[t]);
    }
    /* a recorded program's frames */
    int nfr = 0, *fr_n = NULL, *fr_at = NULL, rec_tris = 0;
    uint32_t *recs = NULL;
    if (path) {
        FILE *fp = fopen(path, "rb");
        char magic[8];
        if (!fp || fread(magic, 1, 8, fp) != 8 || memcmp(magic, "PNDO\1\0\0\0", 8)) {
            fprintf(stderr, "ordbench: %s is not a PNDO file\n", path);
            return 3;
        }
        uint32_t hd[2];
        while (fread(hd, 4, 2, fp) == 2) {
            recs = realloc(recs, (size_t)(rec_tris + hd[1]) * 92);
            if (fread((char *)recs + (size_t)rec_tris * 92, 92, hd[1], fp) != hd[1])
                break;
            fr_n = realloc(fr_n, (nfr + 1) * sizeof *fr_n), fr_at = realloc(fr_at, (nfr + 1) * sizeof *fr_at);
            fr_n[nfr] = (int)hd[1], fr_at[nfr] = rec_tris, nfr++;
            rec_tris += (int)hd[1];
        }
        fclose(fp);
        if (only >= 0 && only < nfr)
            fr_n[0] = fr_n[only], fr_at[0] = fr_at[only], nfr = 1;
        n = 0;
        for (int f = 0; f < nfr; f++)
            n = fr_n[f] > n ? fr_n[f] : n;
    }
    /* the program's form (game): each frame's interleaved vertices (window and clip positions), its
     * indices, its draws (first triangle, count, class, flags) */
    typedef struct { float x, y, z, w, s0, t0; uint8_t c[4]; float s1, t1; } gvert;
    gvert **gw = NULL, **gc = NULL;
    uint32_t **gi = NULL;
    int *gnv = NULL, *gstride = NULL, **gdraw = NULL, *gnd = NULL;
    if (game && path) {
        gw = calloc(nfr, sizeof *gw), gc = calloc(nfr, sizeof *gc), gi = calloc(nfr, sizeof *gi);
        gnv = calloc(nfr, sizeof *gnv), gstride = calloc(nfr, sizeof *gstride);
        gdraw = calloc(nfr, sizeof *gdraw), gnd = calloc(nfr, sizeof *gnd);
        for (int k = 0; k < nfr; k++) {
            const uint32_t *fr = recs + (size_t)fr_at[k] * 23;
            int fnk = fr_n[k], nvk = 0, nd = 0;
            gw[k] = malloc((size_t)3 * fnk * sizeof **gw), gc[k] = malloc((size_t)3 * fnk * sizeof **gc);
            gi[k] = malloc((size_t)3 * fnk * sizeof **gi), gdraw[k] = malloc((size_t)4 * fnk * sizeof **gdraw);
            uint32_t prev[3] = { 0, 0, 0 };
            for (int i = 0; i < fnk;) {
                uint32_t cls = fr[(size_t)i * 23];
                int c = 1;
                while (i + c < fnk && c < 64 && fr[(size_t)(i + c) * 23] == cls)
                    c++;
                int *d = &gdraw[k][4 * nd++];
                d[0] = i, d[1] = c, d[2] = (int)cls, d[3] = 0;
                for (int t = i; t < i + c; t++) {
                    const uint32_t *r = fr + (size_t)t * 23 + 2, *rp = r - 23;
                    uint32_t cur[3];
                    for (int j = 0; j < 3; j++) {
                        int same = -1;
                        for (int q = 0; t > i && q < 3 && same < 0; q++)
                            if (!memcmp(r + 7 * j, rp + 7 * q, 28))
                                same = q;
                        if (same >= 0) {
                            cur[j] = prev[same];
                        } else {
                            float v[7];
                            memcpy(v, r + 7 * j, sizeof v);
                            uint32_t argb = r[7 * j + 4];
                            gvert g = { v[0], v[1], v[2], v[3], v[5], v[6],
                                        { (uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb, (uint8_t)(argb >> 24) },
                                        v[5], v[6] };
                            gvert h = g;
                            float wc = 1.0f / v[3];
                            h.x = (v[0] / 320.0f - 1.0f) * wc, h.y = (1.0f - v[1] / 240.0f) * wc;
                            h.z = (v[2] * 2.0f - 1.0f) * wc, h.w = wc;
                            gw[k][nvk] = g, gc[k][nvk] = h;
                            cur[j] = (uint32_t)nvk++;
                        }
                        gi[k][3 * t + j] = cur[j];
                    }
                    memcpy(prev, cur, sizeof prev);
                }
                i += c;
            }
            gnv[k] = nvk, gnd[k] = nd, gstride[k] = game == 2 ? 28 : 36;
        }
    }
    uint8_t *gbuf = game ? malloc((size_t)3 * n * 36) : NULL;
    uint32_t *gidx = game ? malloc((size_t)3 * n * 4) : NULL;
    /* the frame's triangles, three vertices each */
    int nv = 3 * n;
    wpos *pos = malloc(nv * sizeof *pos);
    float *clip = malloc(nv * 4 * sizeof *clip), *tc = malloc(nv * 2 * sizeof *tc);
    uint32_t *col = malloc(nv * sizeof *col);
    for (int i = 0; i < n; i++) {
        float cx = 40 + frand() * 560, cy = 40 + frand() * 400, r = 8 + frand() * 60;
        float w0 = 0.02f + frand() * 0.9f, w1 = w0, w2 = w0;
        if (hard) {
            int kind = i % 6;
            if (kind < 2)               /* a flat sprite */
                w1 = w0 * (1.0f + frand() * 0.01f), w2 = w0;
            else if (kind == 2)         /* deep in depth */
                w1 = w0 * (2.0f + frand() * 6.0f), w2 = w0 * 1.1f, r *= 2.5f;
            else                        /* in between: shallow and deep */
                w1 = w0 * (1.0f + frand() * 0.2f), w2 = w0 * (1.0f + frand() * 0.1f);
        } else {
            int kind = i % 10;
            w0 = 0.02f + (float)(int)(frand() * 40) * 0.0225f + frand() * 0.0005f;
            if (kind < 7)               /* a flat sprite on one of the layers */
                w1 = w0 * (1.0f + frand() * 0.0005f), w2 = w0;
            else if (kind < 9)          /* nearly flat */
                w1 = w0 * (1.0f + frand() * 0.04f), w2 = w0 * (1.0f + frand() * 0.02f);
            else                        /* deep in depth */
                w1 = w0 * (2.0f + frand() * 6.0f), w2 = w0 * 1.1f, r *= 2.5f;
        }
        float px[3] = { cx - r, cx + r, cx - r * 0.3f }, py[3] = { cy - r, cy - r * 0.6f, cy + r }, pw[3] = { w0, w1, w2 };
        for (int k = 0; k < 3; k++) {
            wpos *p = &pos[3 * i + k];
            p->x = px[k], p->y = py[k], p->z = 0.5f, p->w = pw[k];
            /* clip coordinates giving about the same window values (the viewport 640 x 480) */
            float wc = 1.0f / pw[k];
            clip[4 * (3 * i + k)] = (px[k] / 320.0f - 1.0f) * wc;
            clip[4 * (3 * i + k) + 1] = (1.0f - py[k] / 240.0f) * wc;
            clip[4 * (3 * i + k) + 2] = 0.0f;
            clip[4 * (3 * i + k) + 3] = wc;
            tc[2 * (3 * i + k)] = px[k] / 64.0f, tc[2 * (3 * i + k) + 1] = py[k] / 64.0f;
            col[3 * i + k] = 0x80000000u | (rng & 0xFFFFFF);
            frand();
        }
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_TEXTURE_2D);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    if (mode < 2) {
        glEnable(GL_WINDOW_VERTICES_PND);
        glWindowOriginPND(GL_UPPER_LEFT);
        glVertexPointer(4, GL_FLOAT, 0, pos);
        glColorPointer(GL_BGRA, GL_UNSIGNED_BYTE, 0, col);
    } else {
        glVertexPointer(4, GL_FLOAT, 0, clip);
        /* (BGRA colors would take the exact path: the same bytes as RGBA for the measure) */
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
    }
    glTexCoordPointer(2, GL_FLOAT, 0, tc);
    double t_all = 0, t_end = 0, n_all = 0;
    for (int f = 0; f < FRAMES + 5; f++) {
        glClear(GL_COLOR_BUFFER_BIT);
        int fn = 0;
        const uint32_t *fr_rec = NULL;
        if (path) {
            int k = f % nfr;
            fn = fr_n[k], fr_rec = recs + (size_t)fr_at[k] * 23;
            for (int i = 0; i < 3 * fn; i++) {
                const uint32_t *r = fr_rec + (size_t)(i / 3) * 23 + 2 + 7 * (i % 3);
                float v[7];
                memcpy(v, r, sizeof v);
                pos[i].x = v[0], pos[i].y = v[1], pos[i].z = v[2], pos[i].w = v[3];
                memcpy(&col[i], &r[4], 4);
                tc[2 * i] = v[5], tc[2 * i + 1] = v[6];
                float wc = 1.0f / v[3];
                clip[4 * i] = (v[0] / 320.0f - 1.0f) * wc, clip[4 * i + 1] = (1.0f - v[1] / 240.0f) * wc;
                clip[4 * i + 2] = (v[2] * 2.0f - 1.0f) * wc, clip[4 * i + 3] = wc;
            }
        }
        int gk = path ? f % nfr : 0, gs = game ? gstride[gk] : 0;
        if (game) {
            /* the program's buffers as it fills them before its draws */
            const gvert *src = mode < 2 ? gw[gk] : gc[gk];
            for (int i = 0; i < gnv[gk]; i++)
                memcpy(gbuf + (size_t)i * gs, &src[i], (size_t)gs);
            memcpy(gidx, gi[gk], (size_t)3 * fn * 4);
        }
        double t0 = now();
        if (mode == 0)
            glEnable(GL_ORDERED_TRANSLUCENCY_PND);
        if (game) {
            glVertexPointer(4, GL_FLOAT, gs, gbuf);
            glColorPointer(4, GL_UNSIGNED_BYTE, gs, gbuf + 24);
            glClientActiveTexture(GL_TEXTURE1);
            glEnableClientState(GL_TEXTURE_COORD_ARRAY);
            glTexCoordPointer(2, GL_FLOAT, gs, gbuf + (gs == 36 ? 28 : 16));
            glClientActiveTexture(GL_TEXTURE0);
            glTexCoordPointer(2, GL_FLOAT, gs, gbuf + 16);
            for (int d = 0; d < gnd[gk]; d++) {
                const int *dr = &gdraw[gk][4 * d];
                glBindTexture(GL_TEXTURE_2D, ids[dr[2] & 1]);
                glDrawElements(GL_TRIANGLES, 3 * dr[1], GL_UNSIGNED_INT, gidx + 3 * dr[0]);
            }
        }
        for (int i = 0; path && !game && i < fn;) {
            uint32_t cls = fr_rec[(size_t)i * 23];
            int c = 1;
            while (i + c < fn && c < 64 && fr_rec[(size_t)(i + c) * 23] == cls)
                c++;
            glBindTexture(GL_TEXTURE_2D, ids[cls & 1]);
            glDrawArrays(GL_TRIANGLES, 3 * i, 3 * c);
            i += c;
        }
        for (int d = 0; !path && d * PER_DRAW < n; d++) {
            if (every > 0 && d % every == 0)
                glBindTexture(GL_TEXTURE_2D, ids[(d / every) & 1]);
            int c = n - d * PER_DRAW < PER_DRAW ? n - d * PER_DRAW : PER_DRAW;
            glDrawArrays(GL_TRIANGLES, 3 * d * PER_DRAW, 3 * c);
        }
        if (threaded)
            pnd_thread_sync();
        double t1 = now();
        if (mode == 0)
            glDisable(GL_ORDERED_TRANSLUCENCY_PND);
        if (threaded)
            pnd_thread_sync();
        double t2 = now();
        pnd_gl_swap();
        if (threaded)
            pnd_thread_sync();
        if (f >= 5)
            t_all += t2 - t0, t_end += t2 - t1, n_all += path ? fn : n;
    }
    const pnd_gl_stats *s = pnd_gl_get_stats();
    uint64_t draws = s->draws;
    printf("%s%s %s%s, %d triangles a frame: %.3f ms a frame, %.0f ns a triangle", core ? "core" : "emulated",
           threaded ? " thread" : "", mode == 0 ? "ord" : mode == 1 ? "win" : "clip",
           path ? (game == 2 ? " file game28" : game ? " file game" : " file") : hard ? " hard" : "",
           (int)(n_all / FRAMES), t_all / FRAMES * 1e3, t_all / n_all * 1e9);
    if (mode == 0)
        printf(" (the set's end %.3f ms, %.0f ns a triangle)", t_end / FRAMES * 1e3, t_end / n_all * 1e9);
    printf("; %u triangles a frame at most, %.0f draws a frame\n", s->tri_frame_max, (double)draws / (FRAMES + 5));
    if (threaded)
        pnd_thread_stop();
    pnd_gl_destroy();
    return 0;
}
