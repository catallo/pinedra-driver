/* cube.c - The SDK's first example: SDL2 and OpenGL 1.x on Pinedra, as on a PC.
 *
 * A lit, textured cube that turns; the d-pad or the arrows turn it faster or slower, A or Enter
 * switches the lighting, Start or Escape quits (status 0: the launcher shows MiSTer's menu
 * again). Built with the SDK's toolchain (make dist: a standalone port), started by the launcher
 * when its shortcut loads the core under the name "SDK Cube" (docs/01-quick-start.md).
 */
#include <SDL2/SDL.h>
#include <GL/gl.h>
#include <math.h>
#include <stdio.h>

static GLuint checker_texture(void)
{
    static unsigned char px[64 * 64 * 4];
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            unsigned char *p = px + (y * 64 + x) * 4;
            int on = ((x >> 3) ^ (y >> 3)) & 1;
            p[0] = on ? 0xFE : 0x20;    /* Pinedra's yellow, and near black */
            p[1] = on ? 0xF1 : 0x20;
            p[2] = on ? 0x00 : 0x20;
            p[3] = 0xFF;
        }
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    return t;
}

/* one face: its normal, then four corners with their texture coordinates */
static void face(float nx, float ny, float nz, const float v[4][3])
{
    static const float uv[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    glNormal3f(nx, ny, nz);
    for (int i = 0; i < 4; i++) {
        glTexCoord2fv(uv[i]);
        glVertex3fv(v[i]);
    }
}

static void cube(void)
{
    static const float f[6][4][3] = {
        { { -1, -1, 1 }, { 1, -1, 1 }, { 1, 1, 1 }, { -1, 1, 1 } },
        { { 1, -1, -1 }, { -1, -1, -1 }, { -1, 1, -1 }, { 1, 1, -1 } },
        { { 1, -1, 1 }, { 1, -1, -1 }, { 1, 1, -1 }, { 1, 1, 1 } },
        { { -1, -1, -1 }, { -1, -1, 1 }, { -1, 1, 1 }, { -1, 1, -1 } },
        { { -1, 1, 1 }, { 1, 1, 1 }, { 1, 1, -1 }, { -1, 1, -1 } },
        { { -1, -1, -1 }, { 1, -1, -1 }, { 1, -1, 1 }, { -1, -1, 1 } },
    };
    static const float n[6][3] = { { 0, 0, 1 }, { 0, 0, -1 }, { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 } };
    glBegin(GL_QUADS);
    for (int i = 0; i < 6; i++)
        face(n[i][0], n[i][1], n[i][2], f[i]);
    glEnd();
}

int main(int argc, char **argv)
{
    (void)argc, (void)argv;
    int w = 640, h = 480;               /* 640 x 480: every screen shows it, a 15 kHz CRT too */
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "cube: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window *win = SDL_CreateWindow("SDK Cube", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, w, h,
                                       SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN);
    SDL_GLContext ctx = win ? SDL_GL_CreateContext(win) : NULL;
    if (!ctx) {
        fprintf(stderr, "cube: %s (is the Pinedra core loaded?)\n", SDL_GetError());
        return 1;
    }
    SDL_GL_SetSwapInterval(1);          /* one frame a refresh */
    printf("cube: %s, %s\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
    SDL_GameController *pad = SDL_NumJoysticks() > 0 ? SDL_GameControllerOpen(0) : NULL;

    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-0.5 * w / h, 0.5 * w / h, -0.5, 0.5, 1, 20);
    glMatrixMode(GL_MODELVIEW);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_TEXTURE_2D);
    checker_texture();
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    const float light[4] = { 0.4f, 0.8f, 1.0f, 0 };
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    int lit = 1;
    float angle = 0, speed = 40;        /* degrees a second */
    Uint32 t0 = SDL_GetTicks();
    for (int run = 1; run;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            int k = e.type == SDL_KEYDOWN ? e.key.keysym.sym : 0, b = e.type == SDL_CONTROLLERBUTTONDOWN ? e.cbutton.button : -1;
            if (e.type == SDL_QUIT || k == SDLK_ESCAPE || b == SDL_CONTROLLER_BUTTON_START)
                run = 0;                /* SDL_QUIT: also when the player loads another core */
            else if (k == SDLK_RETURN || b == SDL_CONTROLLER_BUTTON_A)
                lit = !lit;
            else if (k == SDLK_RIGHT || k == SDLK_UP || b == SDL_CONTROLLER_BUTTON_DPAD_RIGHT || b == SDL_CONTROLLER_BUTTON_DPAD_UP)
                speed *= 1.5f;
            else if (k == SDLK_LEFT || k == SDLK_DOWN || b == SDL_CONTROLLER_BUTTON_DPAD_LEFT || b == SDL_CONTROLLER_BUTTON_DPAD_DOWN)
                speed /= 1.5f;
        }
        Uint32 t = SDL_GetTicks();
        angle = fmodf(angle + speed * (t - t0) / 1000.0f, 360);
        t0 = t;
        glClearColor(0.05f, 0.05f, 0.08f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glLoadIdentity();
        glLightfv(GL_LIGHT0, GL_POSITION, light);
        if (lit)
            glEnable(GL_LIGHTING);
        else
            glDisable(GL_LIGHTING);
        glTranslatef(0, 0, -5);
        glRotatef(angle, 0.3f, 1, 0.1f);
        glRotatef(angle * 0.7f, 1, 0, 0);
        glColor3f(1, 1, 1);
        cube();
        SDL_GL_SwapWindow(win);
    }
    if (pad)
        SDL_GameControllerClose(pad);
    SDL_GL_DeleteContext(ctx);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
