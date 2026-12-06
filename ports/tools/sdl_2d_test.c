/* sdl_2d_test.c - SDL2's 2D API on the MiSTer: what SDL_CreateRenderer gives a program that issues
 * no OpenGL call itself, and how fast it is. With the ports' SDL2 (ports/runtime) and the Pinedra
 * core loaded, SDL's "opengl" renderer draws through the Pinedra driver. Runs on the MiSTer:
 *
 *     LD_LIBRARY_PATH=/media/fat/pinedra/lib sdl_2d_test MODE [WxH] [SECONDS] [N]
 *
 * MODE:
 *   sprites   N sprites (200) of 64 x 64 from one texture, alpha blended, every fourth turned and
 *             scaled (SDL_RenderCopyEx), over a cleared screen: what a sprite or tile game does
 *   stream    a 320 x 240 texture written anew every frame (SDL_UpdateTexture) and drawn over the
 *             whole window: what an emulator, a video player or a software-rendered game does
 *   surface   no renderer: the window's surface filled by the program and shown with
 *             SDL_UpdateWindowSurface (SDL 1.2's way)
 *
 * Prints the renderer SDL chose, then the frames a second, each second and over the run, and for
 * stream and surface the time a frame spends handing its pixels over. No vertical sync. */
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static double now_s(void) { return (double)SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency(); }

