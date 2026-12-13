/* glue.c - The driver as a game's platform layer calls it: one call opens the core and creates
 * the context the games run with, one call ends it and leaves the screen black. No GL or driver
 * headers are needed on the caller's side (SDL's "pinedra" video driver, ports/runtime, calls
 * these).
 *
 *     int pnd_gl_open(int width, int height);   1, or 0 (no core, or a size the core cannot show)
 *     int pnd_gl_resize(int width, int height); 1, or 0 (no context, or a size the core cannot show):
 *                                               a new framebuffer size, textures and state kept
 *     void pnd_gl_swap_interval(int interval);  the vertical sync: a swap returns once the screen has
 *                                               started this many refreshes since the swap before (0:
 *                                               at once, the default; negative, adaptive sync: 1)
 *     void pnd_gl_safe(int percent);            a CRT's visible area from now on, percent (50 to 99)
 *                                               of 640 x 480 each way, else the whole screen: a window
 *                                               of its reduced size in a 640 x 480 framebuffer's
 *                                               middle (include/pinedra_area.h), a 640 x 480 one
 *                                               reduced, any other whole (Pinedra Collection)
 *     int pnd_gl_tv_range(int *min, int *max);  the TV's FreeSync range as it is connected now (1; 0: a TV
 *                                               without one; -1: no TV on HDMI), for Pinedra Collection
 *     int pnd_gl_crt_mix(int strength);         the interlaced analog modes' lines mixed against their
 *                                               flicker, 0 not, 1 lightly, 2 half and half, for every
 *                                               program until the next core load (Pinedra Collection, while
 *                                               its row is chosen; the daemon at a core's load); 1 when
 *                                               the core takes it (version 12)
 *     void pnd_gl_position(int x, int y);       the analog picture's position, x pixels right (even,
 *                                               -32 to 30), y lines down (-16 to 15), for every
 *                                               program until the next core load: the core moves
 *                                               its syncs, HDMI stays (Pinedra Collection, while its
 *                                               setting changes; the daemon writes it at a load)
 *     int pnd_gl_cpu_mhz(void);                 the ARM's clock right now, MHz (0: unknown): 800 as the
 *                                               board starts, 1000 or 1200 when a program or a person
 *                                               has set it (cpu.c). Any thread, any time, with or
 *                                               without a context; changes nothing
 *     int pnd_gl_core_version(char *buf, int n); the core's own version as it reports it from identity
 *                                               level 15 on (core 1.1.0: doc/CORE.md §6, 0x58),
 *                                               "MAJOR.MINOR.PATCH" into BUF ("" from an older core);
 *                                               returns the identity level, 0 without a Pinedra core
 *                                               (no context yet, emulation). For the start
 *                                               animation, Pinedra Collection, a port's own display
 *     int pnd_gl_core_gone(void);               1 once the core is gone and the program was asked to end
 *                                               (dev.c): the sound driver stops writing then
 *     int pnd_gl_preserve(int on);              the back buffer kept across a swap (1) or not (0, the
 *                                               default): every frame starts as the frame before it
 *                                               ended, for a program that draws over its last frame
 *                                               (gl_draw.c, pv_copy; SPEC D39), from the next frame
 *                                               without a draw on; before the context, for it. 1 when
 *                                               it is kept at the window's size (not at 1920 x 1080) or
 *                                               turned off as asked; 0 when it is not kept although
 *                                               asked for (that size, PND_PRESERVE=0)
 *     int pnd_gl_hdr(int mode);                 HDR on HDMI from now on (tv.c, 0.5.52): 0 off (as it
 *                                               was), 1 HLG, 2 HLG with BT.709's colours stretched
 *                                               into BT.2020's (vivid), 3 HLG said with BT.709; the
 *                                               mode afterwards, 0 when the TV takes no HLG (its EDID)
 *                                               or the transmitter could not be written. Any thread.
 *                                               PND_HDR=N asks the same at the start; the context's
 *                                               end puts it back
 *     int pnd_gl_hud_keys(void);                1: the driver watches Alt + Print Screen in the core's
 *                                               input ring itself (0.5.54); the runtime's SDL keeps
 *                                               the key from the program then, and calls nothing
 *     int pnd_gl_hud(int mode);                 the overlay (hud.c) from now on: 0 to 7 as PND_HUD's
 *                                               (4: the statistics in detail, 0.5.56), or -1 its
 *                                               statistics' next step (off, compact, detailed), the
 *                                               notices as they are; returns the mode afterwards. Any
 *                                               thread, with or without a context. The driver reads
 *                                               Alt + Print Screen for it itself (0.5.54)
 *     int pnd_gl_cpu_set(int mhz);              the ARM's clock from now on (800, 1000, 1200), left
 *                                               that way when the program ends: until another call,
 *                                               a program with PND_CPU_MHZ or a restart. Returns
 *                                               the clock afterwards, MHz. What a board takes is
 *                                               the board's: at a clock it does not take it
 *                                               freezes in the call
 *     double pnd_gl_set_refresh(double hz);     the analog output's refresh for this program (scan.c;
 *                                               core 1.4.0): its modes near the rate run at it, HDMI
 *                                               follows with vsync_adjust; 0 the modes' own. Returns
 *                                               the rate now in force (0: the modes' own: none takes
 *                                               it, an older core, no context yet: then kept for it).
 *                                               PND_SCAN_HZ=N asks the same at the context's start
 *     void pnd_gl_close(void);
 *
 * The context: the fast path, the driver thread on core 1 (doc/DRIVER_THREAD.md: the game's
 * thread records its GL calls, the driver executes them there), the stores into the core's memory
 * write-combined (src/dev.c; PND_WC=0: strongly ordered, through the copy thread), four
 * framebuffers taken in turn, multisampling (the core's: two samples a pixel since core 1.0.0, four
 * before). Environment: PND_FAST=0, PND_THREAD=0,
 * PND_MSAA=0 turn each off; PND_COPY_THREAD=1 or 0 starts the copy thread or not, whatever the
 * stores (by default only for strongly ordered ones); PND_DRIVER_CORE and PND_COPY_CORE put the driver
 * thread and the copy thread on another core, PND_NICE=N sets their nice level (-10);
 * PND_VSYNC=N sets the swap interval whatever the program asks for (PND_VSYNC=0: no vertical sync);
 * PND_KEEP_TEXTURES=1 keeps every texture's levels on the CPU (released after upload otherwise);
 * PND_240P=1: a 640 x 480 window is drawn into a framebuffer of 640 x 240, which the core's 15 kHz
 * output shows without interlace (gl_state.c, area_layout);
 * PND_SAFE=N sets the visible area at the start (pnd_gl_safe); without it, the one the core's OSD chose
 *   for the program (core 1.5.0: the Video page's CRT visible area, dev_osd_area; driver 0.5.68);
 * PND_PROF=FILE samples where every thread spends its CPU time into FILE (prof.c, read by
 * tools/profsym.py), PND_PROF_US=N every N us of a thread's CPU time (1000);
 * PND_WAKE_KB=N wakes a sleeping driver thread only every N KB of calls (thread.c: for ports with
 * work of their own between their draws, an emulator's);
 * PND_CPU_MHZ=800, 1000 or 1200 sets the ARM's clock for as long as the program runs (cpu.c,
 * cpu_clock.h: the kernel's frequency driver; the clock found comes back when the program ends);
 * PND_PRESERVE=1 keeps the back buffer across a swap for a program that does not ask for it
 * (pnd_gl_preserve; PND_PRESERVE=0: not even for one that asks);
 * PND_ALPHA_BITS=0 gives the window no alpha, as a program made for a 16-bit screen (RGB565) expects
 * of it: destination alpha reads 1 in blending (GL_DST_ALPHA blends as GL_ONE, GL_ONE_MINUS_DST_ALPHA
 * and GL_SRC_ALPHA_SATURATE as GL_ZERO), GL_ALPHA_BITS is 0, glReadPixels gives alpha 255; render
 * targets keep their alpha (gl_state.c, win_factor; SPEC D51);
 * PND_SPLASH=0 never plays the start animation (src/splash.c), PND_SPLASH=1 at every context
 * (otherwise at the first context after a core load);
 * PND_CANON=FILE writes the canonical packet log (driver/tools/canon_log.py's form) into FILE;
 * PND_STATS=1 prints at the close where the frames' time went: the wall time per frame, the
 * time the game waited for the core (fences, a full ring or copy queue), the copy thread's CPU
 * time, the core's clocks for its last frame. PND_STATS=N (more than 1) prints the same for
 * every N frames while the game runs (games that never close cleanly, e.g. Xash3D), with the
 * core's average time a frame instead of its last frame's; that line and the others said at a swap
 * are written by a thread of their own, so a log on the SD card holds no frame (say.c, 0.5.79;
 * PND_LOG_THREAD=0: at once, as before). PND_FRAMELOG=FILE appends a line a
 * frame to FILE (CSV, a header at each context): the frame's wall time, its wait for the core, the
 * process's and the driver thread's CPU time, the core's frame count and, when the core finished
 * exactly one frame since the swap before, that frame's time, and the swap's time (CLOCK_MONOTONIC,
 * seconds: perf record -k CLOCK_MONOTONIC samples on the same clock): where the slow frames' time
 * went. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <fcntl.h>
#include <unistd.h>

#include "prof.h"
#include "gl_int.h"
#include "cpu.h"
#include "tv.h"
#include "say.h"

static void hdr_start(void);           /* HDR at the start (below, with the game mode) */
#include "swap_rule.h"
#include "scan.h"

