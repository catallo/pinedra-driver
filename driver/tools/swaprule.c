/* swaprule.c - the swap's interval with the program's own, PND_VSYNC and a fixed frame rate
 * (../src/swap_rule.h). Built and run on the PC:
 *
 *     cc -std=gnu11 -Wall -Wextra -o /tmp/swaprule driver/tools/swaprule.c && /tmp/swaprule */
#include <stdio.h>
#include "../src/swap_rule.h"

static int bad;

static void want(int req, const char *env, int hz, int exp, const char *what)
{
    int got = pnd_swap_rule(req, env, hz);
    if (got != exp)
        printf("FAIL %s: the program's %d, PND_VSYNC %s, PND_HZ %d: %d, expected %d\n", what, req, env ? env : "unset", hz,
               got, exp), bad++;
}

int main(void)
{
    /* no rate: the program's interval, or PND_VSYNC's over it */
    want(0, NULL, 0, 0, "nothing asked");
    want(1, NULL, 0, 1, "the program's own");
    want(2, NULL, 0, 2, "the program's own, two refreshes");
    want(1, "0", 0, 0, "Vertical sync Off over the program's");
    want(0, "1", 0, 1, "Vertical sync On over the program's");
    want(0, "2", 0, 2, "PND_VSYNC=2");
    /* a rate: one refresh a frame from 45 on, two under it, whatever the program asked */
    for (int hz = 25; hz <= 100; hz += 5) {
        int n = hz < 45 ? 2 : 1;
        want(0, NULL, hz, n, "a rate, the program asks for no sync (Game's choice)");
        want(1, NULL, hz, n, "a rate, the program asks for sync");
        want(3, NULL, hz, n, "a rate, the program asks for three refreshes");
        want(0, "1", hz, n, "a rate, Vertical sync On");
        want(1, "1", hz, n, "a rate, Vertical sync On, the program too");
        want(0, "2", hz, n, "a rate, PND_VSYNC=2");
        /* the vertical sync turned off by name: no waiting, at any rate */
        want(0, "0", hz, 0, "a rate, Vertical sync Off");
        want(1, "0", hz, 0, "a rate, Vertical sync Off, the program asks for sync");
    }
    want(0, NULL, 44, 2, "44: two refreshes");
    want(0, NULL, 45, 1, "45: one");
    printf(bad ? "%d FAILED\n" : "swaprule: all passed\n", bad);
    return bad != 0;
}
