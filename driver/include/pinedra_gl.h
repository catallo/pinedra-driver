/* pinedra_gl.h - The OpenGL 1.x / ES 1.1 fixed-function subset of the Pinedra
 * driver (SPEC §4.1: the host side), and the calls that create its context.
 * Enumerant values are those of gl.h. */
#ifndef PINEDRA_GL_H
#define PINEDRA_GL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef void GLvoid;
typedef signed char GLbyte;
typedef short GLshort;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLubyte;
typedef unsigned short GLushort;
typedef unsigned int GLuint;
typedef float GLfloat;
typedef float GLclampf;
typedef double GLdouble;
typedef double GLclampd;

/* ---- context ---- */
typedef struct pnd_dev pnd_dev;

typedef struct {
    int width, height;          /* framebuffer */
    int msaa;                   /* multisampling: the core's samples a pixel (two from identity level 13, four before) */
    int discard_on_swap;        /* FRAME_END with DISCARD (SPEC §4.3, D18) */
    int framebuffers;           /* 1: draw into PND_FB0 always; 2 to 4: PND_FB0, PND_FB1 (, PND_FB2, PND_FB3) in turn */
    double vp_scale[2];         /* the traced window's pixels onto our framebuffer */
    void *canon;                /* FILE * for the canonical packet log, or NULL */
    /* emulated only: frame capture_frame as a whole-core test (driver/tools/render_capture.py)
     * into capture_dir, NULL for none */
    const char *capture_dir;
    unsigned capture_frame;
    int fast;                   /* the fast path (binary32, indexed draws) instead of the model's packets */
    int safe;                   /* a CRT's visible area in percent (PND_SAFE, include/pinedra_area.h):
                                 * a window of 640 x 480's reduced size in a 640 x 480 framebuffer's
                                 * middle, a 640 x 480 one reduced, any other whole; 0 none */
    int core_ahead;             /* frames the core may still have to finish while the next is built:
                                 * 1 or 2 (PND_CORE_AHEAD), 0: the driver chooses (gl_draw.c, queue_depth) */
    int half_lines;             /* 240p for a 15 kHz CRT (PND_240P): a window that would get a 640 x 480
                                 * framebuffer is drawn into one of 640 x 240, every line of two (gl_state.c,
                                 * area_layout); the program sees its own size */
    int preserve;               /* the back buffer kept across a swap (PND_PRESERVE, pnd_gl_preserve; SPEC
                                 * D39): every frame starts as the frame before it ended, not black */
    int no_alpha;               /* the window has no alpha (PND_ALPHA_BITS=0, SPEC D51), as a program made
                                 * for a 16-bit screen expects: its destination alpha is 1 in blending,
                                 * GL_ALPHA_BITS 0, reads of it give alpha 1; render targets keep theirs */
} pnd_gl_config;

/* Creates the context on a device (dev.h); the driver's first packets go out with it. */
void pnd_gl_create(pnd_dev *dev, const pnd_gl_config *cfg);
void pnd_gl_destroy(void);
/* The frame is done (a swap): FRAME_END + FENCE, packets handed to the core. */
void pnd_gl_swap(void);
/* The byte length behind the next pointer argument (replays: client arrays and pixel
 * data the trace recorded); SIZE_MAX (the default) trusts the pointer. */
void pnd_gl_extent(size_t bytes);

typedef struct {
    uint32_t frame;             /* frames swapped */
    uint32_t fence;             /* the last frame's fence value */
    uint64_t draws, triangles_in, triangles_out, clipped, vertex_bytes, state_packets;
    uint64_t tex_uploads, tex_upload_bytes, tex_binds, clears;
    uint64_t unsupported;       /* calls the driver ignored */
    uint32_t snapshots;         /* the last frame's state snapshots (doc/CORE.md §4; the core holds 4,096) */
    uint32_t short_queues;      /* frames swapped with the queues short (the core holding the game up) */
    uint32_t bin_overflow;      /* the frame in which the core's bin heap overflowed, 0 none (0.5.25) */
    uint32_t tri_frame_max, tri_frame_max_at;   /* the most triangles to the core in a frame, and that frame (0.5.26) */
    uint64_t vtx_frame_max;     /* the most vertex data in a frame, bytes (0.5.26; the buffers hold 8 MB) */
    uint32_t tex_heap_top;      /* the texture heap's highest byte taken, from its start (0.5.26) */
    uint32_t tex_heap_waits;    /* allocations that waited for frames in flight to free blocks (0.5.26) */
    uint32_t vtx_borrows;       /* frames whose vertex data took the other buffers (0.5.27) */
    uint64_t vtx_dropped;       /* draws dropped: a frame's vertex data beyond all three buffers (0.5.27) */
    uint32_t pal_expansions;    /* paletted textures' levels made through another palette (0.5.28) */
    uint32_t pal_reuses;        /* images made with that palette before, bound again instead (0.5.28) */
    uint32_t tex_direct;        /* uploads straight into the core's memory without the levels on the CPU:
                                   glTexImage2D's level 0 and paletted textures' images (0.5.30) */
    uint64_t rect_clears;       /* draws of window-filling rectangles made clears, in clears too (0.5.45,
                                   SPEC 4.8) */
    uint64_t ord_triangles, ord_parts;  /* the triangles of ordered sets, and the parts their cuts made
                                           (SPEC 4.6; 0.5.47) */
} pnd_gl_stats;
const pnd_gl_stats *pnd_gl_get_stats(void);
void pnd_gl_unsupported(const char *what);

