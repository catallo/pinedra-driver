/* sdl_input_test.c - What input an SDL program on the MiSTer gets: opens a window (no GL) and
 * prints the keyboard, text, mouse and game controller events of SECONDS seconds. With the
 * ports' SDL2 (ports/runtime) and the Pinedra core loaded, SDL's "pinedra" driver reads them
 * from the core. Runs on the MiSTer:
 *
 *     LD_LIBRARY_PATH=/media/fat/pinedra/lib sdl_input_test [SECONDS] */
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 5;
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER)) {
        printf("SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_DisplayMode m;
    SDL_GetDesktopDisplayMode(0, &m);
    printf("video driver %s, desktop %dx%d, joysticks %d\n", SDL_GetCurrentVideoDriver(), m.w, m.h,
           SDL_NumJoysticks());
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        printf("  joystick %d: %s%s\n", i, SDL_JoystickNameForIndex(i),
               SDL_IsGameController(i) ? " (game controller)" : "");
    /* every game controller is opened as SDL adds it (the ones there at the start come as added too;
     * core 1.6.0's second pad comes when it first sends anything), and its events name it */
    SDL_Window *w = SDL_CreateWindow("test", 0, 0, m.w, m.h, 0);
    printf("window %s\n", w ? "ok" : SDL_GetError());
    fflush(stdout);
    Uint32 end = SDL_GetTicks() + 1000u * secs;
    while (SDL_GetTicks() < end) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_KEYDOWN:
            case SDL_KEYUP:
                printf("key %s %s\n", ev.type == SDL_KEYDOWN ? "down" : "up", SDL_GetScancodeName(ev.key.keysym.scancode));
                break;
            case SDL_TEXTINPUT:
                printf("text \"%s\"\n", ev.text.text);
                break;
            case SDL_MOUSEMOTION:
                printf("mouse %d %d\n", ev.motion.xrel, ev.motion.yrel);
                break;
            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP:
                printf("mouse button %d %s\n", ev.button.button, ev.type == SDL_MOUSEBUTTONDOWN ? "down" : "up");
                break;
            case SDL_MOUSEWHEEL:
                printf("wheel %d\n", ev.wheel.y);
                break;
            case SDL_CONTROLLERDEVICEADDED:
                if (SDL_GameControllerOpen(ev.cdevice.which))
                    printf("pad added: device %d, %s\n", ev.cdevice.which, SDL_GameControllerNameForIndex(ev.cdevice.which));
                break;
            case SDL_CONTROLLERBUTTONDOWN:
            case SDL_CONTROLLERBUTTONUP:
                printf("pad %d %s %s\n", ev.cbutton.which, SDL_GameControllerGetStringForButton(ev.cbutton.button),
                       ev.type == SDL_CONTROLLERBUTTONDOWN ? "down" : "up");
                break;
            case SDL_CONTROLLERAXISMOTION:
                printf("pad %d %s %d\n", ev.caxis.which, SDL_GameControllerGetStringForAxis(ev.caxis.axis), ev.caxis.value);
                break;
            default:
                break;
            }
            fflush(stdout);
        }
        SDL_Delay(10);
    }
    SDL_Quit();
    return 0;
}