static pnd_dev *dev;
static double t_open, wait_open, cpu_open;
static unsigned stats_every;
static double t_mark, wait_mark, cpu_mark, copy_mark, driver_mark;
static uint32_t core_frames_seen;
static uint64_t core_cycles_sum;
static unsigned core_frames_summed;
static uint32_t snaps_max;          /* the most state snapshots in a frame since the last line */
static uint32_t short_mark;         /* frames with the queues short up to the last line */
static uint64_t ordt_mark, ordp_mark;   /* ordered triangles and their parts up to the last line */
static uint32_t fogt_mark;          /* fog tables made up to the last line */
static double screen_mark;
static int vsync_req;               /* the program's swap interval, also before its context */
static int preserve_req;            /* the program's pnd_gl_preserve, also before its context */
static FILE *canon;                 /* PND_CANON=FILE: the canonical packet log (a check) */
static FILE *framelog;              /* PND_FRAMELOG=FILE: a line a frame */
static double fl_t, fl_wait, fl_cpu, fl_driver;

static double cpu_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static int env_off(const char *name)
{
    const char *e = getenv(name);
    return e && e[0] == '0';
}

void pnd_gl_close(void);
void pnd_gl_swap_interval(int interval);
static void splash_call(int width, int height);

/* Frames shown when they are finished (variable refresh; PND_VRR=1, doc/CORE.md §6, "Waiting for a
 * frame"). The TV must first see the mode as main set it, so three steps, looked at after each swap:
 *   1  a second of the plain mode: its refreshes counted give the mode's rate;
 *   2  if the core's output stage can wait, the vertical sync follows HDMI and the TV names a
 *      FreeSync range with that rate in it: the TV is told (tv.c), and two more seconds of plain
 *      frames pass (it changes to its game mode meanwhile);
 *   3  the core waits for each frame, at most as long as the lowest rate allows (PND_VRR_MIN, 49:
 *      an LG C1 names 40 and shows nothing under 48), and shows the last one again then.
 * A game slower than that sees its frames at the next refresh after such a repeat, as before. */
static int vrr;                         /* the step; 0: not asked for, not possible, or given up */
static double vrr_t;                    /* when the step began */
static uint32_t vrr_r;                  /* the screen's refresh count then */
static int vrr_low, vrr_top;            /* frames a second */
static void (*vrr_then)(void);          /* the swap's other work (stats_tick) */