/* ---- enumerants ---- */
#define GL_FALSE 0
#define GL_TRUE 1
#define GL_POINTS 0x0000
#define GL_LINES 0x0001
#define GL_LINE_LOOP 0x0002
#define GL_LINE_STRIP 0x0003
#define GL_TRIANGLES 0x0004
#define GL_TRIANGLE_STRIP 0x0005
#define GL_TRIANGLE_FAN 0x0006
#define GL_QUADS 0x0007
#define GL_QUAD_STRIP 0x0008
#define GL_POLYGON 0x0009
#define GL_NEVER 0x0200
#define GL_LESS 0x0201
#define GL_EQUAL 0x0202
#define GL_LEQUAL 0x0203
#define GL_GREATER 0x0204
#define GL_NOTEQUAL 0x0205
#define GL_GEQUAL 0x0206
#define GL_ALWAYS 0x0207
#define GL_ZERO 0
#define GL_ONE 1
#define GL_SRC_COLOR 0x0300
#define GL_ONE_MINUS_SRC_COLOR 0x0301
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_DST_ALPHA 0x0304
#define GL_ONE_MINUS_DST_ALPHA 0x0305
#define GL_DST_COLOR 0x0306
#define GL_ONE_MINUS_DST_COLOR 0x0307
#define GL_SRC_ALPHA_SATURATE 0x0308
#define GL_CONSTANT_COLOR 0x8001
#define GL_ONE_MINUS_CONSTANT_COLOR 0x8002
#define GL_CONSTANT_ALPHA 0x8003
#define GL_ONE_MINUS_CONSTANT_ALPHA 0x8004
#define GL_FUNC_ADD 0x8006
#define GL_FUNC_SUBTRACT 0x800A
#define GL_FUNC_REVERSE_SUBTRACT 0x800B
#define GL_FRONT_LEFT 0x0400
#define GL_FRONT_RIGHT 0x0401
#define GL_FRONT 0x0404
#define GL_BACK 0x0405
#define GL_FRONT_AND_BACK 0x0408
#define GL_CW 0x0900
#define GL_CCW 0x0901
#define GL_CULL_FACE 0x0B44
#define GL_DEPTH_TEST 0x0B71
#define GL_STENCIL_TEST 0x0B90
#define GL_ALPHA_TEST 0x0BC0
#define GL_BLEND 0x0BE2
#define GL_SCISSOR_TEST 0x0C11
#define GL_FOG 0x0B60
#define GL_LIGHTING 0x0B50
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_1D 0x0DE0             /* an alias of GL_TEXTURE_2D (0.5.25) */
#define GL_TEXTURE_BINDING_1D 0x8068
#define GL_NORMALIZE 0x0BA1
#define GL_RESCALE_NORMAL 0x803A
#define GL_COLOR_MATERIAL 0x0B57
#define GL_COLOR_LOGIC_OP 0x0BF2
#define GL_POLYGON_OFFSET_FILL 0x8037
#define GL_MULTISAMPLE 0x809D
#define GL_SAMPLE_ALPHA_TO_COVERAGE 0x809E
#define GL_SAMPLE_COVERAGE 0x80A0
#define GL_LIGHT0 0x4000
#define GL_POINT_SIZE_MIN 0x8126
#define GL_POINT_SIZE_MAX 0x8127
#define GL_POINT_FADE_THRESHOLD_SIZE 0x8128
#define GL_POINT_DISTANCE_ATTENUATION 0x8129
#define GL_KEEP 0x1E00
#define GL_REPLACE 0x1E01
#define GL_INCR 0x1E02
#define GL_DECR 0x1E03
#define GL_INVERT 0x150A
#define GL_INCR_WRAP 0x8507
#define GL_DECR_WRAP 0x8508
#define GL_CLEAR 0x1500
#define GL_COPY 0x1503
#define GL_XOR 0x1506
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_DEPTH_BUFFER_BIT 0x00000100
#define GL_STENCIL_BUFFER_BIT 0x00000400
#define GL_MODELVIEW 0x1700
#define GL_PROJECTION 0x1701
#define GL_TEXTURE 0x1702
#define GL_FLAT 0x1D00
#define GL_SMOOTH 0x1D01
#define GL_TEXTURE_ENV 0x2300
#define GL_TEXTURE_ENV_MODE 0x2200
#define GL_TEXTURE_ENV_COLOR 0x2201
#define GL_MODULATE 0x2100
#define GL_DECAL 0x2101
#define GL_ADD 0x0104
#define GL_COMBINE 0x8570
#define GL_COMBINE_RGB 0x8571
#define GL_COMBINE_ALPHA 0x8572
#define GL_RGB_SCALE 0x8573
#define GL_ALPHA_SCALE 0x0D1C
#define GL_ADD_SIGNED 0x8574
#define GL_INTERPOLATE 0x8575
#define GL_SUBTRACT 0x84E7
#define GL_DOT3_RGB 0x86AE
#define GL_DOT3_RGBA 0x86AF
#define GL_CONSTANT 0x8576
#define GL_PRIMARY_COLOR 0x8577
#define GL_PREVIOUS 0x8578
#define GL_SRC0_RGB 0x8580
#define GL_SRC1_RGB 0x8581
#define GL_SRC2_RGB 0x8582
#define GL_SRC0_ALPHA 0x8588
#define GL_SRC1_ALPHA 0x8589
#define GL_SRC2_ALPHA 0x858A
#define GL_OPERAND0_RGB 0x8590
#define GL_OPERAND1_RGB 0x8591
#define GL_OPERAND2_RGB 0x8592
#define GL_OPERAND0_ALPHA 0x8598
#define GL_OPERAND1_ALPHA 0x8599
#define GL_OPERAND2_ALPHA 0x859A
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_TEXTURE_BORDER_COLOR 0x1004
#define GL_GENERATE_MIPMAP 0x8191
#define GL_TEXTURE_LOD_BIAS 0x8501
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_NEAREST_MIPMAP_NEAREST 0x2700
#define GL_LINEAR_MIPMAP_NEAREST 0x2701
#define GL_NEAREST_MIPMAP_LINEAR 0x2702
#define GL_LINEAR_MIPMAP_LINEAR 0x2703
#define GL_CLAMP 0x2900
#define GL_REPEAT 0x2901
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_MIRRORED_REPEAT 0x8370
#define GL_CLAMP_TO_BORDER 0x812D
#define GL_TEXTURE0 0x84C0
#define GL_TEXTURE1 0x84C1
#define GL_BYTE 0x1400
#define GL_UNSIGNED_BYTE 0x1401
#define GL_SHORT 0x1402
#define GL_UNSIGNED_SHORT 0x1403
#define GL_INT 0x1404
#define GL_UNSIGNED_INT 0x1405
#define GL_FLOAT 0x1406
#define GL_DOUBLE 0x140A
#define GL_UNSIGNED_SHORT_5_6_5 0x8363
#define GL_UNSIGNED_SHORT_4_4_4_4 0x8033
#define GL_UNSIGNED_SHORT_5_5_5_1 0x8034
#define GL_UNSIGNED_SHORT_5_6_5_REV 0x8364
#define GL_UNSIGNED_SHORT_4_4_4_4_REV 0x8365
#define GL_UNSIGNED_SHORT_1_5_5_5_REV 0x8366
#define GL_UNSIGNED_INT_8_8_8_8 0x8035
#define GL_UNSIGNED_INT_8_8_8_8_REV 0x8367
#define GL_ALPHA 0x1906
#define GL_RGB 0x1907
#define GL_RGBA 0x1908
#define GL_LUMINANCE 0x1909
#define GL_LUMINANCE_ALPHA 0x190A
#define GL_INTENSITY 0x8049
#define GL_BGR 0x80E0
#define GL_BGRA 0x80E1
#define GL_RGB8 0x8051
#define GL_RGBA8 0x8058
#define GL_RGB5 0x8050
#define GL_RGBA4 0x8056
#define GL_RGB5_A1 0x8057
#define GL_RGB565 0x8D62
#define GL_ALPHA4 0x803B
#define GL_ALPHA8 0x803C
#define GL_LUMINANCE4 0x803F
#define GL_LUMINANCE8 0x8040
#define GL_LUMINANCE12 0x8041
#define GL_LUMINANCE16 0x8042
#define GL_LUMINANCE4_ALPHA4 0x8043
#define GL_LUMINANCE6_ALPHA2 0x8044
#define GL_LUMINANCE8_ALPHA8 0x8045
#define GL_INTENSITY4 0x804A
#define GL_INTENSITY8 0x804B
#define GL_INTENSITY12 0x804C
#define GL_INTENSITY16 0x804D
#define GL_RGB4 0x804F
#define GL_RGB10 0x8052
#define GL_RGB12 0x8053
#define GL_RGB16 0x8054
#define GL_PALETTE4_RGB8_OES 0x8B90
#define GL_PALETTE4_RGBA8_OES 0x8B91
#define GL_PALETTE4_R5_G6_B5_OES 0x8B92
#define GL_PALETTE4_RGBA4_OES 0x8B93
#define GL_PALETTE4_RGB5_A1_OES 0x8B94
#define GL_PALETTE8_RGB8_OES 0x8B95
#define GL_PALETTE8_RGBA8_OES 0x8B96
#define GL_PALETTE8_R5_G6_B5_OES 0x8B97
#define GL_PALETTE8_RGBA4_OES 0x8B98
#define GL_PALETTE8_RGB5_A1_OES 0x8B99
/* EXT_paletted_texture, EXT_shared_texture_palette (SPEC D35) */
#define GL_COLOR_INDEX 0x1900
#define GL_COLOR_INDEX1_EXT 0x80E2
#define GL_COLOR_INDEX2_EXT 0x80E3
#define GL_COLOR_INDEX4_EXT 0x80E4
#define GL_COLOR_INDEX8_EXT 0x80E5
#define GL_COLOR_INDEX12_EXT 0x80E6
#define GL_COLOR_INDEX16_EXT 0x80E7
#define GL_TEXTURE_INDEX_SIZE_EXT 0x80ED
#define GL_SHARED_TEXTURE_PALETTE_EXT 0x81FB
#define GL_COLOR_TABLE_FORMAT_EXT 0x80D8
#define GL_COLOR_TABLE_WIDTH_EXT 0x80D9
#define GL_COLOR_TABLE_RED_SIZE_EXT 0x80DA
#define GL_COLOR_TABLE_GREEN_SIZE_EXT 0x80DB
#define GL_COLOR_TABLE_BLUE_SIZE_EXT 0x80DC
#define GL_COLOR_TABLE_ALPHA_SIZE_EXT 0x80DD
#define GL_COLOR_TABLE_LUMINANCE_SIZE_EXT 0x80DE
#define GL_COLOR_TABLE_INTENSITY_SIZE_EXT 0x80DF
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_VERTEX_ARRAY 0x8074
#define GL_NORMAL_ARRAY 0x8075
#define GL_COLOR_ARRAY 0x8076
#define GL_TEXTURE_COORD_ARRAY 0x8078
#define GL_FOG_DENSITY 0x0B62
#define GL_FOG_START 0x0B63
#define GL_FOG_END 0x0B64
#define GL_FOG_MODE 0x0B65
#define GL_FOG_COLOR 0x0B66
#define GL_EXP 0x0800
#define GL_EXP2 0x0801
#define GL_AMBIENT 0x1200
#define GL_DIFFUSE 0x1201
#define GL_SPECULAR 0x1202
#define GL_POSITION 0x1203
#define GL_SPOT_DIRECTION 0x1204
#define GL_SPOT_EXPONENT 0x1205
#define GL_SPOT_CUTOFF 0x1206
#define GL_CONSTANT_ATTENUATION 0x1207
#define GL_LINEAR_ATTENUATION 0x1208
#define GL_QUADRATIC_ATTENUATION 0x1209
#define GL_EMISSION 0x1600
#define GL_SHININESS 0x1601
#define GL_AMBIENT_AND_DIFFUSE 0x1602
#define GL_LIGHT_MODEL_LOCAL_VIEWER 0x0B51
#define GL_LIGHT_MODEL_TWO_SIDE 0x0B52
#define GL_LIGHT_MODEL_AMBIENT 0x0B53

