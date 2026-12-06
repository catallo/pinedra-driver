/* sdl12_mixer_test.c - A program written for SDL 1.2 and SDL_mixer 1.2 on the ports' runtime
 * (ports/runtime/build.sh: sdl12-compat on the runtime's SDL2, SDL_mixer's SDL-1.2 branch): opens
 * the sound, plays a tone from a WAV made in memory, then a few notes from a MIDI file it writes
 * (SDL_mixer's Timidity; TIMIDITY_CFG names the instruments' list, /media/fat/pinedra/timidity/
 * timidity.cfg), then each file named (Ogg Vorbis, MIDI, WAV) for three seconds. For every one it
 * prints the loudest sample of what went to the sound device (SDL_mixer's hook after its mixing):
 * what is 0 was not heard.
 *
 *     sdl12_mixer_test [FILE ...]        status 1 when the tone or the notes gave nothing
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <SDL.h>
#include <SDL_mixer.h>

static volatile int peak;
static volatile long mixed;

static void after_mix(void *udata, Uint8 *stream, int len)
{
    const Sint16 *s = (const Sint16 *)stream;
    int p = peak;
    (void)udata;
    for (int i = 0; i < len / 2; i++) {
        int v = s[i] < 0 ? -s[i] : s[i];
        if (v > p)
            p = v;
    }
    peak = p;
    mixed += len / 4;
}

static void put32(Uint8 *p, Uint32 v) { p[0] = (Uint8)v, p[1] = (Uint8)(v >> 8), p[2] = (Uint8)(v >> 16), p[3] = (Uint8)(v >> 24); }
static void put16(Uint8 *p, Uint16 v) { p[0] = (Uint8)v, p[1] = (Uint8)(v >> 8); }

/* half a second of 440 Hz, 16 bits mono at 22,050 Hz, as a WAV file in memory */
static Mix_Chunk *tone(void)
{
    enum { RATE = 22050, N = RATE / 2 };
    static Uint8 wav[44 + 2 * N];
    memcpy(wav, "RIFF", 4), put32(wav + 4, 36 + 2 * N), memcpy(wav + 8, "WAVEfmt ", 8);
    put32(wav + 16, 16), put16(wav + 20, 1), put16(wav + 22, 1), put32(wav + 24, RATE), put32(wav + 28, 2 * RATE);
    put16(wav + 32, 2), put16(wav + 34, 16), memcpy(wav + 36, "data", 4), put32(wav + 40, 2 * N);
    for (int i = 0; i < N; i++)
        put16(wav + 44 + 2 * i, (Uint16)(Sint16)(12000.0 * sin(2.0 * M_PI * 440.0 * i / RATE)));
    return Mix_LoadWAV_RW(SDL_RWFromConstMem(wav, sizeof wav), 1);
}

/* four notes on the piano: a format 0 MIDI file */
static int write_midi(const char *path)
{
    static const Uint8 mid[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
        'M', 'T', 'r', 'k', 0, 0, 0, 46,
        0, 0xFF, 0x51, 3, 0x07, 0xA1, 0x20,             /* 120 quarter notes a minute */
        0, 0xC0, 0,                                     /* instrument 0 */
        0, 0x90, 60, 100, 96, 0x80, 60, 0,
        0, 0x90, 64, 100, 96, 0x80, 64, 0,
        0, 0x90, 67, 100, 96, 0x80, 67, 0,
        0, 0x90, 72, 100, 96, 0x80, 72, 0,
        0, 0xFF, 0x2F, 0,
    };
    FILE *f = fopen(path, "wb");
    if (!f)
        return 0;
    size_t n = fwrite(mid, 1, sizeof mid, f);
    fclose(f);
    return n == sizeof mid;
}

/* what was mixed in ms milliseconds: the loudest sample */
static int listen(int ms)
{
    peak = 0;
    SDL_Delay((Uint32)ms);
    return peak;
}

static int music(const char *path, int ms)
{
    Mix_Music *m = Mix_LoadMUS(path);
    if (!m) {
        printf("%s: not loaded: %s\n", path, Mix_GetError());
        return -1;
    }
    if (Mix_PlayMusic(m, 0) < 0) {
        printf("%s: not played: %s\n", path, Mix_GetError());
        Mix_FreeMusic(m);
        return -1;
    }
    int p = listen(ms);
    Mix_HaltMusic();
    Mix_FreeMusic(m);
    printf("%s: loudest sample %d of 32767\n", path, p);
    return p;
}

int main(int argc, char **argv)
{
    const SDL_version *v = SDL_Linked_Version(), *mv = Mix_Linked_Version();
    int rate, channels, bad = 0;
    Uint16 format;
    if (SDL_Init(SDL_INIT_AUDIO) < 0) {
        printf("SDL_Init: %s\n", SDL_GetError());
        return 2;
    }
    if (Mix_OpenAudio(44100, AUDIO_S16SYS, 2, 1024) < 0 || !Mix_QuerySpec(&rate, &format, &channels)) {
        printf("Mix_OpenAudio: %s\n", Mix_GetError());
        return 2;
    }
    char name[64] = "?";
    SDL_AudioDriverName(name, sizeof name);
    printf("SDL %d.%d.%d, SDL_mixer %d.%d.%d; the sound: %d Hz, %d channels, format 0x%04x, driver %s\n", v->major, v->minor,
           v->patch, mv->major, mv->minor, mv->patch, rate, channels, format, name);
    if (format != AUDIO_S16SYS || channels != 2) {
        printf("not 16 bits in stereo: the samples cannot be looked at\n");
        return 2;
    }
    Mix_SetPostMix(after_mix, NULL);

    Mix_Chunk *t = tone();
    int p = -1;
    if (t && Mix_PlayChannel(-1, t, 0) >= 0)
        p = listen(700);
    printf("a tone from a WAV: loudest sample %d of 32767 (%ld frames mixed)%s%s\n", p, (long)mixed, t ? "" : ": not loaded: ",
           t ? "" : Mix_GetError());
    bad |= p < 6000;

    const char *cfg = getenv("TIMIDITY_CFG");
    printf("TIMIDITY_CFG: %s\n", cfg ? cfg : "(not set)");
    if (write_midi("/tmp/sdl12_mixer_test.mid")) {
        bad |= music("/tmp/sdl12_mixer_test.mid", 2500) < 500;
        remove("/tmp/sdl12_mixer_test.mid");
    } else {
        printf("the MIDI file could not be written\n");
        bad = 1;
    }
    for (int i = 1; i < argc; i++)
        music(argv[i], 3000);
    Mix_CloseAudio();
    SDL_Quit();
    printf("%s\n", bad ? "FAILED: the tone or the notes gave nothing" : "ok");
    return bad;
}