static void vrr_tick(void)
{
    double t = dev_now_us();
    uint32_t r;
    if (vrr == 1 && t - vrr_t >= 1e6 && !splash_holds_screen() && dev_display(dev, &r)) {
        /* from a refresh's beginning to another's, as the count began (a swap comes anywhere
         * between two: counted without that, 100 refreshes are 99 to 101) */
        r = dev_screen_wait(dev, r, 1);
        t = dev_now_us();
        double hz = ((r - vrr_r) & 0xFFFF) * 1e6 / (t - vrr_t);
        int lo = 0, hi = 0, top = (int)(hz + 0.5);
        const char *e = getenv("PND_VRR_MIN");
        int low = e ? atoi(e) : 49;
        const char *why = NULL;
        if (!dev_frame_wait_ok(dev))
            why = "this core's output cannot wait for frames, or the vertical sync follows the analog output";
        else if (!tv_range(&lo, &hi))
            why = "the TV names no FreeSync range (or is off)";
        else {
            if (low <= lo)
                low = lo + 1;
            if (top > hi || top * 10 < low * 12)
                why = "the video mode's rate is not far enough above the TV's lowest";
            else if (!tv_follow(lo, top, 1))
                why = "the HDMI transmitter could not be written";
            hdr_start();
        }
        if (why) {
            pnd_say("pinedra: PND_VRR: frames stay at the mode's %.1f a second: %s (TV %d to %d)\n", hz, why, lo, hi);
            vrr = 0;
        } else
            vrr = 2, vrr_t = t, vrr_low = low, vrr_top = top;
    } else if (vrr == 2 && t - vrr_t >= 2e6) {
        dev_frame_wait(dev, (uint32_t)(1000000 / vrr_low));
        vrr = 3;
        pnd_say("pinedra: frames are shown when they are finished, %d to %d a second (the TV's FreeSync)\n", vrr_low, vrr_top);
    }
    if (vrr_then)
        vrr_then();
}

/* The TV's game mode (its shortest way from the signal to the screen), asked for by every program
 * that draws with the driver: the HDMI Forum's packet with "auto low latency", when the TV's EDID
 * names such a mode (tv.c), after the packet alone had shown no fault on the standard modes (2026-11-14).
 * Not asked for with PND_TV_GAME=0 or Pinedra Collection's TV game mode Off
 * (all.cfg's tv_game=0: tv_game_wanted, 0.5.72, every program). */
static void game_mode(void)
{
    if (tv_game_wanted() && tv_game()) {
        pnd_say("pinedra: the TV is asked for its game mode\n");
        hud_notice("TV game mode");
    }
    hdr_start();
}

/* HDR (tv.c, 0.5.52: projectM starts with HDR in the oversaturated mode where the TV has it, and any
 * program can ask the driver for it): PND_HDR=1 HLG, 2 HLG vivid, 3 HLG said with
 * BT.709, at the start beside the game mode; pnd_gl_hdr at any time. Only a TV whose EDID names HLG */
static int hdr_want(int mode)
{
    if (mode < 0 || mode > 3)
        return 0;
    if (!tv_hdr(mode))
        return 0;
    if (mode) {
        static const char *name[4] = { "", "HLG", "HLG vivid", "HLG (BT.709)" };
        pnd_say("pinedra: HDR on HDMI: %s\n", name[mode]);
        hud_notice("HDR: %s", name[mode]);
    }
    return mode;
}

static void hdr_start(void)
{
    static int done;
    const char *e = getenv("PND_HDR");
    if (done || !e || !atoi(e))
        return;
    done = 1;
    if (!hdr_want(atoi(e)))
        pnd_say("pinedra: PND_HDR: the TV takes no HLG (its EDID), or the HDMI transmitter could not be written\n");
}

int pnd_gl_hdr(int mode)
{
    return hdr_want(mode);
}

/* The analog output's refresh as the program asks for it (scan.c, doc/CORE.md section 7, "Refresh
 * set by a program"): pnd_gl_set_refresh, or PND_SCAN_HZ for a program that does not call it. The
 * modes that take the rate (its family: 53 to 63 for the 60 Hz modes, 47 to 53 for the 50 Hz ones)
 * run at it from their next field, the others keep theirs; HDMI follows where MiSTer.ini has
 * vsync_adjust (main sets its clock by the scanout's fields). The core's table is written at the
 * context's start either way, so a rate left by a program that did not close goes; it is written
 * empty when the context closes. The swap's vertical sync then paces to the rate as to any. */
static double scan_want = -1;           /* asked for by the call (-1: not; 0: the modes' own) */
static double scan_now;                 /* in force: the rate the first mode that takes it runs at, 0 none */

static double scan_put(double hz)
{
    uint16_t e[PND_SCAN_MODES] = { 0 };
    double got[PND_SCAN_MODES];
    int mask = hz > 0 ? pnd_scan_table(hz, dev_core_version(dev) >= 21, e, got) : 0;
    scan_now = 0;
    if (!dev_scan(dev, e) || !mask)
        return 0;
    for (int m = 0; m < PND_SCAN_MODES; m++)
        if (mask >> m & 1) {
            scan_now = got[m];
            break;
        }
    return scan_now;
}

static void scan_open(void)
{
    const char *e = getenv("PND_SCAN_HZ");
    double hz = scan_want >= 0 ? scan_want : e ? atof(e) : 0;
    if (scan_put(hz) > 0) {
        fprintf(stderr, "pinedra: the analog output at %.4f a second for %.4f asked\n", scan_now, hz);
        hud_notice("Analog video at %.3f Hz", scan_now);
    } else if (hz > 0)
        fprintf(stderr, "pinedra: a refresh of %.3f a second is not set: %s\n", hz,
                dev_core_version(dev) < 18 ? "the core takes it from 1.4.0 on" : "no analog mode takes it (47 to 63)");
}

double pnd_gl_set_refresh(double hz)
{
    scan_want = hz > 0 ? hz : 0;
    return dev ? scan_put(scan_want) : 0;
}

/* ... with the screen as it is (no PND_HZ, no PND_VRR, which tell the TV themselves): once, a second
 * and a half after the start, when main has done with the core's first video, and not before the start
 * animation's fade (splash_holds_screen: the TV goes black for a moment when it switches) */
