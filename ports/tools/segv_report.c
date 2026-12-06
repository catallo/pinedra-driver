/* segv_report.c - Reports where a program dies of a fatal signal, for a device without core dumps:
 * LD_PRELOAD it, and on SIGSEGV, SIGBUS, SIGILL, SIGFPE or SIGABRT it writes to stderr the signal,
 * the faulting address, the PC, LR and SP, and the lines of /proc/self/maps that hold the PC and
 * the LR (to resolve offline with addr2line against the library at that offset), then dies of the
 * signal as before. launch.sh preloads it for every game (/media/fat/pinedra/lib/segv_report.so, its
 * log /tmp/pinedra_launch.log). Runs on the MiSTer:
 *
 *     LD_PRELOAD=/tmp/segv_report.so GAME ... */
#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

static void put(const char *s) { (void)!write(2, s, strlen(s)); }

static void hex(const char *label, uintptr_t v)
{
    char b[32] = " 0x";
    for (int i = 0; i < 8; i++)
        b[3 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
    put(label), put(b), put("\n");
}

/* the maps lines whose range holds a */
static void maps_line(uintptr_t a)
{
    static char buf[65536];
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0)
        return;
    ssize_t n = 0, r;
    while (n < (ssize_t)sizeof buf - 1 && (r = read(fd, buf + n, sizeof buf - 1 - n)) > 0)
        n += r;
    close(fd);
    buf[n] = 0;
    for (char *l = buf; *l;) {
        char *e = strchr(l, '\n');
        if (e)
            *e = 0;
        uintptr_t lo = 0, hi = 0;
        char *p = l;
        while (*p && *p != '-')
            lo = lo * 16 + (*p >= 'a' ? *p - 'a' + 10 : *p - '0'), p++;
        if (*p == '-')
            p++;
        while (*p && *p != ' ')
            hi = hi * 16 + (*p >= 'a' ? *p - 'a' + 10 : *p - '0'), p++;
        if (a >= lo && a < hi)
            put("  "), put(l), put("\n");
        if (!e)
            break;
        l = e + 1;
    }
}

static void handler(int sig, siginfo_t *si, void *ctx)
{
    ucontext_t *uc = ctx;
    put("\n*** segv_report: signal "), put(strsignal(sig)), put("\n");
    hex("fault address", (uintptr_t)si->si_addr);
#if defined(__arm__)
    uintptr_t pc = uc->uc_mcontext.arm_pc, lr = uc->uc_mcontext.arm_lr;
    hex("pc", pc), maps_line(pc);
    hex("lr", lr), maps_line(lr);
    hex("sp", uc->uc_mcontext.arm_sp);
#else
    (void)uc;
#endif
    signal(sig, SIG_DFL);
    raise(sig);
}

__attribute__((constructor)) static void install(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    static char stack[65536];
    stack_t ss = { .ss_sp = stack, .ss_size = sizeof stack };
    sigaltstack(&ss, NULL);
    int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    for (unsigned i = 0; i < sizeof sigs / sizeof sigs[0]; i++)
        sigaction(sigs[i], &sa, NULL);
}
