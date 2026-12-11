/* say.c - the driver's lines on stderr while a game plays, from a thread of their own (say.h).
 *
 * A program's stderr may be a file on the MiSTer's SD card, and MiSTer mounts the card sync: a
 * write waits for the card. One line of 191 bytes took 13 ms there (4 to 29 ms, twelve writes
 * a quarter second apart, 2026-12-11) and 0.1 ms into /tmp, which is memory. The driver wrote its
 * lines where they arose, so a line at a swap made that frame late: a port that logs to the card
 * and asks for the statistics every 1800 frames (PND_STATS=1800) showed one frame twice every 30
 * seconds.
 *
 * pnd_say puts the line into a ring in memory and a thread writes it: the caller takes a lock for
 * a copy and never waits for the write. The lines keep their order and each is written whole, in
 * one write as long as stderr takes it in one. A line the ring has no room for is counted, not
 * waited for, and the writer says how many were lost.
 *
 * The thread: made at the first line; none of the program's signals (they are blocked while it is
 * made, as for the driver's other threads); any core, where a thread would inherit its maker's
 * (the driver thread's core 1, hud.c's sampler); nice 19, so that it runs beside a game without
 * taking from it, and still runs when both cores are busy. It is joined when the library ends
 * (exit, a return from main, dlclose: a program may load the driver with dlopen and unload it,
 * and a thread left in unloaded code would fail at its next step), after the lines are written,
 * and waited for two seconds at most. After a fork the child has no writer and an empty ring (the
 * parent writes what was queued), and makes its own at its first line.
 *
 * PND_LOG_THREAD=0: no thread, every line written at once as before 0.5.79 (to see a line the
 * moment it is said, while looking for a crash). */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include "say.h"

#define RING 16384                      /* 25 statistics lines and more */
#define LINE 1536

static char ring[RING];
static size_t put_at, got_at;           /* bytes put and bytes written since the start (never wrapped) */
static unsigned lost;                   /* lines the ring had no room for, not yet told */
static int state;                       /* 0 no writer yet, 1 it runs, 2 it is to end, -1 none: lines at once */
static pthread_t th;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t more = PTHREAD_COND_INITIALIZER, idle = PTHREAD_COND_INITIALIZER;

static void out(const char *p, size_t n)
{
    while (n) {
        ssize_t k = write(2, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return;                     /* no stderr to write to: the line is gone, as an fprintf's */
        p += k, n -= (size_t)k;
    }
}

static void *writer(void *arg)
{
    (void)arg;
    cpu_set_t all;
    CPU_ZERO(&all);
    for (int c = 0; c < CPU_SETSIZE && c < 8; c++)
        CPU_SET(c, &all);
    pthread_setaffinity_np(pthread_self(), sizeof all, &all);
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 19);
    char buf[4096 + 64];
    pthread_mutex_lock(&lock);
    for (;;) {
        while (put_at == got_at && !lost && state == 1) {
            pthread_cond_broadcast(&idle);
            pthread_cond_wait(&more, &lock);
        }
        if (put_at == got_at && !lost)
            break;                      /* to end, and nothing left */
        size_t n = put_at - got_at, at = got_at % RING;
        if (n > 4096)
            n = 4096;
        size_t first = n < RING - at ? n : RING - at;
        memcpy(buf, ring + at, first);
        memcpy(buf + first, ring, n - first);
        /* whole lines only: every put is a whole line, and none is longer than the buffer */
        size_t whole = n;
        while (whole && buf[whole - 1] != '\n')
            whole--;
        if (whole)
            n = whole;
        size_t m = 0;
        if (lost && n == put_at - got_at) {     /* after the last line that got in */
            m = (size_t)snprintf(buf + n, 64, "pinedra: %u lines lost, the log took too long\n", lost);
            lost = 0;
        }
        pthread_mutex_unlock(&lock);
        out(buf, n + m);
        pthread_mutex_lock(&lock);
        got_at += n;
    }
    pthread_cond_broadcast(&idle);
    pthread_mutex_unlock(&lock);
    return NULL;
}

/* after a fork, in the child: no writer here, and the lines queued are the parent's to write */
static void child(void)
{
    pthread_mutex_init(&lock, NULL);
    pthread_cond_init(&more, NULL);
    pthread_cond_init(&idle, NULL);
    put_at = got_at = 0, lost = 0;
    if (state > 0)
        state = 0;
}

/* lock held */
static void start(void)
{
    static int forks;
    const char *e = getenv("PND_LOG_THREAD");
    state = -1;
    if (e && e[0] == '0')
        return;
    pthread_attr_t at;
    sigset_t all, old;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 128 * 1024);
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);     /* the new thread's mask: none of the program's signals */
    state = 1;
    if (pthread_create(&th, &at, writer, NULL))
        state = -1;
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    pthread_attr_destroy(&at);
    if (state == 1) {
        pthread_setname_np(th, "pnd-log");
        if (!forks++)
            pthread_atfork(NULL, NULL, child);
    }
}

void pnd_say(const char *fmt, ...)
{
    char line[LINE];
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (k <= 0)
        return;
    size_t n = (size_t)k;
    if (n >= sizeof line) {             /* cut, with its line end */
        n = sizeof line - 1;
        line[n - 1] = '\n';
    }
    pthread_mutex_lock(&lock);
    if (state == 0)
        start();
    if (state != 1) {
        pthread_mutex_unlock(&lock);
        out(line, n);
        return;
    }
    if (RING - (put_at - got_at) < n)
        lost++;
    else {
        size_t at = put_at % RING, first = n < RING - at ? n : RING - at;
        memcpy(ring + at, line, first);
        memcpy(ring, line + first, n - first);
        put_at += n;
    }
    pthread_cond_signal(&more);
    pthread_mutex_unlock(&lock);
}

/* lock held: waits until the ring is written, two seconds at most */
static void written(void)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 2;
    while ((put_at != got_at || lost) && pthread_cond_timedwait(&idle, &lock, &until) == 0)
        ;
}

void pnd_say_flush(void)
{
    pthread_mutex_lock(&lock);
    if (state == 1)
        written();
    pthread_mutex_unlock(&lock);
}

/* the library's end: the lines written, the thread gone before its code is. A writer still held
 * by its write after two seconds is left (the process is ending, or the program unloads a driver
 * whose log nobody reads) */
__attribute__((destructor)) static void say_end(void)
{
    pthread_mutex_lock(&lock);
    int ran = state == 1;
    if (ran) {
        written();
        state = 2;
        pthread_cond_signal(&more);
    }
    pthread_mutex_unlock(&lock);
    if (ran) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += 2;
        pthread_timedjoin_np(th, NULL, &until);
        pthread_mutex_lock(&lock);
        state = -1;                     /* what is said from here on: at once */
        pthread_mutex_unlock(&lock);
    }
}