static int own_step;                    /* 1: still to be asked */
static double own_t;                    /* the start */
static void (*own_then)(void);          /* the swap's other work */

static void own_tick(void)
{
    if (own_step && dev_now_us() - own_t >= 1.5e6 && !splash_holds_screen()) {
        own_step = 0;
        game_mode();
    }
    if (own_then)
        own_then();
}

/* A fixed frame rate (PND_HZ=N, 25 to 100: Pinedra Collection's "Frame rate"; since 0.5.65 with
 * decimals, e.g. 59.7926, a game's own rate: Marvel vs. Capcom 2's arcade board, whose port paces its
 * frames by it, every frame then shown once on a FreeSync TV). A game that makes 70 to
 * 90 frames a second on a 100 Hz screen shows some for one refresh and some for two; on a screen
 * that runs at 70 it shows every one for the same time. So the screen's mode is set to the rate
 * and the swap waits for each refresh; under 45 the screen runs at twice the rate and the swap
 * waits for two (30 on any 60 Hz screen: nothing is set then; 25 on the standard 50 Hz mode).
 *   - The wait is left out with PND_VSYNC=0, the vertical sync turned off by name (0.5.16,
 *     swap_rule.h): the screen runs at the rate all the same and takes the newest finished frame at
 *     each refresh (no tearing: no screen changes its framebuffer but in its blank, doc/CORE.md).
 *   - The mode is main's to set: its command "video_mode", written to /dev/MiSTer_cmd a while after
 *     the start. 1080p in both forms: 50 is the standard mode; up to 65 a second 1080p60's raster
 *     with the pixel clock for the rate; from 70 on through the transmitter's pixel repetition (the
 *     FPGA sends 960 pixels a line), which reaches 100 with a clock the transmitter still locks to.
 *   - A TV takes such rates only when it is told the source is a FreeSync one (tv.c; and is asked
 *     for its game mode with it): without a FreeSync range in its EDID only 50 is set, and the
 *     other rates are left alone, with a line in the log. 50 is a standard mode, which every TV
 *     takes as it is, and 60 the screen's own: no FreeSync packet for them, whatever the TV's EDID
 *     says, only the one that asks for its game mode (when the EDID names such a thing).
 *   - Main sets the HDMI clock anew by the core's own video when the game changes its window (with
 *     vsync_adjust in MiSTer.ini), so the screen's rate is looked at every two seconds and the mode
 *     sent again when it is not the one asked for. Not while the vertical sync follows the analog
 *     output: there only the swap's wait is left of it.
 * Tried on an LG C1 on 2026-11-14: every rate from 45 to 100 in steps of five steady.
 *   - Only to a screen whose EDID lists 1920 x 1080 (tv_1080p, 0.5.71): the mode replaces the one the
 *     player chose in MiSTer.ini, and a VGA monitor behind an HDMI adapter (1024 x 768, 1280 x 1024)
 *     may show no picture at 1080p. Any other screen keeps its mode and refresh, and the swap waits
 *     for it as for any rate the screen does not take (gibletto's arcade games' 59.79 shown at 60). */
static int hz_want = -1;                /* frames a second asked for, rounded (0: none; -1: not read yet) */
static double hz_mode;                  /* the screen's rate for it, as asked (decimals: 0.5.65) */
static int hz_step;                     /* 0: off; 1: to be set; 2: set and watched */
static double hz_t;                     /* when the step began, or the rate was looked at last */
static uint32_t hz_r;                   /* the screen's refresh count then */
static int hz_said;                     /* a line in the log for the mode sent again (the first one) */
static int hz_settle;                   /* the mode was just sent: the count while it changed says nothing */
static void (*hz_then)(void);           /* the swap's other work */

/* PND_HZ, once: the rate, and the refreshes a swap waits for with it (0 without one) */
static int hz_interval(void)
{
    if (hz_want < 0) {
        const char *e = getenv("PND_HZ");
        double v = e ? strtod(e, NULL) : 0.0;
        hz_want = v >= 25.0 && v <= 100.0 ? (int)(v + 0.5) : 0;
        hz_mode = !hz_want ? 0.0 : v < 45.0 ? 2.0 * v : v;
    }
    return !hz_want ? 0 : hz_want < 45 ? 2 : 1;
}

/* the mode for hz_mode to main; 0 if main's command file takes nothing */
static int hz_send(void)
{
    char line[128];
    int n;
    if (hz_mode == 50)                  /* the standard mode: every TV's */
        n = snprintf(line, sizeof line, "video_mode 1920,528,44,148,1080,4,5,36,148500,+hsync,+vsync\n");
    else if (hz_mode <= 65)             /* 1080p60's raster, 2200 x 1125 pixel clocks a frame */
        n = snprintf(line, sizeof line, "video_mode 1920,88,44,148,1080,4,5,36,%ld,+hsync,+vsync\n", lround(2475.0 * hz_mode));
    else                                /* 1060 x 1125 from the FPGA, each pixel twice on the wire */
        n = snprintf(line, sizeof line, "video_mode 960,4,22,74,1080,4,5,36,%ld,+hsync,+vsync,pr\n", lround(2385.0 * hz_mode / 2.0));
    int fd = open("/dev/MiSTer_cmd", O_WRONLY | O_NONBLOCK);
    if (fd < 0)
        return 0;
    int ok = write(fd, line, (size_t)n) == n;
    close(fd);
    return ok;
}