#define GL_NO_ERROR 0
#define GL_INVALID_ENUM 0x0500
#define GL_INVALID_VALUE 0x0501
#define GL_INVALID_OPERATION 0x0502
#define GL_STACK_OVERFLOW 0x0503
#define GL_STACK_UNDERFLOW 0x0504
#define GL_OUT_OF_MEMORY 0x0505
#define GL_PACK_ALIGNMENT 0x0D05
#define GL_PACK_ROW_LENGTH 0x0D02
#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_EXTENSIONS 0x1F03
#define GL_CURRENT_COLOR 0x0B00
#define GL_CURRENT_RASTER_COLOR 0x0B04
#define GL_CURRENT_RASTER_TEXTURE_COORDS 0x0B06
#define GL_CURRENT_RASTER_POSITION 0x0B07
#define GL_CURRENT_RASTER_POSITION_VALID 0x0B08
#define GL_CURRENT_RASTER_DISTANCE 0x0B09
#define GL_ZOOM_X 0x0D16
#define GL_LINE_STIPPLE 0x0B24
#define GL_POLYGON_STIPPLE 0x0B42
#define GL_POLYGON_STIPPLE_BIT 0x00000010
#define GL_ACCUM 0x0100
#define GL_LOAD 0x0101
#define GL_RETURN 0x0102
#define GL_MULT 0x0103
#define GL_ACCUM_BUFFER_BIT 0x00000200
#define GL_ACCUM_CLEAR_VALUE 0x0B80
#define GL_ACCUM_RED_BITS 0x0D58
#define GL_ACCUM_GREEN_BITS 0x0D59
#define GL_ACCUM_BLUE_BITS 0x0D5A
#define GL_ACCUM_ALPHA_BITS 0x0D5B
#define GL_LINE_STIPPLE_PATTERN 0x0B25
#define GL_LINE_STIPPLE_REPEAT 0x0B26
#define GL_ZOOM_Y 0x0D17
#define GL_COLOR 0x1800
#define GL_DEPTH 0x1801
#define GL_STENCIL 0x1802
#define GL_MATRIX_MODE 0x0BA0
#define GL_VIEWPORT 0x0BA2
#define GL_MODELVIEW_MATRIX 0x0BA6
#define GL_PROJECTION_MATRIX 0x0BA7
#define GL_TEXTURE_MATRIX 0x0BA8
#define GL_SCISSOR_BOX 0x0C10
#define GL_MAX_LIGHTS 0x0D31
#define GL_MAX_CLIP_PLANES 0x0D32
/* display lists and attribute stacks (desktop GL 1.x) */
#define GL_COMPILE 0x1300
#define GL_COMPILE_AND_EXECUTE 0x1301
#define GL_CURRENT_BIT 0x00000001
#define GL_POINT_BIT 0x00000002
#define GL_PIXEL_MODE_BIT 0x00000020
#define GL_LINE_BIT 0x00000004
#define GL_POLYGON_BIT 0x00000008
#define GL_POLYGON_MODE 0x0B40
#define GL_LIGHTING_BIT 0x00000040
#define GL_FOG_BIT 0x00000080
#define GL_VIEWPORT_BIT 0x00000800
#define GL_TRANSFORM_BIT 0x00001000
#define GL_ENABLE_BIT 0x00002000
#define GL_TEXTURE_BIT 0x00040000
#define GL_SCISSOR_BIT 0x00080000
#define GL_MULTISAMPLE_BIT 0x20000000
#define GL_ALL_ATTRIB_BITS 0xFFFFFFFF
#define GL_CLIENT_PIXEL_STORE_BIT 0x00000001
#define GL_CLIENT_VERTEX_ARRAY_BIT 0x00000002
#define GL_CLIP_PLANE0 0x3000
#define GL_CLIP_PLANE1 0x3001
#define GL_CLIP_PLANE2 0x3002
#define GL_CLIP_PLANE3 0x3003
#define GL_CLIP_PLANE4 0x3004
#define GL_CLIP_PLANE5 0x3005
#define GL_TEXTURE_GEN_S 0x0C60
#define GL_TEXTURE_GEN_T 0x0C61
#define GL_TEXTURE_GEN_R 0x0C62
#define GL_TEXTURE_GEN_Q 0x0C63
#define GL_S 0x2000
#define GL_T 0x2001
#define GL_R 0x2002
#define GL_Q 0x2003
#define GL_TEXTURE_GEN_MODE 0x2500
#define GL_OBJECT_PLANE 0x2501
#define GL_EYE_PLANE 0x2502
#define GL_EYE_LINEAR 0x2400
#define GL_OBJECT_LINEAR 0x2401
#define GL_SPHERE_MAP 0x2402
#define GL_MAX_TEXTURE_SIZE 0x0D33
#define GL_TEXTURE_WIDTH 0x1000
#define GL_TEXTURE_HEIGHT 0x1001
#define GL_TEXTURE_INTERNAL_FORMAT 0x1003
#define GL_TEXTURE_BORDER 0x1005
#define GL_TEXTURE_RED_SIZE 0x805C
#define GL_TEXTURE_GREEN_SIZE 0x805D
#define GL_TEXTURE_BLUE_SIZE 0x805E
#define GL_TEXTURE_ALPHA_SIZE 0x805F
#define GL_TEXTURE_LUMINANCE_SIZE 0x8060
#define GL_TEXTURE_INTENSITY_SIZE 0x8061
#define GL_MAX_MODELVIEW_STACK_DEPTH 0x0D36
#define GL_MAX_PROJECTION_STACK_DEPTH 0x0D38
#define GL_MAX_TEXTURE_STACK_DEPTH 0x0D39
#define GL_MAX_VIEWPORT_DIMS 0x0D3A
#define GL_RED_BITS 0x0D52
#define GL_GREEN_BITS 0x0D53
#define GL_BLUE_BITS 0x0D54
#define GL_ALPHA_BITS 0x0D55
#define GL_DEPTH_BITS 0x0D56
#define GL_STENCIL_BITS 0x0D57
#define GL_SAMPLE_BUFFERS 0x80A8
#define GL_SAMPLES 0x80A9
#define GL_MAX_TEXTURE_UNITS 0x84E2
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#define GL_DEPTH_FUNC 0x0B74
#define GL_POINT_SIZE 0x0B11
#define GL_CURRENT_NORMAL 0x0B02
#define GL_CURRENT_TEXTURE_COORDS 0x0B03
#define GL_LINE_WIDTH 0x0B21
#define GL_LIST_MODE 0x0B30
#define GL_LIST_INDEX 0x0B33
#define GL_CULL_FACE_MODE 0x0B45
#define GL_FRONT_FACE 0x0B46
#define GL_SHADE_MODEL 0x0B54
#define GL_DEPTH_RANGE 0x0B70
#define GL_DEPTH_WRITEMASK 0x0B72
#define GL_DEPTH_CLEAR_VALUE 0x0B73
#define GL_STENCIL_CLEAR_VALUE 0x0B91
#define GL_STENCIL_FUNC 0x0B92
#define GL_STENCIL_VALUE_MASK 0x0B93
#define GL_STENCIL_FAIL 0x0B94
#define GL_STENCIL_PASS_DEPTH_FAIL 0x0B95
#define GL_STENCIL_PASS_DEPTH_PASS 0x0B96
#define GL_STENCIL_REF 0x0B97
#define GL_STENCIL_WRITEMASK 0x0B98
#define GL_ALPHA_TEST_FUNC 0x0BC1
#define GL_ALPHA_TEST_REF 0x0BC2
#define GL_BLEND_DST 0x0BE0
#define GL_BLEND_SRC 0x0BE1
#define GL_LOGIC_OP_MODE 0x0BF0
#define GL_COLOR_CLEAR_VALUE 0x0C22
#define GL_COLOR_WRITEMASK 0x0C23
#define GL_POLYGON_OFFSET_UNITS 0x2A00
#define GL_BLEND_COLOR 0x8005
#define GL_BLEND_EQUATION 0x8009
#define GL_POLYGON_OFFSET_FACTOR 0x8038
#define GL_TEXTURE_BINDING_2D 0x8069
#define GL_ACTIVE_TEXTURE 0x84E0
#define GL_CLIENT_ACTIVE_TEXTURE 0x84E1

