/* sdl_audio_test.c - Does SDL's audio open on the MiSTer, and with what? Plays a 440 Hz tone for
 * SECONDS seconds at RATE Hz through SDL's default device, 16-bit or (u8) unsigned 8-bit samples.
 * Runs on the MiSTer:
 *
 *     LD_LIBRARY_PATH=/media/fat/pinedra/lib sdl_audio_test [RATE [SECONDS [u8]]] */
#include <SDL2/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static double phase;
static int u8;

static void fill(void *user, Uint8 *stream, int len)
{
    const SDL_AudioSpec *s = user;
    Sint16 *out = (Sint16 *)stream;
    for (int i = 0; i < len / (u8 ? 2 : 4); i++) {
        double v = sin(phase);
        if (u8)
            stream[2 * i] = stream[2 * i + 1] = (Uint8)(128 + 12 * v);
        else
            out[2 * i] = out[2 * i + 1] = (Sint16)(3000 * v);
        phase += 2 * M_PI * 440 / s->freq;
    }
}

int main(int argc, char **argv)
{
    int rate = argc > 1 ? atoi(argv[1]) : 22050, secs = argc > 2 ? atoi(argv[2]) : 2;
    u8 = argc > 3 && !strcmp(argv[3], "u8");
    if (SDL_Init(SDL_INIT_AUDIO)) {
        printf("SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    printf("audio driver %s, devices:", SDL_GetCurrentAudioDriver());
    for (int i = 0; i < SDL_GetNumAudioDevices(0); i++)
        printf(" [%s]", SDL_GetAudioDeviceName(i, 0));
    printf("\n");
    static SDL_AudioSpec want, have;
    want.freq = rate;
    want.format = u8 ? AUDIO_U8 : AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = fill;
    want.userdata = &have;
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!dev) {
        printf("SDL_OpenAudioDevice: %s\n", SDL_GetError());
        return 1;
    }
    printf("open: %d Hz, %d channels, %d samples\n", have.freq, have.channels, have.samples);
    SDL_PauseAudioDevice(dev, 0);
    SDL_Delay(1000u * secs);
    SDL_CloseAudioDevice(dev);
    SDL_Quit();
    return 0;
}
