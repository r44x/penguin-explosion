/* The OpenGL 4.5 core functions and constants the renderer uses, loaded at run time through
   SDL_GL_GetProcAddress (no system GL headers or loader library). Values are from the public
   OpenGL registry (gl.xml). */
#ifndef PEN_GPU_GL_H
#define PEN_GPU_GL_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#define PEN_GLAPI __stdcall
#else
#define PEN_GLAPI
#endif

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef float GLfloat;
typedef double GLdouble;
typedef char GLchar;
typedef unsigned char GLubyte;
typedef ptrdiff_t GLintptr;
typedef ptrdiff_t GLsizeiptr;
typedef uint64_t GLuint64;
typedef struct __GLsync *GLsync;
typedef void (PEN_GLAPI *GLDEBUGPROC)(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length,
                                      const GLchar *message, const void *user);

#define GL_FALSE 0
#define GL_SYNC_GPU_COMMANDS_COMPLETE 0x9117
#define GL_SYNC_FLUSH_COMMANDS_BIT 0x00000001
#define GL_TIMEOUT_EXPIRED 0x911B
#define GL_TRUE 1
#define GL_NONE 0
#define GL_ZERO 0
#define GL_ONE 1
#define GL_POINTS 0x0000
#define GL_LINES 0x0001
#define GL_LINE_LOOP 0x0002
#define GL_LINE_STRIP 0x0003
#define GL_TRIANGLES 0x0004
#define GL_TRIANGLE_STRIP 0x0005
#define GL_TRIANGLE_FAN 0x0006
#define GL_NEVER 0x0200
#define GL_LESS 0x0201
#define GL_EQUAL 0x0202
#define GL_LEQUAL 0x0203
#define GL_GREATER 0x0204
#define GL_NOTEQUAL 0x0205
#define GL_GEQUAL 0x0206
#define GL_ALWAYS 0x0207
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
#define GL_MIN 0x8007
#define GL_MAX 0x8008
#define GL_FUNC_SUBTRACT 0x800A
#define GL_FUNC_REVERSE_SUBTRACT 0x800B
#define GL_FRONT 0x0404
#define GL_BACK 0x0405
#define GL_FRONT_AND_BACK 0x0408
#define GL_CW 0x0900
#define GL_CCW 0x0901
#define GL_CULL_FACE 0x0B44
#define GL_DEPTH_TEST 0x0B71
#define GL_STENCIL_TEST 0x0B90
#define GL_BLEND 0x0BE2
#define GL_SCISSOR_TEST 0x0C11
#define GL_DEPTH_CLAMP 0x864F
#define GL_PRIMITIVE_RESTART 0x8F9D
#define GL_FRAMEBUFFER_SRGB 0x8DB9
#define GL_KEEP 0x1E00
#define GL_REPLACE 0x1E01
#define GL_INCR 0x1E02
#define GL_DECR 0x1E03
#define GL_INVERT 0x150A
#define GL_INCR_WRAP 0x8507
#define GL_DECR_WRAP 0x8508
#define GL_BYTE 0x1400
#define GL_UNSIGNED_BYTE 0x1401
#define GL_SHORT 0x1402
#define GL_UNSIGNED_SHORT 0x1403
#define GL_INT 0x1404
#define GL_UNSIGNED_INT 0x1405
#define GL_FLOAT 0x1406
#define GL_HALF_FLOAT 0x140B
#define GL_RED 0x1903
#define GL_RG 0x8227
#define GL_RGB 0x1907
#define GL_RGBA 0x1908
#define GL_BGRA 0x80E1
#define GL_DEPTH_COMPONENT 0x1902
#define GL_DEPTH_STENCIL 0x84F9
#define GL_UNSIGNED_INT_24_8 0x84FA
#define GL_FLOAT_32_UNSIGNED_INT_24_8_REV 0x8DAD
#define GL_R8 0x8229
#define GL_RG8 0x822B
#define GL_RGBA8 0x8058
#define GL_SRGB8_ALPHA8 0x8C43
#define GL_RGBA16F 0x881A
#define GL_RGBA32F 0x8814
#define GL_R32F 0x822E
#define GL_RG32F 0x8230
#define GL_R16F 0x822D
#define GL_RG16F 0x822F
#define GL_RGB10_A2 0x8059
#define GL_R11F_G11F_B10F 0x8C3A
#define GL_DEPTH_COMPONENT16 0x81A5
#define GL_DEPTH_COMPONENT24 0x81A6
#define GL_DEPTH_COMPONENT32F 0x8CAC
#define GL_DEPTH24_STENCIL8 0x88F0
#define GL_DEPTH32F_STENCIL8 0x8CAD
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#define GL_TEXTURE_1D 0x0DE0
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_3D 0x806F
#define GL_TEXTURE_2D_ARRAY 0x8C1A
#define GL_TEXTURE_CUBE_MAP 0x8513
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_TEXTURE_WRAP_R 0x8072
#define GL_TEXTURE_MAX_LEVEL 0x813D
#define GL_TEXTURE_BASE_LEVEL 0x813C
#define GL_TEXTURE_SWIZZLE_RGBA 0x8E46
#define GL_TEXTURE_MAX_ANISOTROPY 0x84FE
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_NEAREST_MIPMAP_NEAREST 0x2700
#define GL_LINEAR_MIPMAP_NEAREST 0x2701
#define GL_NEAREST_MIPMAP_LINEAR 0x2702
#define GL_LINEAR_MIPMAP_LINEAR 0x2703
#define GL_REPEAT 0x2901
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_CLAMP_TO_BORDER 0x812D
#define GL_MIRRORED_REPEAT 0x8370
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#define GL_PACK_ALIGNMENT 0x0D05
#define GL_COLOR 0x1800
#define GL_DEPTH 0x1801
#define GL_STENCIL 0x1802
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_DEPTH_BUFFER_BIT 0x00000100
#define GL_STENCIL_BUFFER_BIT 0x00000400
#define GL_FRAMEBUFFER 0x8D40
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_ATTACHMENT 0x8D00
#define GL_STENCIL_ATTACHMENT 0x8D20
#define GL_DEPTH_STENCIL_ATTACHMENT 0x821A
#define GL_ARRAY_BUFFER 0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_UNIFORM_BUFFER 0x8A11
#define GL_SHADER_STORAGE_BUFFER 0x90D2
#define GL_MAP_WRITE_BIT 0x0002
#define GL_MAP_PERSISTENT_BIT 0x0040
#define GL_MAP_COHERENT_BIT 0x0080
#define GL_DYNAMIC_STORAGE_BIT 0x0100
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_GEOMETRY_SHADER 0x8DD9
#define GL_TESS_CONTROL_SHADER 0x8E88
#define GL_TESS_EVALUATION_SHADER 0x8E87
#define GL_COMPUTE_SHADER 0x91B9
#define GL_VERTEX_SHADER_BIT 0x00000001
#define GL_FRAGMENT_SHADER_BIT 0x00000002
#define GL_GEOMETRY_SHADER_BIT 0x00000004
#define GL_TESS_CONTROL_SHADER_BIT 0x00000008
#define GL_TESS_EVALUATION_SHADER_BIT 0x00000010
#define GL_LINK_STATUS 0x8B82
#define GL_INFO_LOG_LENGTH 0x8B84
#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_LOWER_LEFT 0x8CA1
#define GL_UPPER_LEFT 0x8CA2
#define GL_NEGATIVE_ONE_TO_ONE 0x935E
#define GL_ZERO_TO_ONE 0x935F
#define GL_DEBUG_OUTPUT 0x92E0
#define GL_DEBUG_OUTPUT_SYNCHRONOUS 0x8242
#define GL_DEBUG_SEVERITY_HIGH 0x9146
#define GL_DEBUG_SEVERITY_MEDIUM 0x9147
#define GL_ALL_BARRIER_BITS 0xFFFFFFFF
#define GL_RED_INTEGER 0x8D94
#define GL_RG_INTEGER 0x8228
#define GL_RGBA_INTEGER 0x8D99
#define GL_R8UI 0x8232
#define GL_RG8UI 0x8238
#define GL_RGBA8UI 0x8D7C
#define GL_R16UI 0x8234
#define GL_R32UI 0x8236
#define GL_RGB565 0x8D62
#define GL_RGBA4 0x8056
#define GL_RGB5_A1 0x8057
#define GL_UNSIGNED_SHORT_5_6_5 0x8363
#define GL_UNSIGNED_SHORT_4_4_4_4 0x8033
#define GL_UNSIGNED_SHORT_5_5_5_1 0x8034
#define GL_UNSIGNED_INT_2_10_10_10_REV 0x8368
#define GL_UNSIGNED_INT_10F_11F_11F_REV 0x8C3B
#define GL_RGB16F 0x881B
#define GL_RGB32F 0x8815
#define GL_LINES_ADJACENCY 0x000A
#define GL_QUADS 0x0007