/* ---- entry points ---- */
void glEnable(GLenum cap);
void glDisable(GLenum cap);
void glEnableClientState(GLenum cap);
void glDisableClientState(GLenum cap);

void glMatrixMode(GLenum mode);
void glClipPlane(GLenum plane, const GLdouble *equation);
GLuint glGenLists(GLsizei n);
void glNewList(GLuint list, GLenum mode);
void glEndList(void);
void glCallList(GLuint list);
void glCallLists(GLsizei n, GLenum type, const GLvoid *lists);
void glDeleteLists(GLuint list, GLsizei n);
GLboolean glIsList(GLuint list);
#define GL_LIST_BIT 0x00020000
#define GL_LIST_BASE 0x0B32
void glListBase(GLuint base);
void glPushAttrib(GLbitfield mask);
void glPopAttrib(void);
void glPushClientAttrib(GLbitfield mask);
void glPopClientAttrib(void);
void glVertex2iv(const GLint *v);
void glVertex3iv(const GLint *v);
void glVertex2sv(const GLshort *v);
void glVertex3sv(const GLshort *v);
void glVertex3s(GLshort x, GLshort y, GLshort z);
void glGetTexEnviv(GLenum target, GLenum pname, GLint *params);
void glGetTexEnvfv(GLenum target, GLenum pname, GLfloat *params);
void glGetLightfv(GLenum light, GLenum pname, GLfloat *params);
void glGetLightiv(GLenum light, GLenum pname, GLint *params);
void glGetMaterialfv(GLenum face, GLenum pname, GLfloat *params);
void glGetTexGenfv(GLenum coord, GLenum pname, GLfloat *params);
void glGetClipPlane(GLenum plane, GLdouble *equation);
void glCopyTexImage2D(GLenum target, GLint level, GLint internalformat, GLint x, GLint y, GLsizei width, GLsizei height, GLint border);
void glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, GLvoid *pixels);
void glGetTexParameteriv(GLenum target, GLenum pname, GLint *params);
void glGetTexParameterfv(GLenum target, GLenum pname, GLfloat *params);
void glCopyTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height);
void glBitmap(GLsizei width, GLsizei height, GLfloat xorig, GLfloat yorig, GLfloat xmove, GLfloat ymove, const GLubyte *bitmap);
/* GL_EXT_framebuffer_object, the part a 2D renderer uses: a texture as the color buffer */
#define GL_FRAMEBUFFER_EXT 0x8D40
#define GL_COLOR_ATTACHMENT0_EXT 0x8CE0
#define GL_FRAMEBUFFER_BINDING_EXT 0x8CA6
#define GL_FRAMEBUFFER_COMPLETE_EXT 0x8CD5
#define GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_EXT 0x8CD7
#define GL_FRAMEBUFFER_UNSUPPORTED_EXT 0x8CDD
void glGenFramebuffersEXT(GLsizei n, GLuint *ids);
void glDeleteFramebuffersEXT(GLsizei n, const GLuint *ids);
void glBindFramebufferEXT(GLenum target, GLuint framebuffer);
void glFramebufferTexture2DEXT(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level);
GLenum glCheckFramebufferStatusEXT(GLenum target);
/* renderbuffers and GL_EXT_framebuffer_blit, as far as a game goes that draws its frame into a
 * framebuffer object of the window's size and copies it to the window (Descent 3) */
#define GL_READ_FRAMEBUFFER_EXT 0x8CA8
#define GL_DRAW_FRAMEBUFFER_EXT 0x8CA9
#define GL_RENDERBUFFER_EXT 0x8D41
#define GL_DEPTH_ATTACHMENT_EXT 0x8D00
#define GL_STENCIL_ATTACHMENT_EXT 0x8D20
#define GL_RENDERBUFFER_BINDING_EXT 0x8CA7
#define GL_READ_FRAMEBUFFER_BINDING_EXT 0x8CAA
#define GL_MAX_RENDERBUFFER_SIZE_EXT 0x84E8
#define GL_MAX_COLOR_ATTACHMENTS_EXT 0x8CDF
#define GL_RENDERBUFFER_WIDTH_EXT 0x8D42
#define GL_RENDERBUFFER_HEIGHT_EXT 0x8D43
#define GL_RENDERBUFFER_INTERNAL_FORMAT_EXT 0x8D44
#define GL_RENDERBUFFER_RED_SIZE_EXT 0x8D50
#define GL_RENDERBUFFER_GREEN_SIZE_EXT 0x8D51
#define GL_RENDERBUFFER_BLUE_SIZE_EXT 0x8D52
#define GL_RENDERBUFFER_ALPHA_SIZE_EXT 0x8D53
#define GL_RENDERBUFFER_DEPTH_SIZE_EXT 0x8D54
#define GL_RENDERBUFFER_STENCIL_SIZE_EXT 0x8D55
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE_EXT 0x8CD0
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME_EXT 0x8CD1
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL_EXT 0x8CD2
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE_EXT 0x8CD3
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_3D_ZOFFSET_EXT 0x8CD4
void glGenRenderbuffersEXT(GLsizei n, GLuint *ids);
void glDeleteRenderbuffersEXT(GLsizei n, const GLuint *ids);
void glBindRenderbufferEXT(GLenum target, GLuint renderbuffer);
void glRenderbufferStorageEXT(GLenum target, GLenum internalformat, GLsizei width, GLsizei height);
void glFramebufferRenderbufferEXT(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer);
GLboolean glIsRenderbufferEXT(GLuint renderbuffer);
GLboolean glIsFramebufferEXT(GLuint framebuffer);
void glGetRenderbufferParameterivEXT(GLenum target, GLenum pname, GLint *params);
void glGetFramebufferAttachmentParameterivEXT(GLenum target, GLenum attachment, GLenum pname, GLint *params);
void glFramebufferTexture1DEXT(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level);
void glFramebufferTexture3DEXT(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level, GLint zoffset);
void glGenerateMipmapEXT(GLenum target);
void glBlitFramebufferEXT(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter);
/* pixel rectangles (src/gl_pixel.c, SPEC D41): the raster position, the zoom, copies; the other
 * forms of glRasterPos and glWindowPos are the front's */
void glRasterPos4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w);
void glWindowPos3d(GLdouble x, GLdouble y, GLdouble z);
void glPixelZoom(GLfloat xfactor, GLfloat yfactor);
void glCopyPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum type);
/* dashed lines (gl_draw.c, SPEC D42) */
void glLineStipple(GLint factor, GLushort pattern);
/* the polygon stipple and the accumulation buffer (gl_pixel.c, SPEC D44) */
void glPolygonStipple(const GLubyte *mask);
void glGetPolygonStipple(GLubyte *mask);
void glAccum(GLenum op, GLfloat value);
void glClearAccum(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha);
void glDrawPixels(GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *pixels);
void glGetPointerv(GLenum pname, GLvoid **params);
void glInterleavedArrays(GLenum format, GLsizei stride, const GLvoid *pointer);
void glActiveStencilFaceEXT(GLenum face);
void glStencilOpSeparateATI(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass);
void glClipPlanef(GLenum plane, const GLfloat *equation);
void glTexGeni(GLenum coord, GLenum pname, GLint param);
void glTexGenf(GLenum coord, GLenum pname, GLfloat param);
void glTexGend(GLenum coord, GLenum pname, GLdouble param);
void glTexGeniv(GLenum coord, GLenum pname, const GLint *params);
void glTexGenfv(GLenum coord, GLenum pname, const GLfloat *params);
void glTexGendv(GLenum coord, GLenum pname, const GLdouble *params);
void glLoadIdentity(void);
void glLoadMatrixf(const GLfloat *m);
void glLoadMatrixd(const GLdouble *m);
void glMultMatrixf(const GLfloat *m);
void glMultMatrixd(const GLdouble *m);
void glLoadTransposeMatrixf(const GLfloat *m);
void glPushMatrix(void);
void glPopMatrix(void);
void glTranslatef(GLfloat x, GLfloat y, GLfloat z);
void glTranslated(GLdouble x, GLdouble y, GLdouble z);
void glScalef(GLfloat x, GLfloat y, GLfloat z);
void glScaled(GLdouble x, GLdouble y, GLdouble z);
void glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z);
void glRotated(GLdouble angle, GLdouble x, GLdouble y, GLdouble z);
void glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f);
void glOrthof(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f);
void glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f);
void glFrustumf(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f);
void gluPerspective(GLdouble fovy, GLdouble aspect, GLdouble n, GLdouble f);
void gluLookAt(GLdouble ex, GLdouble ey, GLdouble ez, GLdouble cx, GLdouble cy, GLdouble cz,
               GLdouble ux, GLdouble uy, GLdouble uz);
