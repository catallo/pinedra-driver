/* inputlag.c - How long a running game takes from an input to the screen, measured from the side:
 * a uinput mouse (or keyboard) that MiSTer's main program takes like a real one turns the view, and
 * the screens' refreshes (CTRL + 0x2008, the framebuffer each took: core version 6 and up) show when
 * the first frame with the turn reached the screen. Nothing in the game changes; the player should
 * stand still in a scene that turns visibly (a turn changes most of the picture, the scene's own
 * movement little of it). Runs on the MiSTer, the game running:
 *
 *     inputlag [SAMPLES] [DX] [key CODE]      default 20 samples, a mouse move of 200 counts
 *     inputlag [SAMPLES] 0 pad CODE|hat        a pad's button (Linux code), or its d-pad right and left
 *                                              in turn (2026-11-28: gibletto's ports take pads alone)
 *
 * Each sample: the frames shown for 0.7 to 1.3 s (random, so that the input falls at any point of a
 * frame) and then until four shown frames in a row changed less than 10 % (the turn before has
 * ended; 8 s at most) give the scene's own change between two shown frames; then the mouse moves
 * DX counts (right and left in turn, so the view comes back), or the key CODE (Linux key code) goes
 * down for 300 ms. A shown frame counts as the turn when the share of sample points it changed (40 x
 * 30 over the middle of the picture, a point changed when a colour channel moved by more than 32) is
 * over three times the most the scene changed in those four frames plus 3 % (a turn in a dark room
 * changes 5 % of the points, in daylight half of them). With
 * INPUTLAG_TRACE=1 every frame shown in the 3 s after an input is printed with its change. Times
 * from the input's write:
 *
 *     ring    the core's input ring has the event (MiSTer's main program passed it on, CTRL + 0x2000)
 *     done    the core finished that frame (its count of frames, CTRL + 0x08, the last one before
 *             the refresh; with the driver's frame log, PND_FRAMELOG, its swap is the line where the
 *             game's frame count minus the core's is the offset of the run)
 *     shown   the refresh that took the first frame with the turn started: the screen scans it out
 *             from the top from then on (HDMI adds its scaler's delay, a 15 kHz CRT nothing)
 *
 * Prints a line per sample and a summary (#). The screen is the one the vertical sync follows (the
 * OSD's choice, doc/CORE.md §6). It polls at SCHED_FIFO every millisecond (INPUTLAG_POLL_US) on
 * core 1 (INPUTLAG_CPU), where MiSTer's main program polls anyway, off the game's thread on core 0:
 * at 200 µs on any core it slowed Serious Sam from 45 to 60 ms a frame.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/uinput.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "../src/dev.h"

#define CTRL_BASE 0x31000000u
#define GW 40                           /* sample points across */
#define GH 30                           /* and down */
#define MAXS 1000

static volatile uint32_t *c;
static volatile uint32_t *fbm[4];       /* the driver's four framebuffers */
static unsigned fw, fh, fstride;        /* the frame's size, stride in bytes */
static int ui;                          /* the uinput device */
static long poll_us = 1000;

static double now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec * 1e-3;
}

static void sleep_us(long us)
{
    struct timespec t = { us / 1000000, (us % 1000000) * 1000 };
    nanosleep(&t, NULL);
}

static void emit(int type, int code, int value)
{
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = (unsigned short)type, e.code = (unsigned short)code, e.value = value;
    if (write(ui, &e, sizeof e) != sizeof e)
        perror("inputlag: uinput write");
}

/* the pad's axes (pad mode): a stick and a hat, as a USB pad has them */
static void pad_abs(int code, int lo, int hi)
{
    struct uinput_abs_setup a;
    memset(&a, 0, sizeof a);
    a.code = (unsigned short)code, a.absinfo.minimum = lo, a.absinfo.maximum = hi;
    ioctl(ui, UI_SET_ABSBIT, code);
    ioctl(ui, UI_ABS_SETUP, &a);
}

/* a mouse, a keyboard with every key (keyboard 1), or a pad (keyboard 2: a game that takes pads alone,
 * gibletto's ports through their own MiSTer main); main takes it within three seconds */
