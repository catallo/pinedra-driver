/* framepace.c - What the screen shows of a running game's frames, watched from the side: the
 * refreshes of the screen the core follows (CTRL + 0x2008), the frames the core finishes (CTRL +
 * 0x08) and the driver's ring tail (CTRL + 0x30), polled from /dev/mem without touching the game
 * (doc/CORE.md §6). It polls at SCHED_FIFO, so its times are the core's, not the scheduler's (a
 * poll costs the game a few µs). A refresh that shows the frame before again, or a frame never
 * shown, is stutter that a game's frame counter does not see. From core version 6 the display word
 * names the framebuffer each refresh took: of the driver's four in turn (src/dev.h), a refresh that
 * takes the one after the next skipped a frame. Before, only the frames finished between two
 * refreshes tell (none: the one before again; two: one skipped, as the screen showed the last
 * finished). Runs on the MiSTer:
 *
 *     framepace [SECONDS] [POLL_US]        default 10 s, a poll every 250 µs
 *
 * Prints a summary (lines starting with #), then one line per event, times in µs from the start:
 *
 *     R t refresh screen base     a refresh started (screen 1: HDMI, 0: the scanout), the
 *                                 framebuffer it took (0 before version 6)
 *     F t frames clocks           the core finished frames (its count), the last one's clocks; it
 *                                 writes that status word when it gets to it after the frame's
 *                                 end (a frame end being binned first), at times ms later; the
 *                                 framebuffers of the R lines are exact
 *     T t tail                    the driver moved the ring's tail ([19:0] words, [31:20] epoch)
 *     H t head                    the core caught up with the ring up to head
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "../src/dev.h"

#define CTRL 0x31000000u
#define MAXEV (1u << 18)

typedef struct { uint32_t t; char kind; uint32_t a, b, c; } event;
static event ev[MAXEV];
static unsigned nev;

static double now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec * 1e-3;
}

static void add(double t, char kind, uint32_t a, uint32_t b, uint32_t c)
{
    if (nev < MAXEV)
        ev[nev++] = (event){ (uint32_t)t, kind, a, b, c };
}

static int fb_index(uint32_t base)
{
    for (unsigned n = 0; n < 4; n++)
        if (pnd_fb(n) == base)
            return (int)n;
    return -1;
}

int main(int argc, char **argv)
{
    double secs = argc > 1 ? atof(argv[1]) : 10.0;
    long poll = argc > 2 ? atol(argv[2]) : 250;
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0) { perror("/dev/mem"); return 1; }
    volatile uint32_t *c = mmap(0, 0x3000, PROT_READ, MAP_SHARED, fd, CTRL);
    if (c == MAP_FAILED) { perror("mmap"); return 1; }
    if (c[0x10 / 4] != 0x52444E50u) { fprintf(stderr, "framepace: no Pinedra core\n"); return 1; }

    struct sched_param sp = { .sched_priority = 50 };
    if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0 || mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
        perror("framepace: SCHED_FIFO");

    uint32_t refresh = c[0x2008 / 4], frames = c[0x08 / 4], tail = c[0x30 / 4], head = c[0x38 / 4];
    uint32_t waits0 = c[0x44 / 4];
    struct timespec dt = { 0, poll * 1000 };
    double t0 = now_us(), t, slip = 0;
    while ((t = now_us() - t0) < secs * 1e6) {
        uint32_t r = c[0x2008 / 4], f = c[0x08 / 4], tl = c[0x30 / 4], h = c[0x38 / 4];
        if (r != refresh) {
            /* the core writes the word at once; a write between the two reads shows in the count */
            uint32_t base = c[0x200C / 4], r2;
            while ((r2 = c[0x2008 / 4]) != r)
                r = r2, base = c[0x200C / 4];
            add(t, 'R', r & 0xFFFF, r >> 16 & 1, base), refresh = r;
        }
        if (f != frames)
            add(t, 'F', f, c[0x0C / 4], 0), frames = f;
        if (tl != tail)
            add(t, 'T', tl, 0, 0), tail = tl;
        if (h != head)
            add(t, 'H', h, 0, 0), head = h;
        nanosleep(&dt, NULL);
        double late = now_us() - t0 - t - poll;
        if (late > slip)
            slip = late;
    }
    uint32_t waits1 = c[0x44 / 4];

    /* per refresh interval (from one refresh's start to the next), the frames finished in it */
    unsigned hist[4] = { 0 }, nref = 0, nfr = 0, have_r = 0, in = 0;
    double last_r = 0;
    unsigned phase_hist[20] = { 0 };
    /* the framebuffers the refreshes took (version 6) */
    unsigned shown_new = 0, shown_again = 0, skipped = 0, other = 0;
    int prev = -2;
    for (unsigned i = 0; i < nev; i++) {
        if (ev[i].kind == 'R') {
            if (have_r)
                hist[in > 3 ? 3 : in]++, nref++;
            have_r = 1, in = 0, last_r = ev[i].t;
            int k = fb_index(ev[i].c);
            if (k < 0)
                other++;
            else if (prev >= 0 && k == prev)
                shown_again++;
            else if (prev >= 0)
                shown_new++, skipped += (unsigned)(k - prev - 1 + 4) % 4;
            prev = k;
        } else if (ev[i].kind == 'F' && have_r) {
            in++, nfr++;
            double ph = (ev[i].t - last_r) / 1000.0;
            phase_hist[ph >= 19 ? 19 : (int)ph]++;
        }
    }
    printf("# %.1f s, poll %ld us (longest oversleep %.0f us), %u events\n", t / 1e6, poll, slip, nev);
    printf("# refresh intervals: %u; with 0 new frames %u, 1: %u, 2: %u, 3+: %u\n",
           nref, hist[0], hist[1], hist[2], hist[3]);
    printf("# frames finished: %u; ms after the refresh before (0..19+):", nfr);
    for (int i = 0; i < 20; i++)
        printf(" %u", phase_hist[i]);
    printf("\n# frames that waited for their framebuffer: %u\n", (waits1 >> 16) - (waits0 >> 16));
    if (other == nref + 1 && c[0x14 / 4] < 6)
        printf("# the core (version %u) does not name the framebuffer shown\n", c[0x14 / 4]);
    else
        printf("# the screen took: a new frame %u times, the one before again %u, skipped %u frames; "
               "%u refreshes took none of the driver's four framebuffers\n", shown_new, shown_again, skipped, other);
    for (unsigned i = 0; i < nev; i++) {
        if (ev[i].kind == 'R')
            printf("R %u %u %u %08x\n", ev[i].t, ev[i].a, ev[i].b, ev[i].c);
        else
            printf("%c %u %u %u\n", ev[i].kind, ev[i].t, ev[i].a, ev[i].b);
    }
    return 0;
}