void glViewport(GLint x, GLint y, GLsizei w, GLsizei h);
void glDepthRange(GLclampd n, GLclampd f);
void glDepthRangef(GLclampf n, GLclampf f);

void glShadeModel(GLenum mode);
void glCullFace(GLenum mode);
void glFrontFace(GLenum mode);
void glDepthFunc(GLenum func);
void glDepthMask(GLboolean flag);
void glBlendFunc(GLenum src, GLenum dst);
void glBlendFuncSeparate(GLenum src, GLenum dst, GLenum srca, GLenum dsta);
void glBlendEquation(GLenum eq);
void glBlendColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
void glAlphaFunc(GLenum func, GLclampf ref);
void glStencilFunc(GLenum func, GLint ref, GLuint mask);
void glStencilOp(GLenum sfail, GLenum dpfail, GLenum dppass);
void glStencilMask(GLuint mask);
void glLogicOp(GLenum op);
void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a);
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h);
void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
void glClearDepth(GLclampd d);
void glClearDepthf(GLclampf d);
void glClearStencil(GLint s);
void glClear(GLbitfield mask);
void glPolygonOffset(GLfloat factor, GLfloat units);
void glSampleCoverage(GLclampf value, GLboolean invert);
void glPointSize(GLfloat size);
void glPointParameterf(GLenum pname, GLfloat param);
void glPointParameterfv(GLenum pname, const GLfloat *params);
/* GL ES 1.1's point sprites and point size arrays (OES_point_sprite, OES_point_size_array; desktop
 * GL_ARB_point_sprite has the same values; SPEC 4.9, D52) */
#define GL_POINT_SPRITE_OES 0x8861
#define GL_POINT_SPRITE_ARB 0x8861
#define GL_COORD_REPLACE_OES 0x8862
#define GL_COORD_REPLACE_ARB 0x8862
#define GL_POINT_SIZE_ARRAY_OES 0x8B9C
#define GL_POINT_SIZE_ARRAY_TYPE_OES 0x898A
#define GL_POINT_SIZE_ARRAY_STRIDE_OES 0x898B
#define GL_POINT_SIZE_ARRAY_POINTER_OES 0x898C
#define GL_POINT_SIZE_ARRAY_BUFFER_BINDING_OES 0x8B9F
void glPointSizePointerOES(GLenum type, GLsizei stride, const GLvoid *pointer);
void glLineWidth(GLfloat w);
void glPixelStorei(GLenum pname, GLint value);
void glPixelTransferi(GLenum pname, GLint value);
void glPixelTransferf(GLenum pname, GLfloat value);
void glHint(GLenum target, GLenum mode);
const GLubyte *glGetString(GLenum name);
void glGetIntegerv(GLenum pname, GLint *params);
void glGetFloatv(GLenum pname, GLfloat *params);
void glGetDoublev(GLenum pname, GLdouble *params);
void glGetBooleanv(GLenum pname, GLboolean *params);
GLboolean glIsEnabled(GLenum cap);
void glDrawBuffer(GLenum mode);
void glReadBuffer(GLenum mode);
void glPolygonMode(GLenum face, GLenum mode);
void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *pixels);
void glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *params);
void glGetTexLevelParameterfv(GLenum target, GLint level, GLenum pname, GLfloat *params);
void glPrioritizeTextures(GLsizei n, const GLuint *textures, const GLclampf *priorities);
/* the driver's entry point by name (what SDL_GL_GetProcAddress returns), NULL if it has none */
void *pnd_gl_get_proc(const char *name);
void glFlush(void);
void glFinish(void);
GLenum glGetError(void);

void glFogf(GLenum pname, GLfloat v);
void glFogi(GLenum pname, GLint v);
void glFogfv(GLenum pname, const GLfloat *v);
void glFogiv(GLenum pname, const GLint *v);
/* the fog coordinate (OpenGL 1.4, GL_EXT_fog_coord): a value of each vertex that takes the place
 * of its distance in the fog's equation */
#define GL_FOG_COORDINATE_SOURCE 0x8450
#define GL_FOG_COORDINATE 0x8451
#define GL_FRAGMENT_DEPTH 0x8452
#define GL_CURRENT_FOG_COORDINATE 0x8453
#define GL_FOG_COORDINATE_ARRAY_TYPE 0x8454
#define GL_FOG_COORDINATE_ARRAY_STRIDE 0x8455
#define GL_FOG_COORDINATE_ARRAY_POINTER 0x8456
#define GL_FOG_COORDINATE_ARRAY 0x8457
void glFogCoordd(GLdouble coord);
void glFogCoordPointer(GLenum type, GLsizei stride, const GLvoid *ptr);

void glLightf(GLenum light, GLenum pname, GLfloat v);
void glLightfv(GLenum light, GLenum pname, const GLfloat *v);
void glLighti(GLenum light, GLenum pname, GLint v);
void glLightModelf(GLenum pname, GLfloat v);
void glLightModelfv(GLenum pname, const GLfloat *v);
void glLightModeli(GLenum pname, GLint v);
void glMaterialf(GLenum face, GLenum pname, GLfloat v);
void glMaterialfv(GLenum face, GLenum pname, const GLfloat *v);
void glColorMaterial(GLenum face, GLenum mode);

void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void glColor3f(GLfloat r, GLfloat g, GLfloat b);
void glColor4fv(const GLfloat *v);
void glColor3fv(const GLfloat *v);
void glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a);
void glColor3ub(GLubyte r, GLubyte g, GLubyte b);
void glColor4ubv(const GLubyte *v);
void glColor3ubv(const GLubyte *v);
void glColor4d(GLdouble r, GLdouble g, GLdouble b, GLdouble a);
void glColor3d(GLdouble r, GLdouble g, GLdouble b);
void glColor4dv(const GLdouble *v);
void glColor3dv(const GLdouble *v);
void glNormal3d(GLdouble x, GLdouble y, GLdouble z);
void glNormal3dv(const GLdouble *v);
void glTexCoord2d(GLdouble s, GLdouble t);
void glTexCoord2dv(const GLdouble *v);
void glTexCoord2i(GLint s, GLint t);
void glVertex4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w);
void glVertex3d(GLdouble x, GLdouble y, GLdouble z);
void glVertex2d(GLdouble x, GLdouble y);
void glVertex3dv(const GLdouble *v);
void glVertex2dv(const GLdouble *v);
void glVertex3i(GLint x, GLint y, GLint z);
void glVertex2i(GLint x, GLint y);
void glVertex2s(GLshort x, GLshort y);
void glMultiTexCoord2fARB(GLenum unit, GLfloat s, GLfloat t);
void glMultiTexCoord2fvARB(GLenum unit, const GLfloat *v);
void glActiveTextureARB(GLenum unit);
void glClientActiveTextureARB(GLenum unit);
void glNormal3f(GLfloat x, GLfloat y, GLfloat z);
void glNormal3fv(const GLfloat *v);
void glTexCoord2f(GLfloat s, GLfloat t);
void glTexCoord2fv(const GLfloat *v);
void glTexCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q);
void glTexCoord4fv(const GLfloat *v);
void glTexCoord3f(GLfloat s, GLfloat t, GLfloat r);
void glMultiTexCoord2f(GLenum unit, GLfloat s, GLfloat t);
void glMultiTexCoord2fv(GLenum unit, const GLfloat *v);
void glMultiTexCoord4f(GLenum unit, GLfloat s, GLfloat t, GLfloat r, GLfloat q);
void glMultiTexCoord4fv(GLenum unit, const GLfloat *v);
void glMultiTexCoord4fARB(GLenum unit, GLfloat s, GLfloat t, GLfloat r, GLfloat q);
void glMultiTexCoord4fvARB(GLenum unit, const GLfloat *v);
void glBegin(GLenum mode);
void glEnd(void);
void glVertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w);
void glVertex3f(GLfloat x, GLfloat y, GLfloat z);
void glVertex2f(GLfloat x, GLfloat y);
void glVertex3fv(const GLfloat *v);
void glVertex2fv(const GLfloat *v);
void glVertex4fv(const GLfloat *v);
void glRectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2);
void glRecti(GLint x1, GLint y1, GLint x2, GLint y2);

void glActiveTexture(GLenum unit);
void glClientActiveTexture(GLenum unit);
void glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr);
void glNormalPointer(GLenum type, GLsizei stride, const GLvoid *ptr);
void glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr);
void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr);
void glDrawArrays(GLenum mode, GLint first, GLsizei count);
void glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);
void glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const GLvoid *indices);
void glArrayElement(GLint i);
void glLockArraysEXT(GLint first, GLsizei count);
void glUnlockArraysEXT(void);

