/* cpuclock.c - the ARM's clock by the driver (../src/cpu_clock.h, ../src/cpu.c).
 *
 *     cc -std=gnu11 -Wall -Wextra -o /tmp/cpuclock driver/tools/cpuclock.c driver/src/cpu.c && /tmp/cpuclock
 *
 * Without arguments, on the PC: the check. pnd_cpu_go runs against a model of the kernel's side
 * (cpufreq with MiSTer's frequency driver: the steps 400 and 800 MHz, 1000 and 1200 behind the
 * boost switch; the governors, "userspace" with the figure it remembers; limits applied a moment
 * after they are written, as the device showed them) from every state the kernel's files can be in
 * to every step, and against kernels that refuse or ignore one thing each; then pnd_cpu_rule's
 * cases. What must hold: the clock changes once at most, straight to the step asked for, and is
 * never above the higher of the two; the files end as cpu_clock.h says, and the governor remembers
 * no other figure; a boost step is reached only with the card's writes flushed; a second call
 * writes nothing; a call that fails leaves the clock and the switch as found.
 *
 * On the MiSTer (make arm: build/arm/cpuclock):
 *     cpuclock now             the clock right now, MHz (cpu_clock_mhz, the library's pnd_gl_cpu_mhz)
 *     cpuclock set MHZ         the clock set and left (cpu_clock_set, the library's pnd_gl_cpu_set):
 *                              800, 1000 or 1200, until the next restart
 *     cpuclock run [SECONDS]   what a program's start does (cpu_clock_start: PND_CPU_MHZ, a note left
 *                              behind), the clock printed, SECONDS waited (5), the end */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../src/cpu.h"
#include "../src/cpu_clock.h"

/* cpu.c asks hud.c whether the program is one of Pinedra Collection's games (0.5.59: the player's
 * clock in all.cfg is for those alone); the tool is none, and sets the clocks it is told */
int pnd_collection_title(void)
{
    return 0;
}

enum { PERFORMANCE, USERSPACE, POWERSAVE, ONDEMAND };   /* ondemand: wherever the load put it */
static const char *const GOV[] = { "performance", "userspace", "powersave", "ondemand" };
enum { SANE, NO_USERSPACE, GOV_IGNORED, NO_BOOST, MAX_IGNORED, SPEED_FAILS, NO_BOOSTS, NOW_UNREADABLE, KERNELS };
static const char *const KERNEL[] = { "", " (a kernel without the governor userspace)", " (a kernel that ignores the governor)",
                                      " (a kernel that refuses the boost switch)", " (a kernel that ignores the highest clock)",
                                      " (a kernel that fails to change the clock)", " (a kernel without boost steps)",
                                      " (a kernel that does not say the clock)" };

typedef struct {
    int gov, boost, max, cur, fault;
    int mem;                            /* the figure "userspace" was last told */
    int req, pend;                      /* the highest clock asked for, and the waits until it is applied */
    int moves, peak, puts;              /* the clock's changes, its highest value, the files written */
    int flushed, unflushed;             /* a flush since the last write; a boost step reached without */
} kern;

static const int STEP[] = { 400000, 800000, 1000000, 1200000 };

static int top(const kern *k)
{
    return k->boost ? 1200000 : 800000;
}

static void clock_to(kern *k, int khz)
{
    if (khz == k->cur)
        return;
    if (khz > 800000 && khz > k->cur && !k->flushed)
        k->unflushed = 1;
    k->cur = khz, k->moves++;
    if (khz > k->peak)
        k->peak = khz;
}

/* the highest step allowed at or under khz */
static int step_under(const kern *k, int khz)
{
    int f = 400000;
    for (int i = 0; i < 4; i++)
        if (STEP[i] <= khz && STEP[i] <= top(k))
            f = STEP[i];
    return f;
}

/* the step for a clock asked of the kernel: within the limits, the lowest at or above it, else the
 * highest there is */
static int step_for(const kern *k, int khz)
{
    int t = khz < 400000 ? 400000 : khz > k->max ? k->max : khz, f = 0;
    for (int i = 3; i >= 0; i--)
        if (STEP[i] >= t && STEP[i] <= top(k))
            f = STEP[i];
    return f ? f : step_under(k, t);
}

/* a governor's answer to new limits */
static void limits(kern *k)
{
    if (k->gov == PERFORMANCE)
        clock_to(k, step_under(k, k->max));
    else if (k->gov == POWERSAVE)
        clock_to(k, 400000);
    else if (k->gov == USERSPACE)       /* back to its figure as far as the limits let it */
        clock_to(k, k->max < k->mem ? step_under(k, k->max) : step_for(k, k->mem));
    else if (k->cur > k->max)
        clock_to(k, step_under(k, k->max));
}

