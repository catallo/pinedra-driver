/* saytest.c - the host check of the driver's lines written by a thread of their own (src/say.c,
 * driver 0.5.79; tools/saytest.sh runs it).
 *
 *     saytest SAY.SO          all the checks; SAY.SO is say.c as a shared library, for the unloading
 *     saytest tail            (itself, as a child) 50 lines and a return from main
 *     saytest direct          (itself, as a child, PND_LOG_THREAD=0) a line that must be there at once
 *
 * stderr is a pipe of 4096 bytes here that the check reads when it chooses: left unread it is the
 * log that takes too long. Checked: no call of pnd_say waits for the write; the lines arrive whole
 * and in their order; a full ring costs lines, which are counted and told, never a wait;
 * pnd_say_flush returns when all is written, and after two seconds when nobody reads; the lines
 * said before a return from main are written; after a fork the child writes its own lines and none
 * of the parent's; the library unloaded leaves no thread behind and works when loaded again; with
 * PND_LOG_THREAD=0 a line is written before the call returns. */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#include "../src/say.h"

static int rd = -1;                     /* the read end of what is stderr here */
static int failures;
static char got[1 << 20];
static size_t got_n;

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        failures++;
}

/* stderr a small pipe */
static void pipe_stderr(void)
{
    int p[2];
    if (pipe(p) || fcntl(p[1], F_SETPIPE_SZ, 4096) < 0 || dup2(p[1], 2) < 0) {
        printf("FAIL no pipe for stderr\n");
        exit(1);
    }
    close(p[1]);
    rd = p[0];
}

/* everything that arrives until nothing has come for QUIET ms, into got[] */
static void take(int quiet)
{
    struct pollfd f = { .fd = rd, .events = POLLIN };
    got_n = 0;
    while (poll(&f, 1, quiet) > 0 && (f.revents & POLLIN)) {
        ssize_t k = read(rd, got + got_n, sizeof got - 1 - got_n);
        if (k <= 0)
            break;
        got_n += (size_t)k;
    }
    got[got_n] = 0;
}

static int threads(void)
{
    int n = 0;
    DIR *d = opendir("/proc/self/task");
    struct dirent *e;
    while (d && (e = readdir(d)))
        n += e->d_name[0] != '.';
    if (d)
        closedir(d);
    return n;
}

/* a line of 200 bytes with its number */
static void say_line(void (*say)(const char *, ...), int i)
{
    say("line %04d %.*s\n", i, 189, "........................................................................................"
        "........................................................................................................");
}

/* the numbered lines in got[], from FIRST on, each whole and the next in order: how many; *REST the
 * text after the last of them */