void glGenTextures(GLsizei n, GLuint *ids);
/* a replay: create the texture names the trace's glGenTextures returned */
void pnd_gl_gen_textures_given(GLsizei n, const GLuint *ids);
void glDeleteTextures(GLsizei n, const GLuint *ids);
GLboolean glIsTexture(GLuint id);
void glBindTexture(GLenum target, GLuint id);
void glTexParameteri(GLenum target, GLenum pname, GLint value);
void glTexParameterf(GLenum target, GLenum pname, GLfloat value);
void glTexParameteriv(GLenum target, GLenum pname, const GLint *v);
void glTexParameterfv(GLenum target, GLenum pname, const GLfloat *v);
void glTexEnvi(GLenum target, GLenum pname, GLint value);
void glTexEnvf(GLenum target, GLenum pname, GLfloat value);
void glTexEnvfv(GLenum target, GLenum pname, const GLfloat *v);
void glTexEnviv(GLenum target, GLenum pname, const GLint *v);
void glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border,
                  GLenum format, GLenum type, const GLvoid *pixels);
void glTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff, GLsizei w, GLsizei h,
                     GLenum format, GLenum type, const GLvoid *pixels);
void glCompressedTexImage2D(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h,
                            GLint border, GLsizei size, const GLvoid *data);
/* EXT_paletted_texture, EXT_shared_texture_palette (gl_tex.c, SPEC D35) */
void glColorTableEXT(GLenum target, GLenum internal, GLsizei width, GLenum format, GLenum type, const GLvoid *table);
void glColorSubTableEXT(GLenum target, GLsizei start, GLsizei count, GLenum format, GLenum type, const GLvoid *data);
void glGetColorTableEXT(GLenum target, GLenum format, GLenum type, GLvoid *data);
void glGetColorTableParameterivEXT(GLenum target, GLenum pname, GLint *params);
void glGetColorTableParameterfvEXT(GLenum target, GLenum pname, GLfloat *params);
/* The driver's own extensions (gl_order.c, gl_draw.c; SPEC 4.6, 4.7, D45), values of a block no GL
 * header uses. GL_PND_ordered_translucency: the triangles drawn while it is on are drawn when it
 * goes off (or at a read, glFinish, a swap, a change of the surface), ordered by their keys and cut
 * where they are deep; GL_PND_window_vertices: positions as window x, y, depth and rhw; colors in
 * BGRA order (GL_ARB_vertex_array_bgra) and a minimum area with or without them. */
#define GL_ORDERED_TRANSLUCENCY_PND 0x1D100
#define GL_ORDER_KEY_ARRAY_PND 0x1D101
#define GL_ORDER_SHALLOW_PND 0x1D102
#define GL_ORDER_DEEP_PND 0x1D103
#define GL_ORDER_CUTS_PND 0x1D104
#define GL_WINDOW_VERTICES_PND 0x1D105
#define GL_ORDER_PARTS_PND 0x1D106
#define GL_LOWER_LEFT 0x8CA1
#define GL_UPPER_LEFT 0x8CA2
void glOrderKeyPointerPND(GLenum type, GLsizei stride, const GLvoid *pointer);
void glOrderKeyfPND(GLfloat key);
void glOrderParameterfPND(GLenum pname, GLfloat value);
void glWindowOriginPND(GLenum origin);
void glCullMinAreaPND(GLfloat area);

/* ==== the library's front (src/front.c, src/buffer.c): tools/gen_entry.py reads the header up to
 * this line. The functions below are no calls of the driver's own: each is carried out on the
 * program's side with the functions above, through their entry points, so the driver and its
 * thread see the same calls as from a program that never used these. */

/* buffer objects (OpenGL 1.5, GL_ARB_vertex_buffer_object) */
typedef ptrdiff_t GLintptr;
typedef ptrdiff_t GLsizeiptr;
#define GL_BUFFER_SIZE 0x8764
#define GL_BUFFER_USAGE 0x8765
#define GL_ARRAY_BUFFER 0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_ARRAY_BUFFER_BINDING 0x8894
#define GL_ELEMENT_ARRAY_BUFFER_BINDING 0x8895
#define GL_VERTEX_ARRAY_BUFFER_BINDING 0x8896
#define GL_NORMAL_ARRAY_BUFFER_BINDING 0x8897
#define GL_COLOR_ARRAY_BUFFER_BINDING 0x8898
#define GL_INDEX_ARRAY_BUFFER_BINDING 0x8899
#define GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING 0x889A
#define GL_EDGE_FLAG_ARRAY_BUFFER_BINDING 0x889B
#define GL_SECONDARY_COLOR_ARRAY_BUFFER_BINDING 0x889C
#define GL_FOG_COORDINATE_ARRAY_BUFFER_BINDING 0x889D
#define GL_WEIGHT_ARRAY_BUFFER_BINDING 0x889E
#define GL_READ_ONLY 0x88B8
#define GL_WRITE_ONLY 0x88B9
#define GL_READ_WRITE 0x88BA
#define GL_BUFFER_ACCESS 0x88BB
#define GL_BUFFER_MAPPED 0x88BC
#define GL_BUFFER_MAP_POINTER 0x88BD
#define GL_STREAM_DRAW 0x88E0
#define GL_STREAM_READ 0x88E1
#define GL_STREAM_COPY 0x88E2
#define GL_STATIC_DRAW 0x88E4
#define GL_STATIC_READ 0x88E5
#define GL_STATIC_COPY 0x88E6
#define GL_DYNAMIC_DRAW 0x88E8
#define GL_DYNAMIC_READ 0x88E9
#define GL_DYNAMIC_COPY 0x88EA
void glGenBuffers(GLsizei n, GLuint *ids);
void glDeleteBuffers(GLsizei n, const GLuint *ids);
void glBindBuffer(GLenum target, GLuint id);
GLboolean glIsBuffer(GLuint id);
void glBufferData(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage);
void glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data);
void glGetBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, GLvoid *data);
GLvoid *glMapBuffer(GLenum target, GLenum access);
GLboolean glUnmapBuffer(GLenum target);
void glGetBufferParameteriv(GLenum target, GLenum pname, GLint *params);
void glGetBufferPointerv(GLenum target, GLenum pname, GLvoid **params);
void glGenBuffersARB(GLsizei n, GLuint *ids);
void glDeleteBuffersARB(GLsizei n, const GLuint *ids);
void glBindBufferARB(GLenum target, GLuint id);
GLboolean glIsBufferARB(GLuint id);
void glBufferDataARB(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage);
void glBufferSubDataARB(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data);
void glGetBufferSubDataARB(GLenum target, GLintptr offset, GLsizeiptr size, GLvoid *data);
GLvoid *glMapBufferARB(GLenum target, GLenum access);
GLboolean glUnmapBufferARB(GLenum target);
void glGetBufferParameterivARB(GLenum target, GLenum pname, GLint *params);
void glGetBufferPointervARB(GLenum target, GLenum pname, GLvoid **params);

/* the fog coordinate's other forms and the extension's names */
void glFogCoordf(GLfloat coord);
void glFogCoordfv(const GLfloat *coord);
void glFogCoorddv(const GLdouble *coord);
void glFogCoordfEXT(GLfloat coord);
void glFogCoordfvEXT(const GLfloat *coord);
void glFogCoorddEXT(GLdouble coord);
void glFogCoorddvEXT(const GLdouble *coord);
void glFogCoordPointerEXT(GLenum type, GLsizei stride, const GLvoid *ptr);

/* several draws in one call (OpenGL 1.4, GL_EXT_multi_draw_arrays) */
void glMultiDrawArrays(GLenum mode, const GLint *first, const GLsizei *count, GLsizei n);
void glMultiDrawElements(GLenum mode, const GLsizei *count, GLenum type, const GLvoid *const *indices, GLsizei n);
void glMultiDrawArraysEXT(GLenum mode, const GLint *first, const GLsizei *count, GLsizei n);
void glMultiDrawElementsEXT(GLenum mode, const GLsizei *count, GLenum type, const GLvoid *const *indices, GLsizei n);