static int k_get(void *ctx, int file, char *text, int size)
{
    kern *k = ctx;
    switch (file) {
    case PND_CPU_GOVERNOR: snprintf(text, (size_t)size, "%s\n", GOV[k->gov]); return 1;
    case PND_CPU_BOOST: snprintf(text, (size_t)size, "%d\n", k->boost); return 1;
    case PND_CPU_MAX: snprintf(text, (size_t)size, "%d\n", k->max); return 1;
    case PND_CPU_SPEED: snprintf(text, (size_t)size, "%d\n", k->cur); return 1;    /* the clock, not the figure */
    case PND_CPU_NOW:
        if (k->fault == NOW_UNREADABLE)
            return 0;
        snprintf(text, (size_t)size, "%d\n", k->cur);
        return 1;
    case PND_CPU_STEPS: snprintf(text, (size_t)size, "400000 800000 \n"); return 1;
    case PND_CPU_BOOSTS:
        if (k->fault == NO_BOOSTS)
            return 0;
        snprintf(text, (size_t)size, "1000000 1200000 \n");
        return 1;
    }
    return 0;
}

static int k_put(void *ctx, int file, const char *text)
{
    kern *k = ctx;
    int v = atoi(text), f;
    k->puts++;
    switch (file) {
    case PND_CPU_GOVERNOR:
        k->flushed = 0;
        if (strcmp(text, "userspace") || k->fault == NO_USERSPACE)
            return 0;
        if (k->fault != GOV_IGNORED)
            k->gov = USERSPACE, k->mem = k->cur;        /* it starts at the clock it finds */
        return 1;
    case PND_CPU_BOOST:
        k->flushed = 0;
        if (v && (k->fault == NO_BOOST || k->fault == NO_BOOSTS))
            return 0;
        k->boost = v != 0;
        k->max = k->req = top(k);       /* the table's top at once; what follows from it a moment later */
        k->pend = 2;
        return 1;
    case PND_CPU_MAX:
        k->flushed = 0;
        if (k->fault != MAX_IGNORED)
            k->req = v, k->pend = 2;
        return 1;
    case PND_CPU_SPEED:
        if (k->gov != USERSPACE) {
            k->flushed = 0;
            return 0;
        }
        k->mem = v;                     /* remembered before anything is tried */
        f = step_for(k, v);
        if (f != k->cur && k->fault == SPEED_FAILS) {
            k->flushed = 0;
            return 0;
        }
        clock_to(k, f);
        k->flushed = 0;
        return 1;
    }
    return 0;
}

static void k_flush(void *ctx)
{
    ((kern *)ctx)->flushed = 1;
}

static void k_wait(void *ctx)
{
    kern *k = ctx;
    if (k->pend && !--k->pend) {
        k->max = k->req < 400000 ? 400000 : k->req > top(k) ? top(k) : k->req;
        limits(k);
    }
}

static const pnd_cpu_io K = { k_get, k_put, k_flush, k_wait };
static int bad, cases;

static void fail(const kern *k0, int want, int fault, const char *what, const kern *k)
{
    printf("FAIL %s%s: from %s, boost %d, at most %d, at %d to %d: ends %s, boost %d, at most %d, at %d (%d changes, "
           "highest %d)\n", what, KERNEL[fault], GOV[k0->gov], k0->boost, k0->max / 1000, k0->cur / 1000, want / 1000,
           GOV[k->gov], k->boost, k->max / 1000, k->cur / 1000, k->moves, k->peak / 1000);
    bad++;
}

static void one(int gov, int boost, int max, int cur, int mem, int want, int fault)
{
    kern k0 = { .gov = gov, .boost = boost, .max = max, .cur = cur, .mem = mem, .req = max, .fault = fault, .peak = cur }, k = k0;
    const char *why;
    int got = pnd_cpu_go(&K, &k, want, &why), higher = cur > want ? cur : want;
    cases++;
    while (k.pend)                      /* what the kernel still had to apply */
        k_wait(&k);
    /* whatever the kernel: never above both ends, one change at most, a boost step only flushed */
    if (k.peak > higher)
        fail(&k0, want, fault, "the clock went above both the one found and the one asked for", &k);
    if (k.moves > 1)
        fail(&k0, want, fault, "the clock changed more than once", &k);
    if (k.unflushed)
        fail(&k0, want, fault, "a boost step without the card's writes flushed", &k);
    if (fault != NOW_UNREADABLE && got != k.cur)
        fail(&k0, want, fault, "the clock returned is not the clock", &k);
    if (why) {
        /* refused: the clock and the switch as found, and no higher figure left with the governor
         * than it had */
        if (k.cur != cur)
            fail(&k0, want, fault, "refused, and the clock moved", &k);
        if (k.boost != boost)
            fail(&k0, want, fault, "refused, and the boost switch is not as found", &k);
        if (k.gov == USERSPACE && k.mem > k.cur && !(gov == USERSPACE && k.mem == mem))
            fail(&k0, want, fault, "refused, and the governor is left with a figure above the clock", &k);
        if (fault == SANE)
            fail(&k0, want, fault, "refused by a kernel that takes everything", &k);
        if ((fault == NO_BOOSTS || fault == NOW_UNREADABLE) && k.puts && (want > 800000 || fault == NOW_UNREADABLE))
            fail(&k0, want, fault, "written to a kernel that cannot do it", &k);
        return;
    }
    if (k.cur != want)
        fail(&k0, want, fault, "no complaint, and the clock is not the one asked for", &k);
    if (fault == NOW_UNREADABLE)
        fail(&k0, want, fault, "no complaint from a kernel that does not say the clock", &k);
    if (cur < want && k.max != want)
        fail(&k0, want, fault, "the clock raised without the highest clock allowed set to it", &k);
    if (fault != SANE)
        return;
    if (k.moves != (cur != want))
        fail(&k0, want, fault, "the clock's changes", &k);
    if (k.gov != USERSPACE || k.max != want || k.boost != (want > 800000))
        fail(&k0, want, fault, "the files' end state", &k);
    /* a state found whole is left alone, the governor's figure with it (it cannot be read) */
    if (k.mem != want && k.puts)
        fail(&k0, want, fault, "the governor remembers another figure", &k);
    int puts = k.puts;
    pnd_cpu_go(&K, &k, want, &why);
    if (why || k.puts != puts || k.cur != want)
        fail(&k0, want, fault, "a second call wrote something", &k);
}