static void hz_tick(void)
{
    double t = dev_now_us();
    uint32_t r;
    if (hz_step == 1 && t - hz_t >= 1.5e6 && !splash_holds_screen()) {
        /* 50 and 60 are standard modes and get no FreeSync packet: with it and the game-mode one
         * an LG C1 went black for a moment now and then at 50 (and at no other rate), with the
         * signal steady, and not once both were gone. The game mode alone is asked for (PND_TV_GAME=0:
         * not even that) */
        /* PND_FREESYNC=0: the TV taken as one without FreeSync (a test of the other TVs' way on one with it) */
        const char *fs = getenv("PND_FREESYNC");
        /* A TV whose FreeSync range takes the rate gets it with the FreeSync packet, but within 2 of 50 or
         * 60: there the C1 went black for a moment now and then with it, at 50, 59.79 and 59.01, with the
         * game mode's packet beside it and without (at 59.01 with the FreeSync packet alone too, while
         * every mode uses FreeSync where it works), never at 45, 55, 65 or above. Such a rate, and any within 2 of 60 on other TVs, goes
         * as 50 and 60 do, a fixed signal with the game mode asked for: within half a percent of 60
         * (59.94, a game's 59.79) as CEA-861 lets a source's clock be, so any TV takes it; farther (59.01)
         * most do, some stutter (the C1 did), a few show nothing (any TV without FreeSync may be one of
         * them: Pinedra Collection's help says how to quit) */
        int lo = 0, hi = 0, plain = hz_mode == 50 || hz_mode == 60,
            fsync = !plain && (!fs || atoi(fs)) && tv_range(&lo, &hi) && hz_mode >= lo && hz_mode <= hi,
            close = fabs(hz_mode - 60.0) <= 2.0 || fabs(hz_mode - 50.0) <= 2.0,
            tv = fsync && !close,
            near = !plain && !tv && (fabs(hz_mode - 60.0) <= 2.0 || (fsync && close));
        hz_step = 0;
        if (plain || near)
            game_mode();
        if (hz_mode == 60)
            ;                           /* the screen's own, as far as anyone can tell: 30 or 60 by the swap alone */
        else if (!plain && !tv && !near)
            pnd_say("pinedra: PND_HZ: the screen stays as it is: %.4g a second needs a TV with FreeSync "
                    "(this one names %d to %d), or a rate within 2 of 60\n", hz_mode, lo, hi);
        else if (!tv_1080p())
            pnd_say("pinedra: PND_HZ: the screen stays in the player's mode: %.4g a second takes a 1080p "
                    "mode, which this screen's EDID does not list (or there is none to read)\n", hz_mode);
        else if (tv && !tv_follow(lo, hi > 100 ? 100 : hi, 1))
            pnd_say("pinedra: PND_HZ: the screen stays as it is: the HDMI transmitter could not be written\n");
        else if (!hz_send())
            pnd_say("pinedra: PND_HZ: the screen stays as it is: MiSTer's main program takes no command\n");
        else if (dev_display(dev, &hz_r)) {
            hz_step = 2, hz_t = t, hz_settle = 1;
            pnd_say("pinedra: the screen at %.4g a second for %d frames a second%s%s\n", hz_mode, hz_want,
                    pnd_swap_rule(vsync_req, getenv("PND_VSYNC"), hz_want) ? "" : ", no waiting for it (PND_VSYNC=0)",
                    near ? " (near a standard rate: without FreeSync)" : "");
            if (hz_mode > hz_want + 1.0)  /* (twice the rate, under 45) */
                hud_notice("Screen at %.4g Hz for %d fps", hz_mode, hz_want);
            else
                hud_notice("Screen at %.4g Hz", hz_mode);
        }
    } else if (hz_step == 2 && t - hz_t >= 2e6 && dev_display(dev, &r)) {
        double hz = ((r - hz_r) & 0xFFFF) * 1e6 / (t - hz_t);
        /* bit 16 of the display word: the count is HDMI's */
        if (hz_settle)
            hz_settle = 0;
        else if ((dev_display_flags(dev) & 1) && (hz < hz_mode * 0.97 || hz > hz_mode * 1.03) && hz_send()) {
            hz_settle = 1;
            if (!hz_said++)
                pnd_say("pinedra: the screen was at %.1f a second: its mode sent again\n", hz);
        }
        hz_t = t, hz_r = r;
    }
    if (hz_then)
        hz_then();
}

/* every swap: the core's clocks for each frame it finished since (it reports the last frame's
 * only, and finishes at most about one a swap, so nearly every frame is counted); every
 * stats_every frames: the line */