/* glInterleavedArrays' formats, glGetPointerv's names */
#define GL_V2F 0x2A20
#define GL_V3F 0x2A21
#define GL_C4UB_V2F 0x2A22
#define GL_C4UB_V3F 0x2A23
#define GL_C3F_V3F 0x2A24
#define GL_N3F_V3F 0x2A25
#define GL_C4F_N3F_V3F 0x2A26
#define GL_T2F_V3F 0x2A27
#define GL_T4F_V4F 0x2A28
#define GL_T2F_C4UB_V3F 0x2A29
#define GL_T2F_C3F_V3F 0x2A2A
#define GL_T2F_N3F_V3F 0x2A2B
#define GL_T2F_C4F_N3F_V3F 0x2A2C
#define GL_T4F_C4F_N3F_V4F 0x2A2D
#define GL_INDEX_ARRAY 0x8077
#define GL_EDGE_FLAG_ARRAY 0x8079
#define GL_VERTEX_ARRAY_POINTER 0x808E
#define GL_NORMAL_ARRAY_POINTER 0x808F
#define GL_COLOR_ARRAY_POINTER 0x8090
#define GL_INDEX_ARRAY_POINTER 0x8091
#define GL_TEXTURE_COORD_ARRAY_POINTER 0x8092
#define GL_EDGE_FLAG_ARRAY_POINTER 0x8093
#define GL_FEEDBACK_BUFFER_POINTER 0x0DF0
#define GL_SELECTION_BUFFER_POINTER 0x0DF3
#define GL_COLOR_INDEXES 0x1603

/* the other argument types of calls above (OpenGL 1.0 to 1.3) */
void glColor3b(GLbyte r, GLbyte g, GLbyte b);
void glColor3bv(const GLbyte *v);
void glColor3s(GLshort r, GLshort g, GLshort b);
void glColor3sv(const GLshort *v);
void glColor3i(GLint r, GLint g, GLint b);
void glColor3iv(const GLint *v);
void glColor3us(GLushort r, GLushort g, GLushort b);
void glColor3usv(const GLushort *v);
void glColor3ui(GLuint r, GLuint g, GLuint b);
void glColor3uiv(const GLuint *v);
void glColor4b(GLbyte r, GLbyte g, GLbyte b, GLbyte a);
void glColor4bv(const GLbyte *v);
void glColor4s(GLshort r, GLshort g, GLshort b, GLshort a);
void glColor4sv(const GLshort *v);
void glColor4i(GLint r, GLint g, GLint b, GLint a);
void glColor4iv(const GLint *v);
void glColor4us(GLushort r, GLushort g, GLushort b, GLushort a);
void glColor4usv(const GLushort *v);
void glColor4ui(GLuint r, GLuint g, GLuint b, GLuint a);
void glColor4uiv(const GLuint *v);
void glNormal3b(GLbyte x, GLbyte y, GLbyte z);
void glNormal3bv(const GLbyte *v);
void glNormal3s(GLshort x, GLshort y, GLshort z);
void glNormal3sv(const GLshort *v);
void glNormal3i(GLint x, GLint y, GLint z);
void glNormal3iv(const GLint *v);
void glTexCoord1d(GLdouble s);
void glTexCoord1dv(const GLdouble *v);
void glTexCoord1f(GLfloat s);
void glTexCoord1fv(const GLfloat *v);
void glTexCoord1i(GLint s);
void glTexCoord1iv(const GLint *v);
void glTexCoord1s(GLshort s);
void glTexCoord1sv(const GLshort *v);
void glTexCoord2iv(const GLint *v);
void glTexCoord2s(GLshort s, GLshort t);
void glTexCoord2sv(const GLshort *v);
void glTexCoord3d(GLdouble s, GLdouble t, GLdouble r);
void glTexCoord3dv(const GLdouble *v);
void glTexCoord3fv(const GLfloat *v);
void glTexCoord3i(GLint s, GLint t, GLint r);
void glTexCoord3iv(const GLint *v);
void glTexCoord3s(GLshort s, GLshort t, GLshort r);
void glTexCoord3sv(const GLshort *v);
void glTexCoord4d(GLdouble s, GLdouble t, GLdouble r, GLdouble q);
void glTexCoord4dv(const GLdouble *v);
void glTexCoord4i(GLint s, GLint t, GLint r, GLint q);
void glTexCoord4iv(const GLint *v);
void glTexCoord4s(GLshort s, GLshort t, GLshort r, GLshort q);
void glTexCoord4sv(const GLshort *v);
void glVertex4dv(const GLdouble *v);
void glVertex4i(GLint x, GLint y, GLint z, GLint w);
void glVertex4iv(const GLint *v);
void glVertex4s(GLshort x, GLshort y, GLshort z, GLshort w);
void glVertex4sv(const GLshort *v);
void glMultiTexCoord1d(GLenum unit, GLdouble s);
void glMultiTexCoord1dv(GLenum unit, const GLdouble *v);
void glMultiTexCoord1f(GLenum unit, GLfloat s);
void glMultiTexCoord1fv(GLenum unit, const GLfloat *v);
void glMultiTexCoord1i(GLenum unit, GLint s);
void glMultiTexCoord1iv(GLenum unit, const GLint *v);
void glMultiTexCoord1s(GLenum unit, GLshort s);
void glMultiTexCoord1sv(GLenum unit, const GLshort *v);
void glMultiTexCoord2d(GLenum unit, GLdouble s, GLdouble t);
void glMultiTexCoord2dv(GLenum unit, const GLdouble *v);
void glMultiTexCoord2i(GLenum unit, GLint s, GLint t);
void glMultiTexCoord2iv(GLenum unit, const GLint *v);
void glMultiTexCoord2s(GLenum unit, GLshort s, GLshort t);
void glMultiTexCoord2sv(GLenum unit, const GLshort *v);
void glMultiTexCoord3d(GLenum unit, GLdouble s, GLdouble t, GLdouble r);
void glMultiTexCoord3dv(GLenum unit, const GLdouble *v);
void glMultiTexCoord3f(GLenum unit, GLfloat s, GLfloat t, GLfloat r);
void glMultiTexCoord3fv(GLenum unit, const GLfloat *v);
void glMultiTexCoord3i(GLenum unit, GLint s, GLint t, GLint r);
void glMultiTexCoord3iv(GLenum unit, const GLint *v);
void glMultiTexCoord3s(GLenum unit, GLshort s, GLshort t, GLshort r);
void glMultiTexCoord3sv(GLenum unit, const GLshort *v);
void glMultiTexCoord4d(GLenum unit, GLdouble s, GLdouble t, GLdouble r, GLdouble q);
void glMultiTexCoord4dv(GLenum unit, const GLdouble *v);
void glMultiTexCoord4i(GLenum unit, GLint s, GLint t, GLint r, GLint q);
void glMultiTexCoord4iv(GLenum unit, const GLint *v);
void glMultiTexCoord4s(GLenum unit, GLshort s, GLshort t, GLshort r, GLshort q);
void glMultiTexCoord4sv(GLenum unit, const GLshort *v);
void glMultiTexCoord1dARB(GLenum unit, GLdouble s);
void glMultiTexCoord1dvARB(GLenum unit, const GLdouble *v);
void glMultiTexCoord1fARB(GLenum unit, GLfloat s);
void glMultiTexCoord1fvARB(GLenum unit, const GLfloat *v);
void glMultiTexCoord1iARB(GLenum unit, GLint s);
void glMultiTexCoord1ivARB(GLenum unit, const GLint *v);
void glMultiTexCoord1sARB(GLenum unit, GLshort s);
void glMultiTexCoord1svARB(GLenum unit, const GLshort *v);
void glMultiTexCoord2dARB(GLenum unit, GLdouble s, GLdouble t);
void glMultiTexCoord2dvARB(GLenum unit, const GLdouble *v);
void glMultiTexCoord2iARB(GLenum unit, GLint s, GLint t);
void glMultiTexCoord2ivARB(GLenum unit, const GLint *v);
void glMultiTexCoord2sARB(GLenum unit, GLshort s, GLshort t);
void glMultiTexCoord2svARB(GLenum unit, const GLshort *v);
void glMultiTexCoord3dARB(GLenum unit, GLdouble s, GLdouble t, GLdouble r);
void glMultiTexCoord3dvARB(GLenum unit, const GLdouble *v);
void glMultiTexCoord3fARB(GLenum unit, GLfloat s, GLfloat t, GLfloat r);
void glMultiTexCoord3fvARB(GLenum unit, const GLfloat *v);
void glMultiTexCoord3iARB(GLenum unit, GLint s, GLint t, GLint r);
void glMultiTexCoord3ivARB(GLenum unit, const GLint *v);
void glMultiTexCoord3sARB(GLenum unit, GLshort s, GLshort t, GLshort r);
void glMultiTexCoord3svARB(GLenum unit, const GLshort *v);
void glMultiTexCoord4dARB(GLenum unit, GLdouble s, GLdouble t, GLdouble r, GLdouble q);
void glMultiTexCoord4dvARB(GLenum unit, const GLdouble *v);
void glMultiTexCoord4iARB(GLenum unit, GLint s, GLint t, GLint r, GLint q);
void glMultiTexCoord4ivARB(GLenum unit, const GLint *v);
void glMultiTexCoord4sARB(GLenum unit, GLshort s, GLshort t, GLshort r, GLshort q);
void glMultiTexCoord4svARB(GLenum unit, const GLshort *v);
void glRectd(GLdouble x1, GLdouble y1, GLdouble x2, GLdouble y2);
void glRectdv(const GLdouble *v1, const GLdouble *v2);
void glRectfv(const GLfloat *v1, const GLfloat *v2);
void glRectiv(const GLint *v1, const GLint *v2);
void glRects(GLshort x1, GLshort y1, GLshort x2, GLshort y2);
void glRectsv(const GLshort *v1, const GLshort *v2);

