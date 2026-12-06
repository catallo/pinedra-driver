/* blank.c - A black window of a given size for some seconds, through the ports' runtime (SDL2 and
 * the Pinedra driver). MiSTer's main shows the picture's new size (video_info) when it changes, so a
 * recording can start with that notice for the game's own size: first this window at another size,
 * then the game (tools/record_start.sh). Runs on the MiSTer, a Pinedra core loaded:
 *
 *     LD_LIBRARY_PATH=/media/fat/pinedra/lib PND_SPLASH=0 PND_MODE=1920x1080 blank [WxH [SECONDS]] */
#include <GL/gl.h>
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    int w = 800, h = 600;
    double secs = 5;
    if (argc > 1 && sscanf(argv[1], "%dx%d", &w, &h) != 2) {
        fprintf(stderr, "usage: blank [WxH [SECONDS]]\n");
        return 2;
    }
    if (argc > 2)
        secs = atof(argv[2]);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window *win = SDL_CreateWindow("blank", 0, 0, w, h, SDL_WINDOW_OPENGL);
    if (!win || !SDL_GL_CreateContext(win)) {
        fprintf(stderr, "a %dx%d window: %s\n", w, h, SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_GL_SetSwapInterval(1);
    Uint32 t0 = SDL_GetTicks();
    while (SDL_GetTicks() - t0 < (Uint32)(secs * 1000)) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev))
            ;
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        SDL_GL_SwapWindow(win);
    }
    SDL_Quit();
    return 0;
}
