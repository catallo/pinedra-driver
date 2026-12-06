/* swap_rule.h - how many of the screen's refreshes a swap waits for (glue.c, pnd_gl_swap_interval;
 * the host check tools/swaprule.c).
 *
 *   req   the interval the program asked for (SDL_GL_SetSwapInterval; 0: none)
 *   env   PND_VSYNC's value, NULL without one: it goes over the program's (Pinedra Collection's
 *         Vertical sync, "Off" 0 and "On" 1; "Game's choice" sets none)
 *   hz    a fixed frame rate, PND_HZ (25 to 100; 0: none): the screen runs at that rate, at twice
 *         the rate under 45, and a swap waits for one of its refreshes, two under 45, so that every
 *         frame is shown for the same time. That goes over both of the above, with one exception
 *         since 0.5.16, so that both settings work together (the vertical sync off on a screen at
 *         80 frames a second, say): PND_VSYNC=0. The vertical sync turned
 *         off by name stays off: the screen runs at the rate and the program does not wait for it.
 *         A program's own interval of 0 does not count as that: many ask for none by themselves,
 *         and a rate is chosen for its even frames. */
#ifndef PND_SWAP_RULE_H
#define PND_SWAP_RULE_H
#include <stdlib.h>

static inline int pnd_swap_rule(int req, const char *env, int hz)
{
    int interval = env ? atoi(env) : req;
    if (hz && !(env && atoi(env) == 0))
        interval = hz < 45 ? 2 : 1;
    return interval;
}

#endif