static void stats_tick(void)
{
    uint32_t frames, cycles;
    dev_status(dev, &frames, &cycles);
    int one = frames == core_frames_seen + 1;
    if (one)
        core_cycles_sum += cycles, core_frames_summed++;
    core_frames_seen = frames;
    const pnd_gl_stats *s = pnd_gl_get_stats();
    if (s->snapshots > snaps_max)
        snaps_max = s->snapshots;
    uint32_t n = s->frame;
    if (framelog) {
        double t = dev_now_us(), w = dev_wait_us, c = cpu_us();
        fprintf(framelog, "%u,%.3f,%.3f,%.3f,%.3f,%u,", n, (t - fl_t) / 1e3, (w - fl_wait) / 1e3, (c - fl_cpu) / 1e3,
                (thread_cpu_us - fl_driver) / 1e3, frames);
        if (one)
            fprintf(framelog, "%.3f", cycles / (1e3 * dev_core_mhz(dev)));
        fprintf(framelog, ",%.6f\n", t / 1e6);
        fl_t = t, fl_wait = w, fl_cpu = c, fl_driver = thread_cpu_us;
    }
    if (stats_every < 2 || n % stats_every)
        return;
    const char *td = getenv("PND_TEXDUMP");     /* PREFIX: the textures at each statistics line, PREFIX.N */
    if (td && td[0]) {
        char tp[512];
        snprintf(tp, sizeof tp, "%s.%u", td, n);
        FILE *tf = fopen(tp, "w");
        if (tf) {
            tex_dump(tf);
            fclose(tf);
        }
    }
    double t = dev_now_us(), w = dev_wait_us, c = cpu_us(), cp = dev_copy_cpu_us(dev), sc = dev_screen_us;
    char vs[384] = "", dt[64] = "";
    if (pnd_threaded)
        snprintf(dt, sizeof dt, ", the driver thread's %.2f", (thread_cpu_us - driver_mark) / stats_every / 1e3);
    if (g->swap_interval)
        snprintf(vs, sizeof vs, "; waiting for the screen %.2f ms", (sc - screen_mark) / stats_every / 1e3);
    int cc = dev_copy_core(dev, -1);
    if (cc >= 0)
        snprintf(vs + strlen(vs), sizeof vs - strlen(vs), "; the copy thread on core %d", cc);
    int ac = pnd_threaded ? thread_audio_core() : -1;
    if (ac >= 0)
        snprintf(vs + strlen(vs), sizeof vs - strlen(vs), "; SDL's audio on core %d", ac);
    size_t tcpu, tcore;
    unsigned tn;
    tex_memory(&tcpu, &tcore, &tn);
    snprintf(vs + strlen(vs), sizeof vs - strlen(vs), "; %u textures, %.1f MB on the CPU, %.1f MB in the core's memory",
             tn, tcpu / 1048576.0, tcore / 1048576.0);
    if (g->zl_n > 1)
        snprintf(vs + strlen(vs), sizeof vs - strlen(vs), "; %d depth layers", g->zl_n);
    const pnd_gl_stats *qs = pnd_gl_get_stats();
    snprintf(vs + strlen(vs), sizeof vs - strlen(vs), "; queues short in %u frames", qs->short_queues - short_mark);
    short_mark = qs->short_queues;
    if (qs->ord_triangles != ordt_mark)
        snprintf(vs + strlen(vs), sizeof vs - strlen(vs), "; ordered %.0f triangles and %.0f parts a frame",
                 (double)(qs->ord_triangles - ordt_mark) / stats_every, (double)(qs->ord_parts - ordp_mark) / stats_every);
    ordt_mark = qs->ord_triangles, ordp_mark = qs->ord_parts;
    uint32_t ft = __atomic_load_n(&fog_tables_made, __ATOMIC_RELAXED);
    if (ft != fogt_mark)                /* (0.5.80: Duke Nukem 3D's fog made one for nearly every draw with four kept) */
        snprintf(vs + strlen(vs), sizeof vs - strlen(vs), "; %u fog tables made", ft - fogt_mark);
    fogt_mark = ft;
    pnd_say("pinedra: frames %u-%u, %.2f ms each: waiting for the core %.2f ms, CPU %.2f ms "
            "(the copy thread's %.2f%s of it); the core %.2f ms a frame (%u frames counted); at most %u state "
            "snapshots a frame%s\n",
            n - stats_every, n - 1, (t - t_mark) / stats_every / 1e3, (w - wait_mark) / stats_every / 1e3,
            (c - cpu_mark) / stats_every / 1e3, (cp - copy_mark) / stats_every / 1e3, dt,
            core_frames_summed ? core_cycles_sum / (1e3 * dev_core_mhz(dev)) / core_frames_summed : 0.0,
            core_frames_summed, snaps_max,
            vs);
    t_mark = t, wait_mark = w, cpu_mark = c, copy_mark = cp, screen_mark = sc, driver_mark = thread_cpu_us;
    core_cycles_sum = 0, core_frames_summed = 0, snaps_max = 0;
}

/* each framebuffer is 8 MB (doc/CORE.md §5) */
static int fb_fits(int width, int height)
{
    uint32_t stride = (uint32_t)((width * 4 + 63) / 64) * 64;
    if (width < 1 || height < 1 || width > 2048 || (uint64_t)stride * (uint64_t)height > PND_FB1 - PND_FB0) {
        fprintf(stderr, "pinedra: %dx%d does not fit a framebuffer\n", width, height);
        return 0;
    }
    return 1;
}

