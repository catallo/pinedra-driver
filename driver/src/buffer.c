/* buffer.c - Buffer objects (OpenGL 1.5, GL_ARB_vertex_buffer_object), on the program's side.
 *
 * A buffer object is memory the program hands its vertices or indices to, and then names in
 * place of a pointer. The Pinedra core has no vertex memory of its own: every draw's vertices are
 * transformed on the ARM and go to the core as triangles. So a buffer's data store is plain
 * memory here, and the arrays and draws that read from one (entry.c, "buffer objects under the
 * arrays") hand the driver the store's bytes as they hand it a program's own. Nothing of this
 * reaches the driver's thread or the core: a program that draws from buffer objects makes the
 * packets of one that draws the same data from its own arrays.
 *
 * What a program gains is what it does itself with them (Quake's world in a few large indexed
 * draws instead of a glBegin for each surface); what it would gain on a card with vertex memory,
 * the upload done once, it does not: each draw copies the vertices it spans.
 *
 * The driver names the extension unless PND_VBO=0 (gl_query.c): a program that knows buffer
 * objects takes another path through its own renderer once it reads the name, and the switch
 * keeps a game on the path it was tested with. The functions are in the library either way.
 *
 * No error is recorded (the driver's glGetError is always GL_NO_ERROR): a call the specification
 * refuses does nothing. A mapped buffer may be drawn from and written; glMapBuffer hands out the
 * store itself. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gl_int.h"
#include "thread.h"

typedef struct buffer {
    struct buffer *next;
    GLuint id;
    int made;                           /* bound once: a buffer object (glGenBuffers only reserves the name) */
    uint8_t *data;
    size_t size;
    GLenum usage, access;
    int mapped;
} buffer;

#define BUCKETS 256
static buffer *bucket[BUCKETS];
static GLuint bound[2];                 /* GL_ARRAY_BUFFER, GL_ELEMENT_ARRAY_BUFFER */
static GLuint next_name = 1;

static buffer *find(GLuint id, int create)
{
    buffer *b;
    for (b = bucket[id % BUCKETS]; b; b = b->next)
        if (b->id == id)
            return b;
    if (!create || !id || !(b = calloc(1, sizeof *b)))
        return NULL;
    b->id = id, b->usage = GL_STATIC_DRAW, b->access = GL_READ_WRITE;
    b->next = bucket[id % BUCKETS], bucket[id % BUCKETS] = b;
    return b;
}

static int slot(GLenum target)
{
    return target == GL_ARRAY_BUFFER ? 0 : target == GL_ELEMENT_ARRAY_BUFFER ? 1 : -1;
}

static buffer *at(GLenum target)
{
    int s = slot(target);
    return s < 0 || !bound[s] ? NULL : find(bound[s], 0);
}

GLuint buffer_bound(GLenum target)
{
    int s = slot(target);
    return s < 0 ? 0 : bound[s];
}

/* glPopClientAttrib's: a name deleted since stays unbound */
void buffer_bind(GLenum target, GLuint id)
{
    int s = slot(target);
    if (s >= 0)
        bound[s] = id && find(id, 0) ? id : 0;
}

const uint8_t *buffer_store(GLuint id, size_t *size)
{
    const buffer *b = find(id, 0);
    *size = b && b->data ? b->size : 0;
    return b ? b->data : NULL;
}

int buffer_query(GLenum pname, double *v)
{
    if (pname != GL_ARRAY_BUFFER_BINDING && pname != GL_ELEMENT_ARRAY_BUFFER_BINDING)
        return 0;
    v[0] = bound[pname == GL_ELEMENT_ARRAY_BUFFER_BINDING];
    return 1;
}

void glGenBuffers(GLsizei n, GLuint *ids)
{
    for (GLsizei i = 0; ids && i < n; i++) {
        while (!next_name || find(next_name, 0))
            next_name++;
        ids[i] = next_name;
        find(next_name++, 1);
    }
}

void glDeleteBuffers(GLsizei n, const GLuint *ids)
{
    for (GLsizei i = 0; ids && i < n; i++) {
        buffer **pp = &bucket[ids[i] % BUCKETS];
        while (*pp && (*pp)->id != ids[i])
            pp = &(*pp)->next;
        buffer *b = *pp;
        if (!b)
            continue;
        *pp = b->next;
        for (int s = 0; s < 2; s++)
            if (bound[s] == b->id)
                bound[s] = 0;
        entry_buffer_gone(b->id);
        free(b->data);
        free(b);
    }
}