/* integer forms of lights and materials, their queries, transposed matrices and what else took
 * one line */
void glLightiv(GLenum light, GLenum pname, const GLint *params);
void glLightModeliv(GLenum pname, const GLint *params);
void glMateriali(GLenum face, GLenum pname, GLint param);
void glMaterialiv(GLenum face, GLenum pname, const GLint *params);
void glGetMaterialiv(GLenum face, GLenum pname, GLint *params);
void glGetTexGendv(GLenum coord, GLenum pname, GLdouble *params);
void glGetTexGeniv(GLenum coord, GLenum pname, GLint *params);
void glLoadTransposeMatrixd(const GLdouble *m);
void glMultTransposeMatrixf(const GLfloat *m);
void glMultTransposeMatrixd(const GLdouble *m);
void glPixelStoref(GLenum pname, GLfloat value);
void glPointParameteri(GLenum pname, GLint param);
void glPointParameteriv(GLenum pname, const GLint *params);
GLboolean glAreTexturesResident(GLsizei n, const GLuint *textures, GLboolean *residences);

/* the name without a suffix (front.c) */
void glGenerateMipmap(GLenum target);

/* the raster position's forms (front.c): glRasterPos4d and glWindowPos3d's */
void glRasterPos2s(GLshort x, GLshort y);
void glRasterPos2i(GLint x, GLint y);
void glRasterPos2f(GLfloat x, GLfloat y);
void glRasterPos2d(GLdouble x, GLdouble y);
void glRasterPos3s(GLshort x, GLshort y, GLshort z);
void glRasterPos3i(GLint x, GLint y, GLint z);
void glRasterPos3f(GLfloat x, GLfloat y, GLfloat z);
void glRasterPos3d(GLdouble x, GLdouble y, GLdouble z);
void glRasterPos4s(GLshort x, GLshort y, GLshort z, GLshort w);
void glRasterPos4i(GLint x, GLint y, GLint z, GLint w);
void glRasterPos4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w);
void glRasterPos2sv(const GLshort *v);
void glRasterPos2iv(const GLint *v);
void glRasterPos2fv(const GLfloat *v);
void glRasterPos2dv(const GLdouble *v);
void glRasterPos3sv(const GLshort *v);
void glRasterPos3iv(const GLint *v);
void glRasterPos3fv(const GLfloat *v);
void glRasterPos3dv(const GLdouble *v);
void glRasterPos4sv(const GLshort *v);
void glRasterPos4iv(const GLint *v);
void glRasterPos4fv(const GLfloat *v);
void glRasterPos4dv(const GLdouble *v);
void glWindowPos2s(GLshort x, GLshort y);
void glWindowPos2i(GLint x, GLint y);
void glWindowPos2f(GLfloat x, GLfloat y);
void glWindowPos2d(GLdouble x, GLdouble y);
void glWindowPos3s(GLshort x, GLshort y, GLshort z);
void glWindowPos3i(GLint x, GLint y, GLint z);
void glWindowPos3f(GLfloat x, GLfloat y, GLfloat z);
void glWindowPos2sv(const GLshort *v);
void glWindowPos2iv(const GLint *v);
void glWindowPos2fv(const GLfloat *v);
void glWindowPos2dv(const GLdouble *v);
void glWindowPos3sv(const GLshort *v);
void glWindowPos3iv(const GLint *v);
void glWindowPos3fv(const GLfloat *v);
void glWindowPos3dv(const GLdouble *v);

/* evaluators (OpenGL 1.0, section 5.1; front.c, 0.5.25) */
#define GL_AUTO_NORMAL 0x0D80
#ifndef GL_POINT
#define GL_POINT 0x1B00                 /* glEvalMesh's modes */
#define GL_LINE 0x1B01
#define GL_FILL 0x1B02
#endif
#define GL_MAP1_COLOR_4 0x0D90
#define GL_MAP1_NORMAL 0x0D92
#define GL_MAP1_TEXTURE_COORD_1 0x0D93
#define GL_MAP1_TEXTURE_COORD_2 0x0D94
#define GL_MAP1_TEXTURE_COORD_3 0x0D95
#define GL_MAP1_TEXTURE_COORD_4 0x0D96
#define GL_MAP1_VERTEX_3 0x0D97
#define GL_MAP1_VERTEX_4 0x0D98
#define GL_MAP2_COLOR_4 0x0DB0
#define GL_MAP2_NORMAL 0x0DB2
#define GL_MAP2_TEXTURE_COORD_1 0x0DB3
#define GL_MAP2_TEXTURE_COORD_2 0x0DB4
#define GL_MAP2_TEXTURE_COORD_3 0x0DB5
#define GL_MAP2_TEXTURE_COORD_4 0x0DB6
#define GL_MAP2_VERTEX_3 0x0DB7
#define GL_MAP2_VERTEX_4 0x0DB8
void glMap1f(GLenum target, GLfloat u1, GLfloat u2, GLint stride, GLint order, const GLfloat *points);
void glMap1d(GLenum target, GLdouble u1, GLdouble u2, GLint stride, GLint order, const GLdouble *points);
void glMap2f(GLenum target, GLfloat u1, GLfloat u2, GLint ustride, GLint uorder, GLfloat v1, GLfloat v2,
             GLint vstride, GLint vorder, const GLfloat *points);
void glMap2d(GLenum target, GLdouble u1, GLdouble u2, GLint ustride, GLint uorder, GLdouble v1, GLdouble v2,
             GLint vstride, GLint vorder, const GLdouble *points);
void glMapGrid1f(GLint un, GLfloat u1, GLfloat u2);
void glMapGrid1d(GLint un, GLdouble u1, GLdouble u2);
void glMapGrid2f(GLint un, GLfloat u1, GLfloat u2, GLint vn, GLfloat v1, GLfloat v2);
void glMapGrid2d(GLint un, GLdouble u1, GLdouble u2, GLint vn, GLdouble v1, GLdouble v2);
void glEvalCoord1f(GLfloat u);
void glEvalCoord1d(GLdouble u);
void glEvalCoord1fv(const GLfloat *u);
void glEvalCoord1dv(const GLdouble *u);
void glEvalCoord2f(GLfloat u, GLfloat v);
void glEvalCoord2d(GLdouble u, GLdouble v);
void glEvalCoord2fv(const GLfloat *u);
void glEvalCoord2dv(const GLdouble *u);
void glEvalPoint1(GLint i);
void glEvalPoint2(GLint i, GLint j);
void glEvalMesh1(GLenum mode, GLint i1, GLint i2);
void glEvalMesh2(GLenum mode, GLint i1, GLint i2, GLint j1, GLint j2);

/* selection and feedback without hit records: nothing drawn, 0 hits (front.c, 0.5.25) */
#define GL_RENDER 0x1C00
#define GL_FEEDBACK 0x1C01
#define GL_SELECT 0x1C02
void glSelectBuffer(GLsizei size, GLuint *buffer);
void glFeedbackBuffer(GLsizei size, GLenum type, GLfloat *buffer);
GLint glRenderMode(GLenum mode);
void glInitNames(void);
void glPushName(GLuint name);
void glPopName(void);
void glLoadName(GLuint name);
void glPassThrough(GLfloat token);

/* 1D textures as 2D textures one texel high (front.c, 0.5.25) */
void glTexImage1D(GLenum target, GLint level, GLint internal, GLsizei w, GLint border, GLenum format, GLenum type,
                  const GLvoid *pixels);
void glTexSubImage1D(GLenum target, GLint level, GLint xoff, GLsizei w, GLenum format, GLenum type, const GLvoid *pixels);
void glCopyTexImage1D(GLenum target, GLint level, GLenum internal, GLint x, GLint y, GLsizei w, GLint border);
void glCopyTexSubImage1D(GLenum target, GLint level, GLint xoff, GLint x, GLint y, GLsizei w);

#ifdef __cplusplus
}
#endif
#endif