int pnd_gl_open(int width, int height)
{
    if (dev)
        pnd_gl_close();
    if (!fb_fits(width, height))
        return 0;
    cpu_clock_start();                  /* PND_CPU_MHZ, once a program: before its first frame */
    prof_start();                       /* PND_PROF=FILE: the sampling profiler (prof.c) */
    dev_on_leave = cpu_clock_end;       /* ... and back when the core is lost, as at every other end */
    const char *ct = getenv("PND_COPY_THREAD");
    dev = dev_open(0, ct ? ct[0] != '0' : 2);
    /* the bin heap could not lie below the window (dev.c, which logs it): on screen with the notices */
    if (pnd_bin_fallback())
        hud_warning("Bin heap only %u MB: memory in use", pnd_bin_size() >> 20);
    const char *cn = getenv("PND_CANON");
    canon = cn ? fopen(cn, "w") : NULL;
    const char *sa = getenv("PND_SAFE");
    const char *ca = getenv("PND_CORE_AHEAD");
    const char *hl = getenv("PND_240P");
    /* PND_CAPTURE=DIR: one frame of the running game written into DIR as the core's simulation reads
     * it (gl_draw.c, capture_write), the frame after a file DIR.go appears (it is removed) */
    const char *cap = getenv("PND_CAPTURE");
    const char *pv = getenv("PND_PRESERVE");
    const char *ab = getenv("PND_ALPHA_BITS");
    pnd_gl_config cfg = { width, height, !env_off("PND_MSAA"), 1, 4, { 1.0, 1.0 }, canon, cap && cap[0] ? cap : NULL,
                          0xFFFFFFFFu, !env_off("PND_FAST"), sa ? atoi(sa) : dev_osd_area(dev), ca ? atoi(ca) : 0, hl && atoi(hl) > 0,
                          pv ? pv[0] == '1' : preserve_req, ab && !strcmp(ab, "0") };
    pnd_gl_create(dev, &cfg);
    hud_hold = 0;
    /* the overlay's notices of what this start runs with (hud.c; PND_HUD 2 or 3) */
    if (cfg.half_lines)
        hud_notice("240p mode");
    {
        const char *mm = getenv("PND_MIPMAPS"), *t16 = getenv("PND_TEX16");
        int mhz = cpu_clock_mhz();
        if (mm && atoi(mm) > 0)
            hud_notice(atoi(mm) > 1 ? "Mipmaps: Smooth" : "Mipmaps: Fast");
        if (t16 && atoi(t16) > 0)
            hud_notice(atoi(t16) > 1 ? "Textures: 16 bit" : "Textures: Smart 16 bit");
        if (mhz > 0 && mhz != 800)
            hud_notice("CPU at %d MHz", mhz);
    }
    t_open = t_mark = dev_now_us();
    wait_open = wait_mark = dev_wait_us;
    cpu_open = cpu_mark = cpu_us();
    copy_mark = dev_copy_cpu_us(dev);
    screen_mark = dev_screen_us;
    pnd_gl_swap_interval(vsync_req);
    const char *st = getenv("PND_STATS");
    stats_every = st ? (unsigned)atoi(st) : 0;
    const char *fl = getenv("PND_FRAMELOG");
    framelog = fl ? fopen(fl, "a") : NULL;
    if (framelog) {
        setvbuf(framelog, NULL, _IOFBF, 1 << 20);
        fputs("frame,ms,wait_ms,cpu_ms,driver_ms,core_frame,core_ms,t_s\n", framelog);
        fl_t = t_open, fl_wait = wait_open, fl_cpu = cpu_open, fl_driver = 0;
    }
    if (stats_every > 1 || framelog) {
        uint32_t cycles;
        dev_status(dev, &core_frames_seen, &cycles);
        g->on_swap = stats_tick;
    }
    /* a fixed frame rate, if asked for */
    hz_step = 0, hz_said = 0, hz_settle = 0;
    if (hz_interval() && dev_display(dev, &hz_r)) {
        hz_step = 1, hz_t = dev_now_us();
        hz_then = g->on_swap;
        g->on_swap = hz_tick;
    }
    /* the analog output's refresh, if asked for (else none left over from a program that did not close) */
    scan_open();
    /* no waiting left over from a program that did not close; then the three steps, if asked for */
    dev_frame_wait(dev, 0);
    const char *vr = getenv("PND_VRR");
    vrr = 0;
    if (vr && vr[0] == '1' && !hz_step && dev_display(dev, &vrr_r)) {
        vrr_r = dev_screen_wait(dev, vrr_r, 1);
        vrr = 1, vrr_t = dev_now_us();
        vrr_then = g->on_swap;
        g->on_swap = vrr_tick;
    }
    /* the screen as it is: the TV's game mode all the same */
    own_step = 0;
    if (!hz_step && !vrr) {
        own_step = 1, own_t = dev_now_us();
        own_then = g->on_swap;
        g->on_swap = own_tick;
    }
    if (!env_off("PND_THREAD")) {
        const char *c = getenv("PND_DRIVER_CORE");
        driver_mark = thread_cpu_us = 0;
        if (!pnd_thread_start(c ? atoi(c) : 1))
            fprintf(stderr, "pinedra: the driver thread did not start; the driver runs in the game's thread\n");
    }
    /* the start animation: in the driver thread's turn, before the game's first call, while the
     * game's thread goes on (it waits at its second swap, or for a sync); without the thread, here */
    if (splash_wanted()) {
        if (pnd_threaded)
            thread_call(splash_call, width, height);
        else
            splash_play(width, height);
    }
    return 1;
}

static void splash_call(int width, int height)
{
    splash_play(width, height);
}

static void safe_now(int percent, int unused)
{
    (void)unused;
    fb_safe(percent);
}

void pnd_gl_safe(int percent)
{
    if (!dev)
        return;
    /* in the driver thread's turn, in order with the calls; the queries' shadow at once */
    if (pnd_threaded) {
        shadow_safe(pnd_area_on(percent));
        thread_call(safe_now, percent, 0);
    } else
        safe_now(percent, 0);
}

/* what the TV on HDMI says of itself right now (tv_range_now: 1 and its FreeSync range in frames a
 * second, 0 a TV without one, -1 no TV): for Pinedra Collection's Frame rate, which offers the rates
 * PND_HZ would set. Nothing of the GL state, any thread, with or without a context; 30 ms */
int pnd_gl_tv_range(int *min_hz, int *max_hz)
{
    return tv_range_now(min_hz, max_hz);
}

/* the ARM's clock as it is right now, MHz (cpu.c: the kernel's figure, or the clock manager's
 * registers; 0 unknown). Nothing of the GL state, any thread, with or without a context */
int pnd_gl_cpu_mhz(void)
{
    return cpu_clock_mhz();
}

/* ... and set, to stay (cpu.c, cpu_clock_set); the clock afterwards, MHz */
int pnd_gl_cpu_set(int mhz)
{
    return cpu_clock_set(mhz);
}

/* the overlay's mode from now on, -1 its statistics toggled (hud.c, hud_set); the mode afterwards */
int pnd_gl_hud(int mode)
{
    return hud_set(mode);
}

/* 1: the driver watches Alt + Print Screen itself (0.5.54, hud.c); the runtime's SDL then only keeps
 * the key from the program instead of calling pnd_gl_hud too (a driver before: the call) */
int pnd_gl_hud_keys(void)
{
    return 1;
}

/* the core's own version (dev.c, dev_core_release; doc/CORE.md §6, 0x58, identity level 15 on) into
 * BUF as "MAJOR.MINOR.PATCH", "" when the core reports none (an older core: the word then holds what
 * an earlier core left in memory, so only the level tells); the identity level, 0 without a
 * Pinedra core (no context yet, emulation). Nothing of the GL state; any thread with a context */
int pnd_gl_core_version(char *buf, int n)
{
    if (buf && n > 0)
        buf[0] = 0;
    if (!dev || dev_emulated(dev))
        return 0;
    unsigned v[3];
    if (buf && n > 0 && dev_core_release(dev, v))
        snprintf(buf, (size_t)n, "%u.%u.%u", v[0], v[1], v[2]);
    return (int)dev_core_version(dev);
}

/* 1 once the driver has found its core gone (another core loaded, this one loaded again, or
 * another program on it) and has asked the program to end; 0 before, and without a device. For
 * whatever of the program reaches the machine by another way than the core's memory: the
 * runtime's sound driver (SDL_mraudio.c) writes nothing into MiSTer's sound ring from then on,
 * which the core loaded next would play. Any thread */
int pnd_gl_core_gone(void)
{
    return dev_core_gone();
}

/* a store into the control block, apart from the GL state: from the caller's thread at once */
void pnd_gl_position(int x, int y)
{
    if (dev)
        dev_position(dev, x, y);
}