static void rule(int want, int now, int base, int alive, int act, int to, int back, const char *what)
{
    int t, b, a = pnd_cpu_rule(want, now, base, alive, &t, &b);
    cases++;
    if (a != act || t != to || b != back)
        printf("FAIL the rule, %s: asked %d, at %d, note %d, its writer %s: %d to %d back %d, expected %d to %d back %d\n", what,
               want, now, base, alive ? "runs" : "gone", a, t, b, act, to, back), bad++;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "now")) {
        printf("%d\n", cpu_clock_mhz());
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "set")) {
        int mhz = atoi(argv[2]), got = cpu_clock_set(mhz);
        printf("%d\n", got);
        return got != mhz;
    }
    if (argc > 1 && !strcmp(argv[1], "run")) {
        int s = argc > 2 ? atoi(argv[2]) : 5;
        cpu_clock_start();
        printf("the CPU at %d MHz\n", cpu_clock_mhz());
        fflush(stdout);
        for (; s > 0; s--)
            nanosleep(&(struct timespec){ 1, 0 }, NULL);
        return 0;
    }
    for (int fault = 0; fault < KERNELS; fault++)
        for (int gov = 0; gov < 4; gov++)
            for (int boost = 0; boost < 2; boost++)
                for (int m = 0; m < (boost ? 4 : 2); m++)
                    for (int c = 0; c < 4; c++) {
                        /* "userspace": every figure it can remember, the clock where that and the
                         * limits put it. The governors that choose by themselves are where they choose */
                        kern k = { .boost = boost, .max = STEP[m] };
                        int cur = gov == USERSPACE ? (STEP[c] > k.max ? step_under(&k, k.max) : step_for(&k, STEP[c])) : STEP[c];
                        if (gov != USERSPACE && (c > m || (gov == PERFORMANCE && c != m) || (gov == POWERSAVE && c)))
                            continue;
                        for (int w = 0; w < 4; w++)
                            one(gov, boost, STEP[m], cur, STEP[c], STEP[w], fault);
                    }
    /* no clock asked for: nothing, but for a note whose writer is gone */
    rule(0, 800000, 0, 0, PND_CPU_LEAVE, 0, 0, "nothing asked, no note");
    rule(0, 1000000, 0, 0, PND_CPU_LEAVE, 0, 0, "nothing asked, the clock set by hand");
    rule(0, 1000000, 800000, 1, PND_CPU_LEAVE, 0, 0, "nothing asked, another program runs at its clock");
    rule(0, 1000000, 800000, 0, PND_CPU_BACK, 800000, 0, "nothing asked, a gone program's clock");
    rule(0, 800000, 1000000, 0, PND_CPU_BACK, 1000000, 0, "nothing asked, a gone program's lower clock");
    rule(0, 800000, 800000, 0, PND_CPU_LEAVE, 0, 0, "nothing asked, a gone program's note with the clock back already");
    /* a clock asked for */
    for (int w = 1; w < 4; w++)
        for (int n = 0; n < 4; n++) {
            if (n == w)
                rule(STEP[w], STEP[n], 0, 0, PND_CPU_LEAVE, 0, 0, "the clock asked for is there");
            else
                rule(STEP[w], STEP[n], 0, 0, PND_CPU_SET, STEP[w], STEP[n], "a clock asked for");
            rule(STEP[w], STEP[n], 800000, 1, PND_CPU_LEAVE, 0, 0, "a clock asked for, another program runs at its own");
            /* a gone program's note: its clock is the one to go back to, not the one found */
            for (int b = 0; b < 4; b++) {
                if (b == n && n == w)
                    rule(STEP[w], STEP[n], STEP[b], 0, PND_CPU_LEAVE, 0, 0, "a clock asked for, there, the note says the same");
                else
                    rule(STEP[w], STEP[n], STEP[b], 0, PND_CPU_SET, STEP[w], STEP[b], "a clock asked for, a gone program's note");
            }
        }
    if (bad)
        printf("%d FAILED of %d\n", bad, cases);
    else
        printf("cpuclock: all passed (%d cases)\n", cases);
    return bad != 0;
}