/* name, return type, parameters */
#define PEN_GL_FUNCS(X)                                                                                         \
    X(glGetString, const GLubyte *, (GLenum name))                                                              \
    X(glGetIntegerv, void, (GLenum pname, GLint *data))                                                         \
    X(glIsEnabled, GLboolean, (GLenum cap))                                                                     \
    X(glGetBooleani_v, void, (GLenum target, GLuint index, GLboolean *data))                                    \
    X(glGetError, GLenum, (void))                                                                               \
    X(glEnable, void, (GLenum cap))                                                                             \
    X(glDisable, void, (GLenum cap))                                                                            \
    X(glEnablei, void, (GLenum cap, GLuint index))                                                              \
    X(glDisablei, void, (GLenum cap, GLuint index))                                                             \
    X(glViewportIndexedf, void, (GLuint index, GLfloat x, GLfloat y, GLfloat w, GLfloat h))                     \
    X(glScissorIndexed, void, (GLuint index, GLint x, GLint y, GLsizei w, GLsizei h))                           \
    X(glDepthRangeIndexed, void, (GLuint index, GLdouble n, GLdouble f))                                        \
    X(glClipControl, void, (GLenum origin, GLenum depth))                                                       \
    X(glFinish, void, (void))                                                                                   \
    X(glFlush, void, (void))                                                                                    \
    X(glFenceSync, GLsync, (GLenum condition, GLbitfield flags))                                                \
    X(glClientWaitSync, GLenum, (GLsync sync, GLbitfield flags, GLuint64 timeout))                              \
    X(glDeleteSync, void, (GLsync sync))                                                                        \
    X(glPixelStorei, void, (GLenum pname, GLint param))                                                         \
    X(glMemoryBarrier, void, (GLbitfield barriers))                                                             \
    X(glDebugMessageCallback, void, (GLDEBUGPROC cb, const void *user))                                         \
    X(glCreateTextures, void, (GLenum target, GLsizei n, GLuint *textures))                                     \
    X(glDeleteTextures, void, (GLsizei n, const GLuint *textures))                                              \
    X(glTextureStorage1D, void, (GLuint tex, GLsizei levels, GLenum fmt, GLsizei w))                    \
    X(glTextureSubImage1D, void, (GLuint tex, GLint level, GLint x, GLsizei w, GLenum fmt, GLenum type, const void *p)) \
    X(glTextureStorage2D, void, (GLuint tex, GLsizei levels, GLenum fmt, GLsizei w, GLsizei h))                 \
    X(glTextureStorage3D, void, (GLuint tex, GLsizei levels, GLenum fmt, GLsizei w, GLsizei h, GLsizei d))      \
    X(glTextureSubImage2D, void, (GLuint tex, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, const void *p)) \
    X(glTextureSubImage3D, void, (GLuint tex, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d, GLenum fmt, GLenum type, const void *p)) \
    X(glCompressedTextureSubImage2D, void, (GLuint tex, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLsizei size, const void *p)) \
    X(glTextureParameteri, void, (GLuint tex, GLenum pname, GLint param))                                       \
    X(glTextureParameteriv, void, (GLuint tex, GLenum pname, const GLint *params))                              \
    X(glGetTextureImage, void, (GLuint tex, GLint level, GLenum fmt, GLenum type, GLsizei size, void *p)) \
    X(glGetTextureSubImage, void, (GLuint tex, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d, GLenum fmt, GLenum type, GLsizei size, void *p)) \
    X(glBindTextureUnit, void, (GLuint unit, GLuint tex))                                                       \
    X(glCreateSamplers, void, (GLsizei n, GLuint *samplers))                                                    \
    X(glDeleteSamplers, void, (GLsizei n, const GLuint *samplers))                                              \
    X(glSamplerParameteri, void, (GLuint s, GLenum pname, GLint param))                                         \
    X(glSamplerParameterf, void, (GLuint s, GLenum pname, GLfloat param))                                       \
    X(glBindSampler, void, (GLuint unit, GLuint s))                                                             \
    X(glCreateFramebuffers, void, (GLsizei n, GLuint *fbs))                                                     \
    X(glDeleteFramebuffers, void, (GLsizei n, const GLuint *fbs))                                               \
    X(glNamedFramebufferTexture, void, (GLuint fb, GLenum attachment, GLuint tex, GLint level))                 \
    X(glNamedFramebufferTextureLayer, void, (GLuint fb, GLenum attachment, GLuint tex, GLint level, GLint layer)) \
    X(glNamedFramebufferDrawBuffers, void, (GLuint fb, GLsizei n, const GLenum *bufs))                          \
    X(glCheckNamedFramebufferStatus, GLenum, (GLuint fb, GLenum target))                                        \
    X(glBindFramebuffer, void, (GLenum target, GLuint fb))                                                      \
    X(glBlitNamedFramebuffer, void, (GLuint src, GLuint dst, GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter)) \
    X(glClearNamedFramebufferfv, void, (GLuint fb, GLenum buffer, GLint drawbuffer, const GLfloat *value))      \
    X(glClearNamedFramebufferfi, void, (GLuint fb, GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil)) \
    X(glCreateBuffers, void, (GLsizei n, GLuint *buffers))                                                      \
    X(glDeleteBuffers, void, (GLsizei n, const GLuint *buffers))                                                \
    X(glNamedBufferStorage, void, (GLuint buf, GLsizeiptr size, const void *data, GLbitfield flags))            \
    X(glNamedBufferSubData, void, (GLuint buf, GLintptr off, GLsizeiptr size, const void *data))                \
    X(glMapNamedBufferRange, void *, (GLuint buf, GLintptr off, GLsizeiptr len, GLbitfield access))             \
    X(glBindBufferRange, void, (GLenum target, GLuint index, GLuint buf, GLintptr off, GLsizeiptr size))        \
    X(glCreateVertexArrays, void, (GLsizei n, GLuint *arrays))                                                  \
    X(glBindVertexArray, void, (GLuint vao))                                                                    \
    X(glEnableVertexArrayAttrib, void, (GLuint vao, GLuint index))                                              \
    X(glDisableVertexArrayAttrib, void, (GLuint vao, GLuint index))                                             \
    X(glVertexArrayAttribFormat, void, (GLuint vao, GLuint index, GLint size, GLenum type, GLboolean norm, GLuint off)) \
    X(glVertexArrayAttribIFormat, void, (GLuint vao, GLuint index, GLint size, GLenum type, GLuint off))        \
    X(glVertexArrayAttribBinding, void, (GLuint vao, GLuint index, GLuint binding))                             \
    X(glVertexArrayVertexBuffer, void, (GLuint vao, GLuint binding, GLuint buf, GLintptr off, GLsizei stride))  \
    X(glVertexArrayBindingDivisor, void, (GLuint vao, GLuint binding, GLuint divisor))                          \
    X(glVertexArrayElementBuffer, void, (GLuint vao, GLuint buf))                                               \
    X(glDrawArraysInstancedBaseInstance, void, (GLenum mode, GLint first, GLsizei count, GLsizei inst, GLuint base)) \
    X(glDrawElementsInstancedBaseVertexBaseInstance, void, (GLenum mode, GLsizei count, GLenum type, const void *idx, GLsizei inst, GLint basevertex, GLuint baseinst)) \
    X(glPrimitiveRestartIndex, void, (GLuint index))                                                            \
    X(glCreateShaderProgramv, GLuint, (GLenum type, GLsizei count, const GLchar *const *strings))               \
    X(glDeleteProgram, void, (GLuint prog))                                                                     \
    X(glGetProgramiv, void, (GLuint prog, GLenum pname, GLint *params))                                         \
    X(glGetProgramInfoLog, void, (GLuint prog, GLsizei max, GLsizei *len, GLchar *log))                         \
    X(glCreateProgramPipelines, void, (GLsizei n, GLuint *pipes))                                               \
    X(glBindProgramPipeline, void, (GLuint pipe))                                                               \
    X(glUseProgramStages, void, (GLuint pipe, GLbitfield stages, GLuint prog))                                  \
    X(glProgramUniform1i, void, (GLuint prog, GLint location, GLint v0))                                        \
    X(glProgramUniform4f, void, (GLuint prog, GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3))   \
    X(glReadPixels, void, (GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *data))      \
    X(glBlendFuncSeparatei, void, (GLuint buf, GLenum srgb, GLenum drgb, GLenum sa, GLenum da))                 \
    X(glBlendEquationSeparatei, void, (GLuint buf, GLenum mrgb, GLenum ma))                                     \
    X(glBlendColor, void, (GLfloat r, GLfloat g, GLfloat b, GLfloat a))                                         \
    X(glColorMaski, void, (GLuint buf, GLboolean r, GLboolean g, GLboolean b, GLboolean a))                     \
    X(glDepthFunc, void, (GLenum func))                                                                         \
    X(glDepthMask, void, (GLboolean flag))                                                                      \
    X(glStencilFuncSeparate, void, (GLenum face, GLenum func, GLint ref, GLuint mask))                           \
    X(glStencilOpSeparate, void, (GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass))                     \
    X(glStencilMaskSeparate, void, (GLenum face, GLuint mask))                                                  \
    X(glCullFace, void, (GLenum mode))                                                                          \
    X(glFrontFace, void, (GLenum mode))

#define PEN_GL_DECLARE(name, ret, params) typedef ret(PEN_GLAPI *pfn_##name) params; extern pfn_##name pen_##name;
PEN_GL_FUNCS(PEN_GL_DECLARE)
#undef PEN_GL_DECLARE

typedef void (*gl_proc)(void);

/* Loads every function through the given resolver; returns the name of the first missing one, or NULL. */
const char *gl_load(gl_proc (*resolve)(const char *name));

#endif
