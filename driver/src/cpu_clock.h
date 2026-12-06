/* cpu_clock.h - the ARM's clock as a program asks for it (PND_CPU_MHZ=800, 1000 or 1200; cpu.c reads
 * and writes the kernel's files, the host check is tools/cpuclock.c, which runs these two functions
 * against a model of the kernel's side).
 *
 * The DE10-Nano's two cores run at 800 MHz. MiSTer's kernel (6.18 on) has a frequency driver of its
 * own, the module socfpga-cpufreq, with the steps 400 and 800 MHz and, behind cpufreq's "boost"
 * switch, 1000 and 1200. No other step exists: the PLL's plans are fixed in the kernel. What a board
 * takes is the board's: the test board ran its games at 1000 and froze at 1200 both times it was tried
 * (2026-11-15).
 *
 * The files' order matters (pnd_cpu_go), for three habits of the kernel's, each seen on the device:
 *   - Turning the boost switch on lifts the highest clock allowed to 1200 at once, and the kernel's
 *     default governor, "performance", goes there with it.
 *   - The governor "userspace" holds the clock it was last told, and remembers that figure: kept
 *     under it by a lower limit, it goes back up by itself as soon as the limit is lifted. Its file
 *     shows the clock, not the figure.
 *   - A new limit is applied a moment after the kernel took it: read back at once, the file still
 *     shows the old one, and a clock told meanwhile is cut to the old one.
 * So:
 *   1  the governor "userspace"; found in charge already, it is told the clock it has, so that the
 *      figure it remembers is that one;
 *   2  a lower clock asked for: told now, before anything is allowed or forbidden;
 *   3  a boost step asked for: the switch on (the clock stays, by 1);
 *   4  the highest clock allowed set to the one asked for, and waited for until the file shows it
 *      (half a second at most): whatever governor comes later finds no way past it;
 *   5  a higher clock asked for: everything on its way to the card written first for a boost step (a
 *      board that does not take the clock freezes in that instant), then the clock told;
 *   6  no boost step asked for: the switch off again (which lifts 4's limit to 800: set once more).
 * The clock changes once, from where it was to where it is wanted, never by way of a third. A step
 * that fails leaves the clock where it was and the switch as it was found. With everything in place
 * already nothing is written.
 *
 * Whose clock it is (pnd_cpu_rule). A program that changes the clock puts it back when it ends, and
 * leaves a note while it runs (the clock it found, and who it is). A program that is ended by a
 * signal puts nothing back: the next one finds its note, sees that its writer is gone, and puts the
 * clock back itself before it does anything else, so a program without the setting always runs at
 * the clock the system had before a Pinedra program touched it. */
#ifndef PND_CPU_CLOCK_H
#define PND_CPU_CLOCK_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    PND_CPU_GOVERNOR,                   /* scaling_governor */
    PND_CPU_BOOST,                      /* cpufreq/boost: 1, the boost steps may be asked for */
    PND_CPU_MAX,                        /* scaling_max_freq: the highest clock allowed, kHz */
    PND_CPU_SPEED,                      /* scaling_setspeed: the clock for the governor "userspace", kHz */
    PND_CPU_NOW,                        /* cpuinfo_cur_freq: the clock as the hardware has it, kHz */
    PND_CPU_STEPS,                      /* scaling_available_frequencies */
    PND_CPU_BOOSTS,                     /* scaling_boost_frequencies */
    PND_CPU_FILES
};

typedef struct pnd_cpu_io {
    int (*get)(void *ctx, int file, char *text, int size);  /* 1 and the file's text */
    int (*put)(void *ctx, int file, const char *text);      /* 1: the kernel took it */
    void (*flush)(void *ctx);                               /* sync() */
    void (*wait)(void *ctx);                                /* 10 ms */
} pnd_cpu_io;

static inline int pnd_cpu_num(const pnd_cpu_io *io, void *ctx, int file)
{
    char t[64];
    return io->get(ctx, file, t, sizeof t) ? atoi(t) : 0;
}

/* a list of clocks has this one */
static inline int pnd_cpu_has(const pnd_cpu_io *io, void *ctx, int file, int khz)
{
    char t[256];
    if (!io->get(ctx, file, t, sizeof t))
        return 0;
    for (char *p = t, *end; *p; p = end) {
        long n = strtol(p, &end, 10);
        if (end == p)
            break;
        if (n == khz)
            return 1;
    }
    return 0;
}

static inline int pnd_cpu_holds(const pnd_cpu_io *io, void *ctx)
{
    char t[64];
    return io->get(ctx, PND_CPU_GOVERNOR, t, sizeof t) && !strncmp(t, "userspace", 9) && (!t[9] || t[9] == '\n');
}

/* The clock to khz. Returns the clock afterwards (kHz; 0: it cannot be read); *why is NULL when
 * that is the one asked for, else what stood against it. */
