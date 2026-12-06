/* prof.c - A sampling profiler for the ports (0.5.33): PND_PROF=FILE. Every thread of the process
 * gets a timer of its own CPU time (timer_create on the thread's CPU clock, SIGEV_THREAD_ID), every
 * PND_PROF_US microseconds of it (1000) a SIGPROF to that thread, whose handler notes the thread,
 * the interrupted instruction and the return address (the caller of a leaf function). The samples
 * go into a ring and from there into FILE at the game's swaps (every PROF_FLUSH of them and at the
 * end), each flush followed by a mark (the swaps and milliseconds so far: profsym.py --last takes a
 * run's end, its play without its loading), with the process's memory map and the threads' names
 * in FILE.maps; threads that start
 * later (the driver thread, a game's sound thread) are found at the flushes. tools/profsym.py
 * names the functions from unstripped copies of the program and its libraries.
 *
 * What it shows is where each thread spends its CPU time, the game's own code, the C library's and
 * the driver's alike: what the global-timer measurements of the driver's functions (0.5.30, 0.5.31)
 * could not, for a whole game in play. A sample costs the thread about 2 us; at 1 kHz under 0.3 %.
 * A game killed by SIGKILL keeps what the last flush wrote. */
#define _GNU_SOURCE
#include <dirent.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "prof.h"

#define RING (1u << 16)                 /* samples between two flushes at most */
#define PROF_FLUSH 30                   /* swaps */
#define MAX_THREADS 128

typedef struct {
    _Atomic uint32_t tid;               /* 0: not written yet */
    uint32_t pc, lr;
} sample;

static sample *ring;
int prof_on;
static _Atomic uint32_t taken;          /* slots taken by the handler */
static uint32_t flushed;                /* slots written to the file */
static _Atomic uint32_t lost;
static FILE *out;
static char *maps_path;
static int period_us, swaps;
static int tids[MAX_THREADS], ntids;
static int timers[MAX_THREADS];          /* the kernel timer of each (at_end deletes them) */
static struct timespec t_start;
static char tnames[MAX_THREADS][20];    /* each thread's name as last read (it may rename itself) */

static void on_sample(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    uint32_t i = atomic_fetch_add_explicit(&taken, 1, memory_order_relaxed);
    if (i - flushed >= RING) {          /* the flushes fell behind */
        atomic_fetch_add_explicit(&lost, 1, memory_order_relaxed);
        return;
    }
    sample *s = &ring[i % RING];
    const ucontext_t *uc = ctx;
#if defined(__arm__)
    s->pc = (uint32_t)uc->uc_mcontext.arm_pc, s->lr = (uint32_t)uc->uc_mcontext.arm_lr;
#elif defined(__x86_64__)
    s->pc = (uint32_t)uc->uc_mcontext.gregs[REG_RIP], s->lr = 0;
#elif defined(__aarch64__)
    s->pc = (uint32_t)uc->uc_mcontext.pc, s->lr = (uint32_t)uc->uc_mcontext.regs[30];
#else
    (void)uc;
    s->pc = s->lr = 0;
#endif
    atomic_store_explicit(&s->tid, (uint32_t)si->si_value.sival_int, memory_order_release);
}

/* a timer on each thread of the process that has none yet */
static void add_threads(void)
{
    DIR *d = opendir("/proc/self/task");
    if (!d)
        return;
    for (struct dirent *e; (e = readdir(d));) {
        int tid = atoi(e->d_name), known = 0;
        if (tid <= 0)
            continue;
        for (int i = 0; i < ntids; i++)
            known |= tids[i] == tid;
        if (known || ntids == MAX_THREADS)
            continue;
        struct sigevent ev;
        memset(&ev, 0, sizeof ev);
        ev.sigev_notify = SIGEV_THREAD_ID;
        ev.sigev_signo = SIGPROF;
        ev.sigev_value.sival_int = tid;
        ev._sigev_un._tid = tid;
        clockid_t clk = (clockid_t)((~(unsigned)tid << 3) | 6);    /* the thread's CPU clock (CPUCLOCK_SCHED) */
        int t;                          /* the kernel's timer id: its calls direct (glibc 2.31 has them in librt) */
        if (syscall(SYS_timer_create, clk, &ev, &t))
            continue;
        struct itimerspec its = { { 0, period_us * 1000L }, { 0, period_us * 1000L } };
        syscall(SYS_timer_settime, t, 0, &its, NULL);
        timers[ntids] = t;
        tids[ntids++] = tid;
    }
    closedir(d);
}

/* the code mappings seen so far: a library unloaded before the end (OpenJK unloads its renderer
 * and game module when it quits, before exit's last flush) keeps its place in FILE.maps */
#define MAX_SEEN 512
static char *seen[MAX_SEEN];
static int nseen;