static int numbered(int first, const char **rest)
{
    const char *p = got;
    int n = 0;
    for (;;) {
        char head[24];
        snprintf(head, sizeof head, "line %04d ", first + n);
        const char *e = strchr(p, '\n');
        if (!e || e - p != 199 || strncmp(p, head, 10))
            break;
        p = e + 1, n++;
    }
    *rest = p;
    return n;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "tail")) {
        for (int i = 0; i < 50; i++)
            say_line(pnd_say, i);
        return 0;                       /* the library's end writes them */
    }
    if (argc == 2 && !strcmp(argv[1], "direct")) {
        pipe_stderr();
        pnd_say("at once\n");
        fcntl(rd, F_SETFL, O_NONBLOCK);
        char b[32];
        ssize_t k = read(rd, b, sizeof b);
        printf("%s\n", k == 8 && !memcmp(b, "at once\n", 8) && threads() == 1 ? "direct ok" : "direct FAIL");
        return 0;
    }
    if (argc != 2) {
        printf("usage: saytest SAY.SO\n");
        return 2;
    }
    const char *rest;
    char self[512];
    ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
    self[sl > 0 ? sl : 0] = 0;

    /* the lines said before a return from main, and PND_LOG_THREAD=0, each in a process of its own */
    {
        char cmd[700];
        snprintf(cmd, sizeof cmd, "%s tail 2>&1", self);
        FILE *f = popen(cmd, "r");
        got_n = f ? fread(got, 1, sizeof got - 1, f) : 0;
        got[got_n] = 0;
        int st = f ? pclose(f) : -1;
        check(st == 0 && numbered(0, &rest) == 50 && !*rest, "50 lines said before a return from main are written");
        snprintf(cmd, sizeof cmd, "PND_LOG_THREAD=0 %s direct", self);
        f = popen(cmd, "r");
        got_n = f ? fread(got, 1, sizeof got - 1, f) : 0;
        got[got_n] = 0;
        if (f)
            pclose(f);
        check(!strcmp(got, "direct ok\n"), "PND_LOG_THREAD=0: a line is written before the call returns, without a thread");
    }

    pipe_stderr();

    /* nobody reads: 40 lines, 8000 bytes, of which the pipe takes 4096 */
    double worst = 0;
    for (int i = 0; i < 40; i++) {
        double t = now_ms();
        say_line(pnd_say, i);
        t = now_ms() - t;
        if (t > worst)
            worst = t;
    }
    printf("     the longest of 40 calls with the log held: %.3f ms\n", worst);
    /* a call that waited for the write would never return here: nobody reads. The bound is wide for a busy machine */
    check(worst < 100.0, "no call waits for a log that takes nothing");
    check(threads() == 2, "one thread writes");
    double t = now_ms();
    pnd_say_flush();
    t = now_ms() - t;
    printf("     pnd_say_flush with the log held: %.0f ms\n", t);
    check(t > 1900 && t < 4000, "pnd_say_flush gives up after two seconds when nobody reads");
    take(300);
    check(numbered(0, &rest) == 40 && !*rest, "the 40 lines arrive whole and in order once the log is read");

    /* read while it is said: the flush returns with everything written */
    for (int i = 0; i < 12; i++)
        say_line(pnd_say, 100 + i);
    t = now_ms();
    pnd_say_flush();
    t = now_ms() - t;
    take(50);
    check(t < 1000 && numbered(100, &rest) == 12 && !*rest, "pnd_say_flush returns when all is written");

    /* a full ring: 200 lines, 40,000 bytes, into 16,384 of ring and 4,096 of pipe */
    worst = 0;
    for (int i = 0; i < 200; i++) {
        double t0 = now_ms();
        say_line(pnd_say, i);
        t0 = now_ms() - t0;
        if (t0 > worst)
            worst = t0;
    }
    check(worst < 100.0, "a full ring costs lines, not a wait");
    take(300);
    /* the writer takes lines while they are said, so those that got in need not be the first ones:
     * each whole, their numbers rising, and what was lost told in the last line */
    int in = 0, told = 0, last = -1, sound = 1;
    const char *p = got, *e;
    while ((e = strchr(p, '\n'))) {
        int i, k;
        if (sscanf(p, "line %d ", &i) == 1) {
            sound &= e - p == 199 && i > last;
            last = i, in++;
        } else if (sscanf(p, "pinedra: %d lines lost, the log took too long", &k) == 1)
            told += k, sound &= !e[1];
        else
            sound = 0;
        p = e + 1;
    }
    printf("     of 200 lines %d written, %d told as lost\n", in, told);
    check(sound && !*p && in >= 60 && in < 200 && told == 200 - in,
          "the lines lost are counted and told after the last one written");
    pnd_say("after\n");
    pnd_say_flush();
    take(50);
    check(!strcmp(got, "after\n"), "the next line is written as any other");

    /* a fork with lines queued and the log held: the child writes its own line, none of the parent's */
    for (int i = 0; i < 30; i++)
        say_line(pnd_say, 300 + i);     /* 6000 bytes: some in the pipe, the rest queued */
    fflush(stdout);
    pid_t c = fork();
    if (c == 0) {
        close(rd);
        t = now_ms();
        pnd_say_flush();                /* nothing of the child's is queued */
        int quick = now_ms() - t < 500;
        int o = open("/dev/null", O_WRONLY);    /* the child's line where it cannot wait behind the parent's */
        dup2(o, 2);
        pnd_say("child\n");
        exit(quick ? 7 : 8);            /* the library's end in the child: its line written, no wait */
    }
    int st = 0;
    t = now_ms();
    take(300);
    waitpid(c, &st, 0);
    check(WIFEXITED(st) && WEXITSTATUS(st) == 7 && now_ms() - t < 3000, "a child of a fork ends without waiting for the parent's lines");
    check(numbered(300, &rest) == 30 && !*rest, "the parent's 30 lines are written once, by the parent");

    /* say.c as a library, loaded, used, unloaded and loaded again */
    int before = threads();
    for (int round = 0; round < 2; round++) {
        void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        void (*say)(const char *, ...) = lib ? (void (*)(const char *, ...))dlsym(lib, "pnd_say") : NULL;
        if (!say) {
            check(0, "say.c as a shared library loads");
            break;
        }
        for (int i = 0; i < 5; i++)
            say_line(say, 500 + 10 * round + i);
        int with = threads();
        dlclose(lib);
        int after = threads();
        take(50);
        check(with == before + 1 && after == before && numbered(500 + 10 * round, &rest) == 5 && !*rest,
              round ? "loaded again it writes again, and leaves no thread again"
                    : "unloading the library writes its lines and leaves no thread");
    }

    printf("saytest: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