static void info(SDL_Renderer *r)
{
    SDL_RendererInfo ri;
    if (SDL_GetRendererInfo(r, &ri)) {
        printf("no renderer info: %s\n", SDL_GetError());
        return;
    }
    printf("renderer \"%s\":%s%s%s%s, textures up to %d x %d, %u formats\n", ri.name,
           ri.flags & SDL_RENDERER_ACCELERATED ? " accelerated" : "", ri.flags & SDL_RENDERER_SOFTWARE ? " software" : "",
           ri.flags & SDL_RENDERER_PRESENTVSYNC ? " vsync" : "",
           ri.flags & SDL_RENDERER_TARGETTEXTURE ? " render-targets" : " (no render targets)", ri.max_texture_width,
           ri.max_texture_height, (unsigned)ri.num_texture_formats);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "sprites";
    int w = 640, h = 480, secs = 10, n = 200;
    if (argc > 2)
        sscanf(argv[2], "%dx%d", &w, &h);
    if (argc > 3)
        secs = atoi(argv[3]);
    if (argc > 4)
        n = atoi(argv[4]);
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        printf("SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    printf("video driver %s, mode %s, %d x %d, %d s\n", SDL_GetCurrentVideoDriver(), mode, w, h, secs);
    SDL_Window *win = SDL_CreateWindow("sdl_2d_test", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h, 0);
    if (!win) {
        printf("no window: %s\n", SDL_GetError());
        return 1;
    }
    int surface = !strcmp(mode, "surface"), stream = !strcmp(mode, "stream");
    SDL_Renderer *r = NULL;
    SDL_Texture *tex = NULL;
    SDL_Surface *ws = NULL;
    uint32_t *px = NULL;
    int tw = stream ? 320 : 64, th = stream ? 240 : 64;
    if (surface) {
        ws = SDL_GetWindowSurface(win);
        if (!ws) {
            printf("no window surface: %s\n", SDL_GetError());
            return 1;
        }
        printf("window surface %d x %d, %s\n", ws->w, ws->h, SDL_GetPixelFormatName(ws->format->format));
        SDL_Renderer *behind = SDL_GetRenderer(win);        /* the one SDL shows the surface through */
        if (behind)
            info(behind);
        else
            printf("no renderer behind the surface\n");
    } else {
        r = SDL_CreateRenderer(win, -1, 0);
        if (!r) {
            printf("no renderer: %s\n", SDL_GetError());
            return 1;
        }
        info(r);
        tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, stream ? SDL_TEXTUREACCESS_STREAMING : SDL_TEXTUREACCESS_STATIC,
                                tw, th);
        if (!tex) {
            printf("no texture: %s\n", SDL_GetError());
            return 1;
        }
        px = malloc((size_t)tw * th * 4);
        /* the sprite: a disc with a soft edge, a checker inside */
        for (int y = 0; y < th; y++)
            for (int x = 0; x < tw; x++) {
                int dx = x - tw / 2, dy = y - th / 2, d = dx * dx + dy * dy, rr = (tw / 2 - 2) * (tw / 2 - 2);
                unsigned a = d >= rr ? 0 : d > rr * 3 / 4 ? (unsigned)(255 * (rr - d) / (rr / 4)) : 255;
                unsigned c = ((x >> 3) ^ (y >> 3)) & 1 ? 0xFEF100 : 0xFFFFFF;
                px[y * tw + x] = a << 24 | c;
            }
        SDL_UpdateTexture(tex, NULL, px, tw * 4);
        SDL_SetTextureBlendMode(tex, stream ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
    }
    double t0 = now_s(), t_last = t0, hand = 0;
    int frames = 0, f_last = 0;
    for (;;) {
        SDL_Event e;
        while (SDL_PollEvent(&e))
            if (e.type == SDL_QUIT)
                secs = 0;
        double t = now_s();
        if (t - t0 >= secs)
            break;
        if (surface) {
            SDL_LockSurface(ws);
            int bar = (int)((t - t0) * 120) % ws->w;
            for (int y = 0; y < ws->h; y++) {
                uint32_t *row = (uint32_t *)((uint8_t *)ws->pixels + y * ws->pitch);
                uint32_t c = (uint32_t)(y * 255 / ws->h) << 8 | 0xFF000020;
                for (int x = 0; x < ws->w; x++)
                    row[x] = x >= bar && x < bar + 24 ? 0xFFFEF100 : c;
            }
            SDL_UnlockSurface(ws);
            double a = now_s();
            SDL_UpdateWindowSurface(win);
            hand += now_s() - a;
        } else if (stream) {
            unsigned k = (unsigned)frames;
            for (int y = 0; y < th; y++)
                for (int x = 0; x < tw; x++)
                    px[y * tw + x] = 0xFF000000 | (((unsigned)x + k) ^ ((unsigned)y + k / 2)) * 0x010203u;
            double a = now_s();
            SDL_UpdateTexture(tex, NULL, px, tw * 4);
            hand += now_s() - a;
            SDL_RenderCopy(r, tex, NULL, NULL);
            SDL_RenderPresent(r);
        } else {
            SDL_SetRenderDrawColor(r, 8, 8, 16, 255);
            SDL_RenderClear(r);
            for (int i = 0; i < n; i++) {
                double ph = (t - t0) * (0.4 + (i % 7) * 0.07) + i * 0.37;
                SDL_Rect d = { (int)((w - 64) * (0.5 + 0.5 * SDL_sin(ph))), (int)((h - 64) * (0.5 + 0.5 * SDL_cos(ph * 1.3 + i))),
                               64, 64 };
                SDL_SetTextureAlphaMod(tex, (Uint8)(128 + i % 128));
                if (i % 4 == 0) {
                    d.w = d.h = 96;
                    SDL_RenderCopyEx(r, tex, NULL, &d, ph * 40, NULL, SDL_FLIP_NONE);
                } else {
                    SDL_RenderCopy(r, tex, NULL, &d);
                }
            }
            SDL_RenderPresent(r);
        }
        frames++;
        if (t - t_last >= 1) {
            printf("  %.1f fps\n", (frames - f_last) / (t - t_last));
            fflush(stdout);
            t_last = t, f_last = frames;
        }
    }
    double el = now_s() - t0;
    printf("%s %dx%d: %d frames in %.1f s, %.1f fps, %.2f ms a frame", mode, w, h, frames, el, frames / el,
           frames ? 1e3 * el / frames : 0);
    if (surface || stream)
        printf(", %.2f ms of it handing the pixels over", frames ? 1e3 * hand / frames : 0);
    if (!surface && !stream)
        printf(", %d sprites", n);
    printf("\n");
    SDL_Quit();
    return 0;
}