static void write_maps(void)
{
    FILE *m = fopen(maps_path, "w"), *src = fopen("/proc/self/maps", "r");
    if (m && src) {
        char line[1024];
        int now[MAX_SEEN] = { 0 };
        while (fgets(line, sizeof line, src)) {
            fputs(line, m);
            char perms[8] = "";
            if (sscanf(line, "%*s %7s", perms) != 1 || !strchr(perms, 'x'))
                continue;
            int k = 0;
            while (k < nseen && strcmp(seen[k], line))
                k++;
            if (k == nseen && nseen < MAX_SEEN)
                seen[nseen++] = strdup(line);
            if (k < MAX_SEEN)
                now[k] = 1;
        }
        for (int k = 0; k < nseen; k++)
            if (!now[k])
                fputs(seen[k], m);      /* gone since: as it was */
        for (int i = 0; i < ntids; i++) {
            char p[64], name[sizeof tnames[0]];
            snprintf(p, sizeof p, "/proc/self/task/%d/comm", tids[i]);
            FILE *c = fopen(p, "r");
            if (c) {
                if (fgets(name, sizeof name, c)) {
                    name[strcspn(name, "\n")] = 0;
                    snprintf(tnames[i], sizeof tnames[i], "%s", name);
                }
                fclose(c);
            }
            fprintf(m, "#thread %d %s\n", tids[i], tnames[i][0] ? tnames[i] : "?");
        }
        fprintf(m, "#period_us %d\n#lost %u\n", period_us, atomic_load(&lost));
    }
    if (src)
        fclose(src);
    if (m)
        fclose(m);
}

static void flush(void)
{
    uint32_t end = atomic_load_explicit(&taken, memory_order_relaxed);
    for (; flushed != end; flushed++) {
        sample *s = &ring[flushed % RING];
        uint32_t tid = atomic_load_explicit(&s->tid, memory_order_acquire);
        if (!tid)
            break;                      /* a handler still at it: next time */
        uint32_t w[3] = { tid, s->pc, s->lr };
        fwrite(w, sizeof w, 1, out);
        atomic_store_explicit(&s->tid, 0, memory_order_relaxed);
    }
    /* a mark: the swaps so far and the milliseconds since the start (profsym.py --last) */
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    uint32_t mark[3] = { 0xFFFFFFFFu, (uint32_t)swaps,
                         (uint32_t)((now.tv_sec - t_start.tv_sec) * 1000 + (now.tv_nsec - t_start.tv_nsec) / 1000000) };
    fwrite(mark, sizeof mark, 1, out);
    fflush(out);
    add_threads();
    write_maps();
}

/* the end (exit, or the library unloaded: atexit runs then too): the timers deleted and SIGPROF ignored
 * before anything else, since a program that unloads the library and goes on (Marvel vs. Capcom 2's
 * port prints its counters after it closed GL, 2026-11-23) took a tick of a timer still running into
 * a handler no longer mapped, a segmentation fault at its end */
static void at_end(void)
{
    for (int i = 0; i < ntids; i++)
        syscall(SYS_timer_delete, timers[i]);
    ntids = 0;
    signal(SIGPROF, SIG_IGN);
    if (out)
        flush();
}

void prof_start(void)
{
    const char *f = getenv("PND_PROF");
    if (out || !f || !*f)
        return;
    const char *us = getenv("PND_PROF_US");
    period_us = us ? atoi(us) : 1000;
    period_us = period_us < 100 ? 100 : period_us > 100000 ? 100000 : period_us;
    ring = calloc(RING, sizeof *ring);
    maps_path = malloc(strlen(f) + 6);
    if (!ring || !maps_path || !(out = fopen(f, "wb"))) {
        fprintf(stderr, "pinedra: PND_PROF: cannot write %s\n", f);
        return;
    }
    sprintf(maps_path, "%s.maps", f);
    prof_on = 1;
    clock_gettime(CLOCK_MONOTONIC, &t_start);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sample;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPROF, &sa, NULL);
    add_threads();
    write_maps();
    atexit(at_end);
    fprintf(stderr, "pinedra: PND_PROF: sampling every %d us of each thread's CPU time into %s\n", period_us, f);
}

/* A wait of the game's thread for the driver thread, as a record of its own (thread 0xFFFFFFFE, the
 * waiter's caller, the microseconds): CPU-time samples do not see a thread that sleeps, and a game
 * that waits for its driver thread (a query that needs the queue executed, a full queue, the frames
 * ahead at a swap) loses the overlap of the two threads */
void prof_wait(const void *who, double us)
{
    if (!out)
        return;
    uint32_t i = atomic_fetch_add_explicit(&taken, 1, memory_order_relaxed);
    if (i - flushed >= RING) {
        atomic_fetch_add_explicit(&lost, 1, memory_order_relaxed);
        return;
    }
    sample *s = &ring[i % RING];
    s->pc = (uint32_t)(uintptr_t)who, s->lr = us < 4e9 ? (uint32_t)us : 0xFFFFFFFFu;
    atomic_store_explicit(&s->tid, 0xFFFFFFFEu, memory_order_release);
}

void prof_swap(void)
{
    if (out && ++swaps % PROF_FLUSH == 0)
        flush();
}

void prof_end(void)
{
    at_end();
}
