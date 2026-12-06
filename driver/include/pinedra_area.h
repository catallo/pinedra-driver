/* pinedra_area.h - A CRT's visible area (Pinedra Collection's setting, PND_SAFE), shared by the driver
 * (src/gl_state.c) and Pinedra Collection. It applies to 640 x 480 only: the size the analog output
 * shows 1:1, where a CRT's overscan hides the edges; any other size is for HDMI and VGA monitors,
 * which show the whole picture (on a CRT it is scaled down anyway, doc/CORE.md §7). A program
 * whose window is 640 x 480 reduced to the percentage each way (its start script passes it,
 * ports/launcher/settings.sh) is drawn unscaled in the middle of a 640 x 480 framebuffer, black
 * around it; a 640 x 480 window is drawn reduced in its middle (driver/README.md, "A CRT's visible
 * area"). No reduced size from 50 to 99 percent is a screen size (the largest, 640 x 480 at 99,
 * is 634 x 474; at 50, 320 x 240), and no two percentages give the same size. */
#ifndef PINEDRA_AREA_H
#define PINEDRA_AREA_H

#define PND_AREA_W 640
#define PND_AREA_H 480

/* whether percent sets an area (50 to 99; 0 and 100: the whole screen) */
static inline int pnd_area_on(int percent) { return percent >= 50 && percent <= 99; }

/* a length at percent, rounded, even; the length itself without an area */
static inline int pnd_area_len(int x, int percent)
{
    return pnd_area_on(percent) ? ((x * percent + 50) / 100) & ~1 : x;
}

/* whether w x h is 640 x 480 reduced by the area */
static inline int pnd_area_reduced(int w, int h, int percent)
{
    return pnd_area_on(percent) && w == pnd_area_len(PND_AREA_W, percent) && h == pnd_area_len(PND_AREA_H, percent);
}

/* the percentage (50 to 99) whose reduced size w x h is, 0 for none */
static inline int pnd_area_percent(int w, int h)
{
    for (int p = 50; p <= 99; p++)
        if (pnd_area_reduced(w, h, p))
            return p;
    return 0;
}

/* the window for a screen of w x h: 640 x 480 reduced by the area, any other size itself */
static inline void pnd_area_window(int *w, int *h, int percent)
{
    if (*w == PND_AREA_W && *h == PND_AREA_H)
        *w = pnd_area_len(*w, percent), *h = pnd_area_len(*h, percent);
}

#endif
