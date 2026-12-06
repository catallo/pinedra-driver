/* enabletest.c - glIsEnabled from the game's side's shadow (shadow.c, 0.5.33) against the driver's
 * own answer: a fixed random order of glEnable and glDisable over every switch, the texture unit
 * changed, glPushAttrib with random groups and glPopAttrib, display lists holding switches,
 * texture units and attribute pushes, compiled alone and compiled and executed, called; after each
 * step glIsEnabled for every switch, and glGetIntegerv, glGetBooleanv or glGetFloatv of it.
 * Emulated, with the driver thread: run it with PND_SHADOW_CHECK=1, which asks the driver too and
 * prints "the shadow's gl...(...) differs" where they disagree (enabletest.sh counts those lines).
 * Prints the steps and questions asked. */
#include <stdio.h>
#include <stdlib.h>
#include "../include/pinedra_gl.h"
#include "../src/dev.h"
int pnd_thread_start(int core);
void pnd_thread_stop(void);

static unsigned seed = 4711;
static unsigned rnd(unsigned n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; }

static const GLenum caps[] = {
    GL_CULL_FACE, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_ALPHA_TEST, GL_BLEND, GL_SCISSOR_TEST, GL_FOG, GL_LIGHTING,
    GL_NORMALIZE, GL_RESCALE_NORMAL, GL_COLOR_MATERIAL, GL_COLOR_LOGIC_OP, GL_POLYGON_OFFSET_FILL,
    GL_SAMPLE_ALPHA_TO_COVERAGE, GL_SAMPLE_COVERAGE, GL_SHARED_TEXTURE_PALETTE_EXT, GL_LIGHT0, GL_LIGHT0 + 3,
    GL_LIGHT0 + 7, GL_CLIP_PLANE0, GL_CLIP_PLANE0 + 2, GL_CLIP_PLANE0 + 5, GL_TEXTURE_2D, GL_TEXTURE_1D,
    GL_TEXTURE_GEN_S, GL_TEXTURE_GEN_T, GL_TEXTURE_GEN_R, GL_TEXTURE_GEN_Q, GL_MULTISAMPLE,
};
#define NCAPS (sizeof caps / sizeof caps[0])

static const GLbitfield groups[] = {
    GL_CURRENT_BIT, GL_POINT_BIT, GL_LINE_BIT, GL_POLYGON_BIT, GL_LIGHTING_BIT, GL_FOG_BIT, GL_DEPTH_BUFFER_BIT,
    GL_STENCIL_BUFFER_BIT, GL_VIEWPORT_BIT, GL_TRANSFORM_BIT, GL_ENABLE_BIT, GL_COLOR_BUFFER_BIT,
    GL_TEXTURE_BIT, GL_SCISSOR_BIT, GL_LIST_BIT, GL_MULTISAMPLE_BIT,
};

static GLbitfield random_mask(void)
{
    if (rnd(5) == 0)
        return GL_ALL_ATTRIB_BITS;
    GLbitfield m = 0;
    for (unsigned i = 0, n = 1 + rnd(4); i < n; i++)
        m |= groups[rnd(sizeof groups / sizeof groups[0])];
    return m;
}

static void switch_some(int n)
{
    for (int i = 0; i < n; i++) {
        GLenum c = caps[rnd(NCAPS)];
        if (rnd(2))
            glEnable(c);
        else
            glDisable(c);
    }
}

int main(void)
{
    pnd_dev *dev = dev_open(1, 0);
    pnd_gl_config cfg = { 320, 240, 1, 1, 2, { 1.0, 1.0 }, NULL, NULL, 0, 1, 0, 0, 0, 0, 0 };
    pnd_gl_create(dev, &cfg);
    if (!pnd_thread_start(-1))
        return 2;
    long steps = 0, asked = 0;
    int depth = 0, lists = 0;
    GLuint base = glGenLists(32);
    for (int step = 0; step < 20000; step++) {
        unsigned k = rnd(100);
        if (k < 55)
            switch_some(1);
        else if (k < 63)
            glActiveTexture(GL_TEXTURE0 + rnd(2));
        else if (k < 72 && depth < 12) {
            glPushAttrib(random_mask());
            depth++;
        } else if (k < 81 && depth > 0) {
            glPopAttrib();
            depth--;
        } else if (k < 87) {
            GLuint id = base + rnd(32);
            glNewList(id, rnd(2) ? GL_COMPILE : GL_COMPILE_AND_EXECUTE);
            switch_some(1 + rnd(4));
            if (rnd(2))
                glActiveTexture(GL_TEXTURE0 + rnd(2)), switch_some(1 + rnd(2));
            if (rnd(2)) {                /* a push and its pop inside the list */
                glPushAttrib(random_mask());
                switch_some(1 + rnd(3));
                glPopAttrib();
            }
            glEndList();
            lists++;
        } else if (lists && k < 95)
            glCallList(base + rnd(32));
        else
            switch_some(3);
        steps++;
        for (unsigned i = 0; i < NCAPS; i++, asked++) {
            (void)glIsEnabled(caps[i]);
            GLint iv = -1;
            GLboolean bv = 2;
            GLfloat fv = -1;
            switch (step % 3) {             /* the same switch asked by glGet* (0.5.33) */
            case 0: glGetIntegerv(caps[i], &iv); break;
            case 1: glGetBooleanv(caps[i], &bv); break;
            default: glGetFloatv(caps[i], &fv); break;
            }
        }
        if (step % 500 == 499)
            pnd_gl_swap();
    }
    printf("enabletest: %ld steps, %ld questions\n", steps, asked);
    pnd_thread_stop();
    return 0;
}