static void make_device(int keyboard)
{
    ui = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (ui < 0) { perror("/dev/uinput"); exit(1); }
    ioctl(ui, UI_SET_EVBIT, EV_KEY);
    ioctl(ui, UI_SET_EVBIT, EV_SYN);
    if (keyboard == 2) {
        static const int btns[] = { BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_TL2, BTN_TR2,
                                    BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR };
        for (unsigned i = 0; i < sizeof btns / sizeof btns[0]; i++)
            ioctl(ui, UI_SET_KEYBIT, btns[i]);
        ioctl(ui, UI_SET_EVBIT, EV_ABS);
        pad_abs(ABS_X, -32768, 32767), pad_abs(ABS_Y, -32768, 32767);
        pad_abs(ABS_HAT0X, -1, 1), pad_abs(ABS_HAT0Y, -1, 1);
    } else if (keyboard) {
        for (int k = 1; k < 249; k++)
            ioctl(ui, UI_SET_KEYBIT, k);
    } else {
        ioctl(ui, UI_SET_EVBIT, EV_REL);
        ioctl(ui, UI_SET_RELBIT, REL_X);
        ioctl(ui, UI_SET_RELBIT, REL_Y);
        ioctl(ui, UI_SET_RELBIT, REL_WHEEL);
        ioctl(ui, UI_SET_KEYBIT, BTN_LEFT);
        ioctl(ui, UI_SET_KEYBIT, BTN_RIGHT);
        ioctl(ui, UI_SET_KEYBIT, BTN_MIDDLE);
    }
    struct uinput_setup us;
    memset(&us, 0, sizeof us);
    us.id.bustype = BUS_USB, us.id.vendor = 0x1209, us.id.product = keyboard == 2 ? 0x5054 : keyboard ? 0x5052 : 0x5053;
    snprintf(us.name, sizeof us.name, keyboard == 2 ? "pinedra inputlag pad" : keyboard ? "pinedra inputlag keyboard"
             : "pinedra inputlag mouse");
    if (ioctl(ui, UI_DEV_SETUP, &us) < 0 || ioctl(ui, UI_DEV_CREATE) < 0) { perror("inputlag: uinput"); exit(1); }
    sleep(3);
}

static int fb_index(uint32_t base)
{
    for (unsigned n = 0; n < 4; n++)
        if (pnd_fb(n) == base)
            return (int)n;
    return -1;
}

/* the sample points of framebuffer k */
static void grab(int k, uint32_t *g)
{
    for (unsigned j = 0; j < GH; j++) {
        unsigned y = fh / 10 + (fh * 8 / 10) * j / (GH - 1);
        if (y >= fh) y = fh - 1;
        volatile uint32_t *row = fbm[k] + (size_t)y * (fstride / 4);
        for (unsigned i = 0; i < GW; i++) {
            unsigned x = fw / 10 + (fw * 8 / 10) * i / (GW - 1);
            g[j * GW + i] = row[x < fw ? x : fw - 1];
        }
    }
}

/* the share of points that changed */
static double changed(const uint32_t *a, const uint32_t *b)
{
    unsigned n = 0;
    for (unsigned i = 0; i < GW * GH; i++)
        for (int s = 0; s < 24; s += 8) {
            int d = (int)((a[i] >> s) & 255) - (int)((b[i] >> s) & 255);
            if (d > 32 || d < -32) { n++; break; }
        }
    return (double)n / (GW * GH);
}

/* the next refresh that took a new framebuffer, polled until LIMIT (µs, absolute); its start time
 * in *t, the screen in *screen; -1 at the limit. The ring's count is watched on the way: the first
 * change after `ring_from` goes to *ring_t */
static uint32_t last_r, last_base;
static uint32_t last_f;                 /* the core's frames finished, and when the count last moved */
static double last_f_t;
static int next_frame(double limit, double *t, int *screen, uint32_t ring_from, double *ring_t)
{
    for (;;) {
        double tn = now_us();
        if (tn > limit)
            return -1;
        if (ring_t && *ring_t == 0 && c[0x2000 / 4] != ring_from)
            *ring_t = tn;
        uint32_t f = c[0x08 / 4];
        if (f != last_f)
            last_f = f, last_f_t = tn;
        uint32_t r = c[0x2008 / 4];
        if (r != last_r) {
            /* the core writes the word at once; a write between the two reads shows in the count */
            uint32_t base = c[0x200C / 4], r2;
            while ((r2 = c[0x2008 / 4]) != r)
                r = r2, base = c[0x200C / 4];
            last_r = r;
            if (base != last_base) {
                last_base = base;
                int k = fb_index(base);
                if (k >= 0) {
                    *t = tn, *screen = (int)(r >> 16 & 1);
                    return k;
                }
            }
        }
        sleep_us(poll_us);
    }
}