void glBindBuffer(GLenum target, GLuint id)
{
    int s = slot(target);
    if (s < 0)
        return;
    if (id) {
        buffer *b = find(id, 1);
        if (!b)
            return;
        if (!b->made) {
            static int told;
            if (!told++)
                fprintf(stderr, "pinedra: the program draws from buffer objects (PND_VBO=0: not offered)\n");
            b->made = 1;
        }
    }
    bound[s] = id;
}

GLboolean glIsBuffer(GLuint id)
{
    const buffer *b = find(id, 0);
    return b && b->made ? GL_TRUE : GL_FALSE;
}

/* A store of the same size is written in place: a program that asks for a new store of the size
 * it has every frame, to fill it again ("orphaning"), gets the one it had, whose contents the
 * specification leaves open. Draws made before have their vertices already (entry.c, record_draw,
 * copies them; without the driver thread they are drawn). */
void glBufferData(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage)
{
    size_t ext = entry_take_extent();
    buffer *b = at(target);
    if (!b || size < 0)
        return;
    size_t n = data ? (size_t)size : 0;
    if (ext != SIZE_MAX && n > ext)
        n = ext;
    if (!b->data || b->size != (size_t)size) {
        uint8_t *d = calloc(size ? (size_t)size : 1, 1);
        if (!d)
            return;                     /* GL_OUT_OF_MEMORY: the store stays what it was */
        free(b->data);
        b->data = d, b->size = (size_t)size;
    }
    if (n)
        memcpy(b->data, data, n);
    b->usage = usage, b->mapped = 0, b->access = GL_READ_WRITE;
}

void glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data)
{
    size_t ext = entry_take_extent();
    buffer *b = at(target);
    if (!b || !b->data || !data || offset < 0 || size <= 0 || (size_t)offset > b->size
        || (size_t)size > b->size - (size_t)offset)
        return;
    size_t n = (size_t)size;
    if (ext != SIZE_MAX && n > ext)
        n = ext;
    memcpy(b->data + offset, data, n);
}

void glGetBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, GLvoid *data)
{
    const buffer *b = at(target);
    if (!b || !b->data || !data || offset < 0 || size <= 0 || (size_t)offset > b->size
        || (size_t)size > b->size - (size_t)offset)
        return;
    memcpy(data, b->data + offset, (size_t)size);
}

GLvoid *glMapBuffer(GLenum target, GLenum access)
{
    buffer *b = at(target);
    if (!b || !b->data || b->mapped)
        return NULL;
    b->mapped = 1, b->access = access;
    return b->data;
}

GLboolean glUnmapBuffer(GLenum target)
{
    buffer *b = at(target);
    if (!b || !b->mapped)
        return GL_FALSE;
    b->mapped = 0, b->access = GL_READ_WRITE;
    return GL_TRUE;
}

void glGetBufferParameteriv(GLenum target, GLenum pname, GLint *params)
{
    const buffer *b = at(target);
    if (!b)
        return;
    switch (pname) {
    case GL_BUFFER_SIZE: params[0] = b->data ? (GLint)b->size : 0; break;
    case GL_BUFFER_USAGE: params[0] = (GLint)b->usage; break;
    case GL_BUFFER_ACCESS: params[0] = (GLint)b->access; break;
    case GL_BUFFER_MAPPED: params[0] = b->mapped; break;
    }
}

void glGetBufferPointerv(GLenum target, GLenum pname, GLvoid **params)
{
    const buffer *b = at(target);
    if (b && pname == GL_BUFFER_MAP_POINTER)
        params[0] = b->mapped ? b->data : NULL;
}

/* the extension's names */
void glGenBuffersARB(GLsizei n, GLuint *ids) { glGenBuffers(n, ids); }
void glDeleteBuffersARB(GLsizei n, const GLuint *ids) { glDeleteBuffers(n, ids); }
void glBindBufferARB(GLenum target, GLuint id) { glBindBuffer(target, id); }
GLboolean glIsBufferARB(GLuint id) { return glIsBuffer(id); }
void glBufferDataARB(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage) { glBufferData(target, size, data, usage); }
void glBufferSubDataARB(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data) { glBufferSubData(target, offset, size, data); }
void glGetBufferSubDataARB(GLenum target, GLintptr offset, GLsizeiptr size, GLvoid *data) { glGetBufferSubData(target, offset, size, data); }
GLvoid *glMapBufferARB(GLenum target, GLenum access) { return glMapBuffer(target, access); }
GLboolean glUnmapBufferARB(GLenum target) { return glUnmapBuffer(target); }
void glGetBufferParameterivARB(GLenum target, GLenum pname, GLint *params) { glGetBufferParameteriv(target, pname, params); }
void glGetBufferPointervARB(GLenum target, GLenum pname, GLvoid **params) { glGetBufferPointerv(target, pname, params); }