static inline int pnd_cpu_go(const pnd_cpu_io *io, void *ctx, int khz, const char **why)
{
    char n[16];
    *why = NULL;
    int boost = pnd_cpu_has(io, ctx, PND_CPU_BOOSTS, khz);
    int now = pnd_cpu_num(io, ctx, PND_CPU_NOW);
    if (!now) {
        *why = "the kernel does not say what the clock is";
        return 0;
    }
    if (!boost && !pnd_cpu_has(io, ctx, PND_CPU_STEPS, khz)) {
        *why = "the kernel has no such step";
        return now;
    }
    int was_on = pnd_cpu_num(io, ctx, PND_CPU_BOOST) == 1, turned_on = 0;
    if (now == khz && was_on == boost && pnd_cpu_holds(io, ctx) && pnd_cpu_num(io, ctx, PND_CPU_MAX) == khz)
        return now;
    /* 1 */
    if (!pnd_cpu_holds(io, ctx)) {
        if (!io->put(ctx, PND_CPU_GOVERNOR, "userspace") || !pnd_cpu_holds(io, ctx)) {
            *why = "the kernel's governor \"userspace\", which holds a clock, cannot be set";
            return pnd_cpu_num(io, ctx, PND_CPU_NOW);
        }
        now = pnd_cpu_num(io, ctx, PND_CPU_NOW);
    } else {
        snprintf(n, sizeof n, "%d", now);
        if (!io->put(ctx, PND_CPU_SPEED, n)) {
            *why = "the kernel's governor does not take the clock it has";
            return pnd_cpu_num(io, ctx, PND_CPU_NOW);
        }
    }
    snprintf(n, sizeof n, "%d", khz);
    /* 2 */
    if (now > khz && !io->put(ctx, PND_CPU_SPEED, n)) {
        *why = "the kernel did not lower the clock";
        return pnd_cpu_num(io, ctx, PND_CPU_NOW);
    }
    /* 3 */
    if (boost && !was_on) {
        if (!io->put(ctx, PND_CPU_BOOST, "1")) {
            *why = "the kernel does not allow its boost steps";
            return pnd_cpu_num(io, ctx, PND_CPU_NOW);
        }
        turned_on = 1;
    }
    /* 4: before a higher clock nothing goes on without it; under a clock that is there already it
     * is the tidy state and no more */
    if (pnd_cpu_num(io, ctx, PND_CPU_MAX) != khz) {
        int ok = io->put(ctx, PND_CPU_MAX, n);
        for (int i = 0; ok && i < 50 && pnd_cpu_num(io, ctx, PND_CPU_MAX) != khz; i++)
            io->wait(ctx);
        if (now < khz && (!ok || pnd_cpu_num(io, ctx, PND_CPU_MAX) != khz)) {
            if (turned_on)
                io->put(ctx, PND_CPU_BOOST, "0");
            *why = "the highest clock allowed could not be set to it";
            return pnd_cpu_num(io, ctx, PND_CPU_NOW);
        }
    }
    /* 5 */
    if (now < khz) {
        if (boost)
            io->flush(ctx);
        if (!io->put(ctx, PND_CPU_SPEED, n)) {
            /* the governor remembers the figure it was told even so: the clock it has, again */
            snprintf(n, sizeof n, "%d", pnd_cpu_num(io, ctx, PND_CPU_NOW));
            io->put(ctx, PND_CPU_SPEED, n);
            if (turned_on)
                io->put(ctx, PND_CPU_BOOST, "0");
            *why = "the kernel did not raise the clock";
            return pnd_cpu_num(io, ctx, PND_CPU_NOW);
        }
    }
    /* 6: the switch puts the highest clock allowed back to the plain steps' top, so 4 once more */
    if (!boost && was_on && io->put(ctx, PND_CPU_BOOST, "0") && pnd_cpu_num(io, ctx, PND_CPU_MAX) != khz)
        io->put(ctx, PND_CPU_MAX, n);
    now = pnd_cpu_num(io, ctx, PND_CPU_NOW);
    if (now != khz)
        *why = "the kernel took every step and the clock is another";
    return now;
}

/* What a program does about the clock when it starts.
 *   want   PND_CPU_MHZ's clock, kHz (0: none asked for)
 *   now    the clock
 *   base   the note of a program that changed the clock: the clock it found (0: no note)
 *   alive  that program still runs
 * PND_CPU_LEAVE: nothing (a note whose writer is gone is removed all the same).
 * PND_CPU_BACK:  the clock to *to, a gone program's note says so; the note removed.
 * PND_CPU_SET:   the clock to *to, and back to *back when this program ends (the note is this
 *                program's from now on); *back equal to *to: nothing to put back, no note. */
enum { PND_CPU_LEAVE, PND_CPU_SET, PND_CPU_BACK };

static inline int pnd_cpu_rule(int want, int now, int base, int alive, int *to, int *back)
{
    *to = *back = 0;
    if (base && alive)                  /* a running program's clock is that program's */
        return PND_CPU_LEAVE;
    if (!want) {
        if (!base || base == now)
            return PND_CPU_LEAVE;
        *to = base;
        return PND_CPU_BACK;
    }
    if (!base)
        base = now;
    if (want == now && base == now)
        return PND_CPU_LEAVE;
    *to = want, *back = base;
    return PND_CPU_SET;
}

#endif