/* likewise: the interlaced analog modes' lines mixed (dev_analog_mix); 1 when the core takes it */
int pnd_gl_crt_mix(int strength)
{
    return dev ? dev_analog_mix(dev, strength) : 0;
}

static void interval_now(int interval, int unused)
{
    (void)unused;
    g->swap_interval = interval < 0 ? 1 : interval > 4 ? 4 : interval;
    if (!dev_display(dev, &g->vs_refresh))
        g->swap_interval = 0;
}

void pnd_gl_swap_interval(int interval)
{
    vsync_req = interval;
    /* PND_VSYNC over the program's interval, and a fixed frame rate's refreshes over both unless
     * the vertical sync was turned off by name, PND_VSYNC=0 (swap_rule.h) */
    hz_interval();
    interval = pnd_swap_rule(interval, getenv("PND_VSYNC"), hz_want);
    if (!dev)
        return;
    /* in the driver thread's turn, in order with the calls: a sync would wait for everything
     * queued, the start animation too (SDL sets the interval right after the context) */
    if (pnd_threaded)
        thread_call(interval_now, interval, 0);
    else
        interval_now(interval, 0);
}

/* the back buffer kept or not (gl_state.c, fb_preserve), in order with the calls before; PND_PRESERVE
 * set either way decides instead */
int pnd_gl_preserve(int on)
{
    const char *pv = getenv("PND_PRESERVE");
    int asked = on != 0;
    preserve_req = asked;
    if (pv && (pv[0] == '0' || pv[0] == '1'))
        on = pv[0] == '1';
    /* asked for and turned off by PND_PRESERVE=0: not kept, and the program is told (0.5.40; it
     * was told 1, "turned off", and drew as if its frames were kept) */
    if (asked && !on)
        return 0;
    if (!dev)
        return 1;
    pnd_thread_sync();
    return fb_preserve(on);
}

/* the frame being drawn takes the size if nothing is drawn into it yet, else the next frame */
int pnd_gl_resize(int width, int height)
{
    if (!dev || !fb_fits(width, height))
        return 0;
    pnd_thread_sync();
    fb_resize(width, height);
    return 1;
}

void pnd_gl_close(void)
{
    if (!dev)
        return;
    pnd_thread_stop();                  /* every call executed; the driver in this thread again */
    if (vrr) {                          /* the mode's own refreshes again */
        dev_frame_wait(dev, 0);
        vrr = 0;
    }
    hz_step = 0, own_step = 0;
    if (scan_now > 0) {                 /* the modes' own timing again: a program's rate leaves with it */
        static const uint16_t none[PND_SCAN_MODES];
        dev_scan(dev, none);
        scan_now = 0;
    }
    tv_restore();                       /* the TV's packets as they were (the mode is main's: the next core load) */
    pnd_say_flush();                    /* the lines said at the swaps before the close's own */
    const char *st = getenv("PND_STATS");
    uint32_t n = pnd_gl_get_stats()->frame;
    if (st && st[0] == '1' && n) {
        uint32_t frames, cycles;
        dev_status(dev, &frames, &cycles);
        double wall = dev_now_us() - t_open, wait = dev_wait_us - wait_open, copy = dev_copy_cpu_us(dev);
        fprintf(stderr, "pinedra: %u frames, %.2f ms each (%.1f fps): waiting for the core %.2f ms, "
                "CPU %.2f ms (the copy thread's %.2f of it); the core's last frame %u clocks\n",
                n, wall / n / 1e3, n * 1e6 / wall, wait / n / 1e3, (cpu_us() - cpu_open) / n / 1e3,
                copy / n / 1e3, cycles);
        /* what a frame hands the core (0.5.26): the bin heap's and the vertex buffers' load */
        const pnd_gl_stats *ps = pnd_gl_get_stats();
        fprintf(stderr, "pinedra: a frame: %.0f triangles to the core (%.0f drawn, %.0f clipped), %.0f draws, "
                "%.2f MB of vertex data; at most %u triangles (frame %u) and %.2f MB; texture heap up to %.1f MB, "
                "%u waits for room\n", (double)ps->triangles_out / n,
                (double)ps->triangles_in / n, (double)ps->clipped / n, (double)ps->draws / n,
                (double)ps->vertex_bytes / n / 1048576.0, ps->tri_frame_max, ps->tri_frame_max_at,
                ps->vtx_frame_max / 1048576.0, ps->tex_heap_top / 1048576.0, ps->tex_heap_waits);
        if (ps->vtx_borrows || ps->vtx_dropped)
            fprintf(stderr, "pinedra: %u frames' vertex data took the other vertex buffers, %llu draws dropped\n",
                    ps->vtx_borrows, (unsigned long long)ps->vtx_dropped);
        if (ps->bin_overflow)
            fprintf(stderr, "pinedra: the core's bin heap overflowed by frame %u\n", ps->bin_overflow);
        if (ps->pal_expansions || ps->pal_reuses)
            fprintf(stderr, "pinedra: paletted textures: %u expansions through another palette, %u images made "
                    "with a palette before bound again\n", ps->pal_expansions, ps->pal_reuses);
        if (ps->tex_direct)
            fprintf(stderr, "pinedra: %u texture uploads straight from the application's pixels or indices\n",
                    ps->tex_direct);
    }
    if (framelog)                       /* the game's frames only, not the black one */
        fclose(framelog);
    framelog = NULL;
    /* a black frame last: the core keeps showing the last one, which must not look like a game
     * that still runs */
    hud_hold = 1;                       /* and nothing of the overlay on it (hud.c) */
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    pnd_gl_swap();
    uint32_t last = pnd_gl_get_stats()->fence;
    pnd_gl_destroy();
    dev_drain(dev);
    /* until the core has finished the last frame: a program that opens a context again at once
     * (ioquake3's vid_restart) starts its session only on an idle core */
    dev_fence_wait(dev, last);
    dev_close(dev);
    dev = NULL;
    if (canon)
        fclose(canon);

    canon = NULL;
}