static int cmp_d(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

static void stats(const char *what, double *v, int n)
{
    if (n == 0) { printf("# %s: no samples\n", what); return; }
    qsort(v, (size_t)n, sizeof *v, cmp_d);
    double sum = 0;
    for (int i = 0; i < n; i++)
        sum += v[i];
    printf("# %s: min %.1f, median %.1f, mean %.1f, 90th %.1f, max %.1f ms (%d samples)\n", what, v[0],
           v[n / 2], sum / n, v[(n * 9) / 10 < n ? (n * 9) / 10 : n - 1], v[n - 1], n);
}

int main(int argc, char **argv)
{
    int samples = argc > 1 ? atoi(argv[1]) : 20;
    int dx = argc > 2 ? atoi(argv[2]) : 200;
    int key = (argc > 4 && !strcmp(argv[3], "key")) ? atoi(argv[4]) : 0;
    /* pad CODE: a pad's button held 300 ms (BTN_START 315, BTN_SOUTH 304, ...); pad hat: the d-pad right
     * and left in turn, held 300 ms */
    int pad = argc > 4 && !strcmp(argv[3], "pad"), hat = pad && !strcmp(argv[4], "hat");
    if (pad && !hat)
        key = atoi(argv[4]);
    if (samples > MAXS) samples = MAXS;

    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0) { perror("/dev/mem"); return 1; }
    c = mmap(0, 0x3000, PROT_READ, MAP_SHARED, fd, CTRL_BASE);
    if (c == MAP_FAILED) { perror("mmap"); return 1; }
    if (c[0x10 / 4] != 0x52444E50u || c[0x14 / 4] < 6) {
        fprintf(stderr, "inputlag: no Pinedra core of version 6 or later\n");
        return 1;
    }
    /* the last frame's descriptor (doc/CORE.md §5): [31:0] base, [43:32] width, [59:48] height; stride */
    fw = c[0x18C / 4] & 0xFFF, fh = c[0x18C / 4] >> 16 & 0xFFF, fstride = c[0x190 / 4] & 0x3FFF;
    if (fw == 0 || fh == 0 || fstride < 4 * fw) {
        fprintf(stderr, "inputlag: no frame drawn yet (%ux%u, stride %u)\n", fw, fh, fstride);
        return 1;
    }
    for (unsigned n = 0; n < 4; n++) {
        fbm[n] = mmap(0, (size_t)fstride * fh, PROT_READ, MAP_SHARED, fd, pnd_fb(n));
        if (fbm[n] == MAP_FAILED) { perror("mmap framebuffer"); return 1; }
    }
    make_device(pad ? 2 : key != 0);
    if (getenv("INPUTLAG_POLL_US"))
        poll_us = atol(getenv("INPUTLAG_POLL_US"));
    cpu_set_t cs;
    CPU_ZERO(&cs);
    CPU_SET(getenv("INPUTLAG_CPU") ? atoi(getenv("INPUTLAG_CPU")) : 1, &cs);
    if (sched_setaffinity(0, sizeof cs, &cs) != 0)
        perror("inputlag: sched_setaffinity");
    struct sched_param sp = { .sched_priority = 50 };
    if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0 || mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
        perror("inputlag: SCHED_FIFO");
    srand((unsigned)now_us());
    printf("# %ux%u, %d samples, %s\n", fw, fh, samples, hat ? "the d-pad right and left, held 300 ms"
           : pad ? "a pad's button held 300 ms" : key ? "a key held 300 ms" : "mouse moves");
    printf("# sample  ring_ms  shown_ms  frames_between  turned  scene_max  screen  done_ms  core_frame  input_s\n");

    static double lat[MAXS], ring[MAXS];
    int nl = 0, nr = 0, misses = 0;
    uint32_t prev[GW * GH], cur[GW * GH];
    int have_prev = 0, screen = 0;
    last_r = c[0x2008 / 4], last_base = c[0x200C / 4], last_f = c[0x08 / 4], last_f_t = now_us();
    static double done[MAXS];
    int nd = 0;
    int trace = getenv("INPUTLAG_TRACE") && atoi(getenv("INPUTLAG_TRACE"));
    for (int s = 0; s < samples; s++) {
        /* the scene on its own: a while, then until four frames in a row are quiet */
        double start = now_us(), quiet = 700e3 + (rand() % 600) * 1e3, t, scene = 0, last4[4] = { 1, 1, 1, 1 };
        int k, nq = 0;
        while ((k = next_frame(start + 8e6, &t, &screen, 0, NULL)) >= 0) {
            grab(k, cur);
            if (have_prev) {
                last4[nq++ % 4] = changed(prev, cur);
                if (t - start > quiet && last4[0] < 0.1 && last4[1] < 0.1 && last4[2] < 0.1 && last4[3] < 0.1)
                    break;
            }
            memcpy(prev, cur, sizeof cur), have_prev = 1;
        }
        memcpy(prev, cur, sizeof cur);
        for (int i = 0; i < 4; i++)
            if (last4[i] > scene) scene = last4[i];
        double thr = 3 * scene + 0.03;
        /* the input */
        uint32_t ring0 = c[0x2000 / 4];
        double t_in = now_us(), t_ring = 0;
        if (hat) {
            emit(EV_ABS, ABS_HAT0X, (s & 1) ? -1 : 1), emit(EV_SYN, SYN_REPORT, 0);
        } else if (key) {
            emit(EV_KEY, key, 1), emit(EV_SYN, SYN_REPORT, 0);
        } else {
            emit(EV_REL, REL_X, (s & 1) ? -dx : dx), emit(EV_SYN, SYN_REPORT, 0);
        }
        int frames = 0, found = 0;
        double ch = 0, released = 0;
        double t_found = 0, ch_found = 0, t_done = 0;
        uint32_t f_done = 0;
        while ((k = next_frame(t_in + (trace ? 3e6 : 2e6), &t, &screen, ring0, &t_ring)) >= 0) {
            if ((key || hat) && !released && t - t_in > 300e3) {
                if (hat)
                    emit(EV_ABS, ABS_HAT0X, 0), emit(EV_SYN, SYN_REPORT, 0), released = t;
                else
                    emit(EV_KEY, key, 0), emit(EV_SYN, SYN_REPORT, 0), released = t;
            }
            grab(k, cur);
            ch = changed(prev, cur);
            memcpy(prev, cur, sizeof cur);
            if (trace)
                printf("  frame %.1f ms %.2f\n", (t - t_in) / 1000, ch);
            if (!found && ch > thr) {
                found = 1, t_found = t, ch_found = ch, t_done = last_f_t, f_done = last_f;
                if (!trace)
                    break;
            }
            if (!found)
                frames++;
        }
        if (found)
            t = t_found, ch = ch_found;
        if (hat && !released)
            emit(EV_ABS, ABS_HAT0X, 0), emit(EV_SYN, SYN_REPORT, 0);
        else if (key && !released)
            emit(EV_KEY, key, 0), emit(EV_SYN, SYN_REPORT, 0);
        if (t_ring > 0)
            ring[nr++] = (t_ring - t_in) / 1000;
        if (found) {
            lat[nl++] = (t - t_in) / 1000;
            if (t_done > t_in)
                done[nd++] = (t_done - t_in) / 1000;
            printf("%d %.1f %.1f %d %.2f %.2f %s %.1f %u %.6f\n", s, t_ring > 0 ? (t_ring - t_in) / 1000 : -1.0,
                   (t - t_in) / 1000, frames, ch, scene, screen ? "hdmi" : "scanout", (t_done - t_in) / 1000, f_done,
                   t_in / 1e6);
        } else {
            misses++;
            printf("%d %.1f - %d %.2f %.2f no turn seen\n", s,
                   t_ring > 0 ? (t_ring - t_in) / 1000 : -1.0, frames, ch, scene);
        }
        fflush(stdout);
    }
    stats("input to the core's ring", ring, nr);
    stats("input to the core's finishing that frame", done, nd);
    stats("input to the screen's refresh that took the turn", lat, nl);
    printf("# times: CLOCK_MONOTONIC %.6f s at the end\n", now_us() / 1e6);
    if (misses)
        printf("# %d samples without a turn seen\n", misses);
    ioctl(ui, UI_DEV_DESTROY);
    return 0;
}
