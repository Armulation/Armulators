/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// Declarations shared by gfx's GL files. device.c creates the device on the caller's context, resources.c
// has buffers, streams, textures and readbacks, and commands.c has programs, passes, state and draws.
//
// GL runs each call as it's made, so there are no command buffers. The CPU writes a stream's bytes into
// memory of its own, and they go to the GL buffer before the commands that read them (gglSync). A turn
// ends at gfxFlush with a fence, and its streams wait for that fence before they're written again.
//
// Naming: the device's functions are gglX, GL's own functions are gl.X (loaded from the caller's
// getProcAddress, the same way armPSX's and armN64's renderers load theirs), and GL's constants are GL_X.

#pragma once

#include "../gfx-backend.h"
#include "../gfx-gl.h"

#include <stddef.h>
#include <stdint.h>

// What armulators-spirv writes next to a shader's SPIR-V (tools/spirv/glsl.cpp describes the layout).
#ifndef ARMULATORS_GLSL_DEFINED
#define ARMULATORS_GLSL_DEFINED
struct ArmulatorsGlsl {
	const char* es;
	const char* desktop;
	const char* layout;
};
#endif

typedef unsigned GLenum;
typedef unsigned GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned GLbitfield;
typedef unsigned char GLboolean;
typedef float GLfloat;
typedef char GLchar;
typedef intptr_t GLintptr;
typedef intptr_t GLsizeiptr;
typedef uint64_t GLuint64;
typedef struct __GLsync* GLsync;
typedef void (*GLDEBUGPROC)(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar* message, const void* user);

enum {
	GL_ZERO = 0, GL_ONE = 1, GL_NONE = 0,
	GL_POINTS = 0x0000, GL_LINES = 0x0001, GL_LINE_STRIP = 0x0003, GL_TRIANGLES = 0x0004, GL_TRIANGLE_STRIP = 0x0005, GL_TRIANGLE_FAN = 0x0006,
	GL_NEVER = 0x0200,
	GL_SRC_COLOR = 0x0300, GL_ONE_MINUS_SRC_COLOR = 0x0301, GL_SRC_ALPHA = 0x0302, GL_ONE_MINUS_SRC_ALPHA = 0x0303, GL_DST_ALPHA = 0x0304,
	GL_ONE_MINUS_DST_ALPHA = 0x0305, GL_DST_COLOR = 0x0306, GL_ONE_MINUS_DST_COLOR = 0x0307, GL_SRC_ALPHA_SATURATE = 0x0308,
	GL_CONSTANT_COLOR = 0x8001, GL_ONE_MINUS_CONSTANT_COLOR = 0x8002, GL_CONSTANT_ALPHA = 0x8003, GL_ONE_MINUS_CONSTANT_ALPHA = 0x8004,
	GL_FUNC_ADD = 0x8006, GL_MIN = 0x8007, GL_MAX = 0x8008, GL_FUNC_SUBTRACT = 0x800A, GL_FUNC_REVERSE_SUBTRACT = 0x800B,
	GL_KEEP = 0x1E00, GL_REPLACE = 0x1E01, GL_INCR = 0x1E02, GL_DECR = 0x1E03, GL_INVERT = 0x150A, GL_INCR_WRAP = 0x8507, GL_DECR_WRAP = 0x8508,
	GL_FRONT = 0x0404, GL_BACK = 0x0405, GL_FRONT_AND_BACK = 0x0408, GL_CW = 0x0900, GL_CCW = 0x0901,
	GL_CULL_FACE = 0x0B44, GL_DEPTH_TEST = 0x0B71, GL_STENCIL_TEST = 0x0B90, GL_DITHER = 0x0BD0, GL_BLEND = 0x0BE2, GL_SCISSOR_TEST = 0x0C11,
	GL_POLYGON_OFFSET_FILL = 0x8037,
	GL_BYTE = 0x1400, GL_UNSIGNED_BYTE = 0x1401, GL_SHORT = 0x1402, GL_UNSIGNED_SHORT = 0x1403, GL_INT = 0x1404, GL_UNSIGNED_INT = 0x1405,
	GL_FLOAT = 0x1406, GL_HALF_FLOAT = 0x140B, GL_UNSIGNED_SHORT_5_6_5 = 0x8363, GL_UNSIGNED_INT_24_8 = 0x84FA,
	GL_FLOAT_32_UNSIGNED_INT_24_8_REV = 0x8DAD,
	GL_DEPTH_COMPONENT = 0x1902, GL_RED = 0x1903, GL_RGB = 0x1907, GL_RGBA = 0x1908, GL_BGRA = 0x80E1, GL_DEPTH_STENCIL = 0x84F9,
	GL_RED_INTEGER = 0x8D94, GL_RG_INTEGER = 0x8228, GL_RGBA_INTEGER = 0x8D99,
	GL_RGBA8 = 0x8058, GL_RGB565 = 0x8D62, GL_R8 = 0x8229, GL_R16UI = 0x8234, GL_R32UI = 0x8236, GL_RG32UI = 0x823C, GL_R32F = 0x822E, GL_RGBA16F = 0x881A,
	GL_DEPTH_COMPONENT24 = 0x81A6, GL_DEPTH_COMPONENT32F = 0x8CAC, GL_DEPTH24_STENCIL8 = 0x88F0, GL_DEPTH32F_STENCIL8 = 0x8CAD,
	GL_BLUE = 0x1905, GL_TEXTURE_SWIZZLE_R = 0x8E42, GL_TEXTURE_SWIZZLE_B = 0x8E44,
	GL_PROGRAM_BINARY_RETRIEVABLE_HINT = 0x8257, GL_PROGRAM_BINARY_LENGTH = 0x8741, GL_NUM_PROGRAM_BINARY_FORMATS = 0x87FE,
	GL_TEXTURE_2D = 0x0DE1, GL_TEXTURE0 = 0x84C0, GL_TEXTURE_MAG_FILTER = 0x2800, GL_TEXTURE_MIN_FILTER = 0x2801,
	GL_TEXTURE_WRAP_S = 0x2802, GL_TEXTURE_WRAP_T = 0x2803, GL_NEAREST = 0x2600, GL_LINEAR = 0x2601, GL_REPEAT = 0x2901,
	GL_CLAMP_TO_EDGE = 0x812F, GL_MIRRORED_REPEAT = 0x8370, GL_TEXTURE_MAX_LEVEL = 0x813D,
	GL_UNPACK_ROW_LENGTH = 0x0CF2, GL_UNPACK_SKIP_ROWS = 0x0CF3, GL_UNPACK_SKIP_PIXELS = 0x0CF4, GL_UNPACK_ALIGNMENT = 0x0CF5,
	GL_PACK_ROW_LENGTH = 0x0D02, GL_PACK_SKIP_ROWS = 0x0D03, GL_PACK_SKIP_PIXELS = 0x0D04, GL_PACK_ALIGNMENT = 0x0D05,
	GL_ARRAY_BUFFER = 0x8892, GL_ELEMENT_ARRAY_BUFFER = 0x8893, GL_PIXEL_PACK_BUFFER = 0x88EB, GL_PIXEL_UNPACK_BUFFER = 0x88EC,
	GL_COPY_READ_BUFFER = 0x8F36, GL_COPY_WRITE_BUFFER = 0x8F37, GL_UNIFORM_BUFFER = 0x8A11, GL_SHADER_STORAGE_BUFFER = 0x90D2,
	GL_STREAM_DRAW = 0x88E0, GL_STREAM_READ = 0x88E1, GL_STATIC_DRAW = 0x88E4, GL_DYNAMIC_DRAW = 0x88E8,
	GL_MAP_READ_BIT = 0x0001, GL_MAP_WRITE_BIT = 0x0002, GL_MAP_PERSISTENT_BIT = 0x0040, GL_MAP_COHERENT_BIT = 0x0080,
	GL_DYNAMIC_STORAGE_BIT = 0x0100,
	GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT = 0x8A34, GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT = 0x90DF,
	GL_FRAMEBUFFER = 0x8D40, GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9, GL_RENDERBUFFER = 0x8D41,
	GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_DEPTH_ATTACHMENT = 0x8D00, GL_DEPTH_STENCIL_ATTACHMENT = 0x821A, GL_FRAMEBUFFER_COMPLETE = 0x8CD5,
	GL_COLOR = 0x1800, GL_DEPTH = 0x1801, GL_STENCIL = 0x1802,
	GL_DEPTH_BUFFER_BIT = 0x0100, GL_STENCIL_BUFFER_BIT = 0x0400, GL_COLOR_BUFFER_BIT = 0x4000,
	GL_FRAGMENT_SHADER = 0x8B30, GL_VERTEX_SHADER = 0x8B31, GL_COMPUTE_SHADER = 0x91B9, GL_COMPILE_STATUS = 0x8B81, GL_LINK_STATUS = 0x8B82,
	GL_COMPLETION_STATUS_KHR = 0x91B1,
	GL_SYNC_GPU_COMMANDS_COMPLETE = 0x9117, GL_SYNC_FLUSH_COMMANDS_BIT = 0x0001, GL_WAIT_FAILED = 0x911D,
	GL_VENDOR = 0x1F00, GL_RENDERER = 0x1F01, GL_VERSION = 0x1F02, GL_EXTENSIONS = 0x1F03, GL_NUM_EXTENSIONS = 0x821D,
	GL_MAJOR_VERSION = 0x821B, GL_MINOR_VERSION = 0x821C, GL_MAX_TEXTURE_SIZE = 0x0D33, GL_MAX_SAMPLES = 0x8D57,
	GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS = 0x90DA,
	GL_TIME_ELAPSED = 0x88BF, GL_TIMESTAMP = 0x8E28, GL_QUERY_COUNTER_BITS = 0x8864, GL_QUERY_RESULT = 0x8866,
	GL_QUERY_RESULT_AVAILABLE = 0x8867, GL_GPU_DISJOINT = 0x8FBB,
	GL_READ_WRITE = 0x88BA, GL_IMPLEMENTATION_COLOR_READ_TYPE = 0x8B9A, GL_IMPLEMENTATION_COLOR_READ_FORMAT = 0x8B9B,
	GL_DEBUG_OUTPUT = 0x92E0, GL_DEBUG_OUTPUT_SYNCHRONOUS = 0x8242, GL_DEBUG_TYPE_ERROR = 0x824C, GL_DEBUG_TYPE_PERFORMANCE = 0x8250,
	GL_DEBUG_SEVERITY_NOTIFICATION = 0x826B,
};
#define GL_INVALID_INDEX 0xFFFFFFFFu
#define GL_TIMEOUT_IGNORED 0xFFFFFFFFFFFFFFFFull
#define GL_ALL_BARRIER_BITS 0xFFFFFFFFu

// The GL functions gfx calls, as return type, name and parameters. GLES 3.0 and GL 3.3 core have them all.
#define GGL_FUNCTIONS(X)                                                                                                       \
	X(GLenum, GetError, (void))                                                                                                \
	X(const unsigned char*, GetString, (GLenum name))                                                                          \
	X(void, GetIntegerv, (GLenum name, GLint* data))                                                                           \
	X(const unsigned char*, GetStringi, (GLenum name, GLuint index))                                                           \
	X(void, Enable, (GLenum cap))                                                                                              \
	X(void, Disable, (GLenum cap))                                                                                             \
	X(void, Flush, (void))                                                                                                     \
	X(void, Finish, (void))                                                                                                    \
	X(void, GenBuffers, (GLsizei n, GLuint* buffers))                                                                          \
	X(void, DeleteBuffers, (GLsizei n, const GLuint* buffers))                                                                 \
	X(void, BindBuffer, (GLenum target, GLuint buffer))                                                                        \
	X(void, BindBufferRange, (GLenum target, GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size))                  \
	X(void, BufferData, (GLenum target, GLsizeiptr size, const void* data, GLenum usage))                                     \
	X(void, BufferSubData, (GLenum target, GLintptr offset, GLsizeiptr size, const void* data))                               \
	X(void, CopyBufferSubData, (GLenum from, GLenum to, GLintptr fromOffset, GLintptr toOffset, GLsizeiptr size))             \
	X(void*, MapBufferRange, (GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access))                          \
	X(GLboolean, UnmapBuffer, (GLenum target))                                                                                 \
	X(void, GenTextures, (GLsizei n, GLuint* textures))                                                                        \
	X(void, DeleteTextures, (GLsizei n, const GLuint* textures))                                                               \
	X(void, BindTexture, (GLenum target, GLuint texture))                                                                      \
	X(void, ActiveTexture, (GLenum unit))                                                                                      \
	X(void, TexImage2D, (GLenum target, GLint level, GLint internal, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void* pixels)) \
	X(void, TexSubImage2D, (GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const void* pixels)) \
	X(void, TexParameteri, (GLenum target, GLenum name, GLint value))                                                          \
	X(void, PixelStorei, (GLenum name, GLint value))                                                                           \
	X(void, GenSamplers, (GLsizei n, GLuint* samplers))                                                                        \
	X(void, DeleteSamplers, (GLsizei n, const GLuint* samplers))                                                               \
	X(void, BindSampler, (GLuint unit, GLuint sampler))                                                                        \
	X(void, SamplerParameteri, (GLuint sampler, GLenum name, GLint value))                                                     \
	X(void, GenRenderbuffers, (GLsizei n, GLuint* renderbuffers))                                                              \
	X(void, DeleteRenderbuffers, (GLsizei n, const GLuint* renderbuffers))                                                     \
	X(void, BindRenderbuffer, (GLenum target, GLuint renderbuffer))                                                            \
	X(void, RenderbufferStorageMultisample, (GLenum target, GLsizei samples, GLenum format, GLsizei width, GLsizei height))   \
	X(void, GenFramebuffers, (GLsizei n, GLuint* framebuffers))                                                                \
	X(void, DeleteFramebuffers, (GLsizei n, const GLuint* framebuffers))                                                       \
	X(void, BindFramebuffer, (GLenum target, GLuint framebuffer))                                                              \
	X(void, FramebufferTexture2D, (GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level))          \
	X(void, FramebufferRenderbuffer, (GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer))      \
	X(GLenum, CheckFramebufferStatus, (GLenum target))                                                                         \
	X(void, DrawBuffers, (GLsizei n, const GLenum* buffers))                                                                   \
	X(void, ReadBuffer, (GLenum source))                                                                                       \
	X(void, BlitFramebuffer, (GLint x0, GLint y0, GLint x1, GLint y1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask, GLenum filter)) \
	X(void, ClearBufferfv, (GLenum buffer, GLint drawbuffer, const GLfloat* value))                                            \
	X(void, ClearBufferuiv, (GLenum buffer, GLint drawbuffer, const GLuint* value))                                            \
	X(void, ClearBufferfi, (GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil))                                   \
	X(void, ClearBufferiv, (GLenum buffer, GLint drawbuffer, const GLint* value))                                              \
	X(void, ReadPixels, (GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void* pixels))           \
	X(GLuint, CreateShader, (GLenum type))                                                                                     \
	X(void, ShaderSource, (GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths))                  \
	X(void, CompileShader, (GLuint shader))                                                                                    \
	X(void, GetShaderiv, (GLuint shader, GLenum name, GLint* value))                                                           \
	X(void, GetShaderInfoLog, (GLuint shader, GLsizei size, GLsizei* length, GLchar* log))                                    \
	X(void, DeleteShader, (GLuint shader))                                                                                     \
	X(GLuint, CreateProgram, (void))                                                                                           \
	X(void, AttachShader, (GLuint program, GLuint shader))                                                                     \
	X(void, LinkProgram, (GLuint program))                                                                                     \
	X(void, GetProgramiv, (GLuint program, GLenum name, GLint* value))                                                         \
	X(void, GetProgramInfoLog, (GLuint program, GLsizei size, GLsizei* length, GLchar* log))                                  \
	X(void, DeleteProgram, (GLuint program))                                                                                   \
	X(void, UseProgram, (GLuint program))                                                                                      \
	X(GLint, GetUniformLocation, (GLuint program, const GLchar* name))                                                         \
	X(void, Uniform1i, (GLint location, GLint value))                                                                          \
	X(void, Uniform2f, (GLint location, GLfloat x, GLfloat y))                                                                 \
	X(GLuint, GetUniformBlockIndex, (GLuint program, const GLchar* name))                                                      \
	X(void, UniformBlockBinding, (GLuint program, GLuint block, GLuint binding))                                               \
	X(void, GenVertexArrays, (GLsizei n, GLuint* arrays))                                                                      \
	X(void, DeleteVertexArrays, (GLsizei n, const GLuint* arrays))                                                             \
	X(void, BindVertexArray, (GLuint array))                                                                                   \
	X(void, VertexAttribPointer, (GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer)) \
	X(void, VertexAttribIPointer, (GLuint index, GLint size, GLenum type, GLsizei stride, const void* pointer))               \
	X(void, EnableVertexAttribArray, (GLuint index))                                                                           \
	X(void, DisableVertexAttribArray, (GLuint index))                                                                          \
	X(void, DrawArrays, (GLenum mode, GLint first, GLsizei count))                                                             \
	X(void, DrawElements, (GLenum mode, GLsizei count, GLenum type, const void* indices))                                      \
	X(void, BlendFuncSeparate, (GLenum colorSrc, GLenum colorDst, GLenum alphaSrc, GLenum alphaDst))                           \
	X(void, BlendEquationSeparate, (GLenum color, GLenum alpha))                                                               \
	X(void, BlendColor, (GLfloat r, GLfloat g, GLfloat b, GLfloat a))                                                          \
	X(void, ColorMask, (GLboolean r, GLboolean g, GLboolean b, GLboolean a))                                                   \
	X(void, DepthMask, (GLboolean flag))                                                                                       \
	X(void, DepthFunc, (GLenum func))                                                                                          \
	X(void, StencilFunc, (GLenum func, GLint reference, GLuint mask))                                                          \
	X(void, StencilOp, (GLenum fail, GLenum depthFail, GLenum pass))                                                           \
	X(void, StencilMask, (GLuint mask))                                                                                        \
	X(void, CullFace, (GLenum mode))                                                                                           \
	X(void, FrontFace, (GLenum mode))                                                                                          \
	X(void, PolygonOffset, (GLfloat factor, GLfloat units))                                                                    \
	X(void, Viewport, (GLint x, GLint y, GLsizei width, GLsizei height))                                                       \
	X(void, Scissor, (GLint x, GLint y, GLsizei width, GLsizei height))                                                        \
	X(GLsync, FenceSync, (GLenum condition, GLbitfield flags))                                                                 \
	X(GLenum, ClientWaitSync, (GLsync sync, GLbitfield flags, GLuint64 timeout))                                               \
	X(void, WaitSync, (GLsync sync, GLbitfield flags, GLuint64 timeout))                                                       \
	X(void, DeleteSync, (GLsync sync))
// The functions a context may lack: storage and compute (GLES 3.1, GL 4.3), texture storage (GL 4.2) and
// framebuffer invalidation (GL 4.3), both also in GLES 3.0, base vertex (GLES 3.2, GL 3.2), persistent
// mapping (GL 4.4, EXT_buffer_storage), KHR_debug, program binaries (GL 4.1, also in GLES 3.0), timer
// queries (GL 3.3, or EXT_disjoint_timer_query on GLES with names ending in EXT) and
// KHR_parallel_shader_compile.
#define GGL_OPTIONAL(X)                                                                                                        \
	X(void, MaxShaderCompilerThreadsKHR, (GLuint count))                                                                       \
	X(void, DispatchCompute, (GLuint x, GLuint y, GLuint z))                                                                   \
	X(void, MemoryBarrier, (GLbitfield barriers))                                                                              \
	X(void, BindImageTexture, (GLuint unit, GLuint texture, GLint level, GLboolean layered, GLint layer, GLenum access, GLenum format)) \
	X(void, TexStorage2D, (GLenum target, GLsizei levels, GLenum format, GLsizei width, GLsizei height))                      \
	X(void, InvalidateFramebuffer, (GLenum target, GLsizei count, const GLenum* attachments))                                 \
	X(void, InvalidateSubFramebuffer, (GLenum target, GLsizei count, const GLenum* attachments, GLint x, GLint y, GLsizei w, GLsizei h)) \
	X(void, DrawElementsBaseVertex, (GLenum mode, GLsizei count, GLenum type, const void* indices, GLint base))                \
	X(void, BufferStorage, (GLenum target, GLsizeiptr size, const void* data, GLbitfield flags))                              \
	X(void, DebugMessageCallback, (GLDEBUGPROC callback, const void* user))                                                   \
	X(void, ProgramParameteri, (GLuint program, GLenum name, GLint value))                                                     \
	X(void, GetProgramBinary, (GLuint program, GLsizei size, GLsizei* length, GLenum* format, void* binary))                  \
	X(void, ProgramBinary, (GLuint program, GLenum format, const void* binary, GLsizei length))                                \
	X(void, GenQueries, (GLsizei n, GLuint* queries))                                                                          \
	X(void, DeleteQueries, (GLsizei n, const GLuint* queries))                                                                 \
	X(void, BeginQuery, (GLenum target, GLuint query))                                                                         \
	X(void, EndQuery, (GLenum target))                                                                                         \
	X(void, GetQueryiv, (GLenum target, GLenum name, GLint* value))                                                            \
	X(void, GetQueryObjectuiv, (GLuint query, GLenum name, GLuint* value))                                                     \
	X(void, GetQueryObjectui64v, (GLuint query, GLenum name, GLuint64* value))                                                 \
	X(void, QueryCounter, (GLuint query, GLenum target))                                                                       \
	X(void, BindVertexBuffer, (GLuint binding, GLuint buffer, GLintptr offset, GLsizei stride))                               \
	X(void, VertexAttribFormat, (GLuint index, GLint size, GLenum type, GLboolean normalized, GLuint offset))                  \
	X(void, VertexAttribIFormat, (GLuint index, GLint size, GLenum type, GLuint offset))                                       \
	X(void, VertexAttribBinding, (GLuint index, GLuint binding))

struct GglFunctions {
#define GGL_POINTER(ret, name, params) ret(*name) params;
	GGL_FUNCTIONS(GGL_POINTER)
	GGL_OPTIONAL(GGL_POINTER)
#undef GGL_POINTER
};

enum {
	// The turns in flight, the smallest stream block, the binding point of the push constants' uniform
	// block, and how many framebuffers are kept for passes.
	GGL_TURNS = 3,
	GGL_STREAM_MIN = 256 * 1024,
	GGL_STREAM_QUIET = 120,
	GGL_PUSH_BINDING = GFX_BINDINGS_MAX,
	GGL_FRAMEBUFFERS = 16,
	// How many different driver debug messages are tracked (by their text), and how often each is logged.
	GGL_MESSAGES = 64,
	GGL_REPEATS = 3,
};

#define GGL_LINK(list, item)       \
	do {                           \
		(item)->prev = NULL;       \
		(item)->next = (list);     \
		if (list) {                \
			(list)->prev = (item); \
		}                          \
		(list) = (item);           \
	} while (0)
#define GGL_UNLINK(list, item)                 \
	do {                                       \
		if ((item)->prev) {                    \
			(item)->prev->next = (item)->next; \
		} else {                               \
			(list) = (item)->next;             \
		}                                      \
		if ((item)->next) {                    \
			(item)->next->prev = (item)->prev; \
		}                                      \
	} while (0)

struct GglBuf {
	GLuint name;
	size_t size;
	unsigned usage;
	enum GfxMemory memory;
	// A shared buffer's memory: either persistently mapped, or the CPU's own memory, sent before each use.
	void* mapped;
	bool persistent;
	// For a stream block: the bytes the CPU has written, and how many of them have gone to GL.
	bool stream;
	uint8_t* bytes;
	size_t used, sent;
	// Without persistent mapping, each send's bytes go to a GL buffer of their own, which gets its storage
	// along with them (start to end in the block) and is never written while a draw may read it. The
	// buffers are kept for later turns.
	struct GglSegment {
		size_t start, end;
		GLuint name;
	}* segments;
	int segmentCount, segmentRoom;
	struct GglBuf *prev, *next;
};

struct GglTex {
	GLuint name, renderbuffer;
	int width, height, samples;
	enum GfxFormat format;
	unsigned usage;
	// wrapped: another context's texture (gfxGlWrap, gfxGlWrapTarget), never deleted here. swizzled: BGRA8
	// kept in the byte order it came in, with red and blue swapped as it's sampled. That's only for a
	// texture that's only sampled, since nothing draws into it as RGBA.
	bool wrapped, swizzled;
	// bottomUp: GL shows it bottom row first, so it's drawn into upside down (gfxGlScreen, gfxGlWrapTarget).
	// given: a whole framebuffer of the context's (gfxGlScreen), where name is the framebuffer, 0 for the
	// window's.
	bool bottomUp, given;
	// A framebuffer with only this texture attached, for copies, clears and readbacks.
	GLuint framebuffer;
	// Set to the device's flushes + 1 when a draw samples it, so it equals that if a draw sampled it since
	// the last flush.
	unsigned sampled;
	struct GglTex *prev, *next;
};

// A timer's times, in a ring of GFX_TIMES starting at first. Each one takes two timestamp queries, or
// one time-elapsed query when there are no timestamps.
struct GglTimer {
	GLuint queries[2 * GFX_TIMES];
	int first, count;
	bool running;
	struct GglTimer *prev, *next;
};

// A program linked for one set of specialization constants. name is 0 if it didn't link. pending means
// it's being linked in the background (gfxPrepare) and isn't known to be done yet. In that case key names
// its cache file, so its binary can be saved once it is.
struct GglLinked {
	uint32_t specs[GFX_SPECS_MAX];
	GLuint name;
	bool pending;
	uint64_t key;
	// The location of its gfx_flip uniform (-1 if it has none) and the value it's set to (see
	// armulators-spirv's glsl.cpp).
	GLint flipAt;
	float flip[2];
};

struct GglProg {
	bool compute;
	// The GLSL of its shaders: vertex and fragment, or compute alone.
	const struct ArmulatorsGlsl* glsl[2];
	enum GfxBindingType bindings[GFX_BINDINGS_MAX];
	int constantBytes, specs;
	// From its layout: whether it has push constants, and each specialization constant's type ('u', 'i',
	// 'b', 'f').
	bool push;
	char specTypes[GFX_SPECS_MAX];
	char name[64];
	struct GglLinked* linked;
	int linkedCount;
	// A hash table of the linked programs, keyed by their constants. It holds index + 1, uses open
	// addressing, and indexSize is a power of two at least twice linkedCount. last is the one found last.
	// This lets a draw find its program without going through them all, which matters because a
	// renderer's combiner has one for each mode it draws.
	int* index;
	int indexSize, last;
	struct GglProg *prev, *next;
};

struct GglReadback {
	GLuint pack;
	size_t size, got;
	uint8_t* data;
	GLsync fence;
	// How the data came back, for turning it into the texture's bytes: the texture's format, the pixel
	// count, and whether the bytes are used as they are (a buffer's, or a texture read in its own layout).
	enum GfxFormat format;
	int pixels;
	bool fromBuffer, asStored, ready, swizzled;
	struct GglReadback *prev, *next;
};

struct GglFramebuffer {
	GLuint name;
	struct GglTex* colors[GFX_TARGETS_MAX];
	struct GglTex* depth;
	unsigned used;
};

struct GglTurn {
	struct GglBuf** blocks;
	int blockCount, current;
	GLsync fence;
	// How many turns in a row it used less than a quarter of its blocks' room. At GGL_STREAM_QUIET the blocks
	// are freed.
	int quiet;
};

struct GglDev {
	GfxDevice base;
	struct GglFunctions gl;
	struct GfxGlOptions options;
	bool es, compute, baseVertex, bufferStorage;
	// Whether GLES reads each integer format in its own layout (0: not asked yet, 1: yes, 2: no).
	uint8_t readsAsStored[GFX_FORMATS];
	int version;
	GLint uniformAlign, storageAlign;
	// The driver's debug messages (options.debug): how many were errors, each text seen (by its hash) with
	// its count, and how many repeats weren't logged.
	int debugErrors;
	struct {
		uint32_t hash, count;
	} messages[GGL_MESSAGES];
	int messagesHidden;
	size_t used;
	// Where linked programs are kept (empty for nowhere), and how many were loaded from there.
	char cacheDirectory[4096];
	bool binaries;
	// Whether the driver can compile and link in the background (KHR_parallel_shader_compile) for
	// gfxPrepare. Its threads are only asked for at the first gfxPrepare, because a driver may keep them
	// as long as the display.
	bool parallel, parallelAsked;
	int programsLoaded;

	struct GglBuf* buffers;
	struct GglTex* textures;
	struct GglProg* programs;
	struct GglReadback* readbacks;
	struct GglTimer* timers;
	// Timer queries: none, time elapsed only (with the timer running one), or timestamps.
	enum { GGL_TIMERS_NONE, GGL_TIMERS_ELAPSED, GGL_TIMERS_STAMPS } timerKind;
	struct GglTimer* elapsedRunning;
	struct GglFramebuffer framebuffers[GGL_FRAMEBUFFERS];
	unsigned framebufferUse;
	GLuint samplers[2][3][3];
	GLuint vertexArray;

	struct GglTurn turns[GGL_TURNS];
	int turn;
	// The number of glFlush calls made, to tell what has happened since the last one (GglTex's sampled).
	unsigned flushes;

	// The open pass: its framebuffer, size and targets. passFlip is set when GL shows the target bottom row
	// first.
	bool passOpen, passFlip;
	GLuint passFramebuffer;
	int passWidth, passHeight;
	struct GfxPass pass;
	// The part of the targets the pass works in (GfxPass.area: x, y, width, height), and whether that's
	// less than all of them.
	int passArea[4];
	bool passPart;

	// What the next draws use.
	struct GglProg* program;
	struct GfxState state;
	uint8_t constants[GFX_CONSTANTS_MAX];
	struct {
		GfxRef ref;
		size_t size;
		struct GglTex* texture;
		struct GfxSampler sampler;
	} slots[GFX_BINDINGS_MAX];
	GfxRef vertices, indices;
	bool wideIndices;
	float blendColor[4];
	int stencilReference;
	float depthBias[2];
	GLint viewport[4], scissor[4];
	unsigned enabledAttributes;
	// What GL has bound, so a draw only binds what changed. 0 means not known, and so does -1 for the
	// active unit. It covers each unit's texture and sampler, and the range at each uniform and storage
	// binding point, the push constants' included. Entries are forgotten when gfx frees what's bound, and
	// by gfxGlForget.
	GLuint unitTexture[GFX_BINDINGS_MAX], unitSampler[GFX_BINDINGS_MAX];
	int activeUnit;
	struct GglRange {
		GLenum target;
		GLuint buffer;
		GLintptr offset;
		GLsizeiptr size;
	} ranges[GFX_BINDINGS_MAX + 1];
	// Vertex attribute binding (GLES 3.1, GL 4.3). The attribute formats are set once for a state's layout,
	// and a draw's vertices are then a single buffer binding. formatsSet and the buffer and offset record
	// what's set.
	bool vertexBinding, formatsSet;
	uint16_t formatStride;
	struct GfxVertexAttribute formats[GFX_ATTRIBUTES_MAX];
	GLuint vertexBuffer;
	GLintptr vertexOffset;
	// The fixed state GL has, so it's only set again when it changes. appliedValid goes false after a clear
	// or copy changes the masks or scissor. Also the program GL is using, and where the push constants are
	// in the stream once they've been sent.
	struct GfxState applied;
	bool appliedValid;
	GLuint usedProgram;
	GfxRef pushRef;
	bool pushSent;

	struct GglTex* screen;
	// What a texture binding with no texture samples: zeros, as on Vulkan.
	struct GglTex* dummy;
};

#define GGL(device) ((struct GglDev*) (device))
#define GGL_BUF(buffer) ((struct GglBuf*) (buffer))
#define GGL_TEX(texture) ((struct GglTex*) (texture))

// A format as GL has it: the internal format, and the format and type its pixels are uploaded as. BGRA8
// goes up as RGBA after red and blue are swapped, since GLES has no format for it.
struct GglFormat {
	GLenum internal, format, type;
	bool integer;
};
struct GglFormat gglFormat(enum GfxFormat format);

// device.c
bool gglHas(struct GglDev* d, const char* extension);
// resources.c
void gglSync(struct GglDev* d);
void gglTurnsFree(struct GglDev* d);
void gglTextureFree(struct GglDev* d, struct GglTex* t);
void gglBufferFree(struct GglDev* d, struct GglBuf* b);
void gglReadbackFree(struct GglDev* d, struct GglReadback* r);
GLuint gglTextureFramebuffer(struct GglDev* d, struct GglTex* t);
void gglSendShared(struct GglDev* d, struct GglBuf* b);
struct GfxMemoryUse gglMemoryUse(GfxDevice* device);
GfxBuffer* gglCreateBuffer(GfxDevice* device, const struct GfxBufferInfo* info);
void gglDestroyBuffer(GfxDevice* device, GfxBuffer* buffer);
void* gglMapBuffer(GfxDevice* device, GfxBuffer* buffer);
void gglUpdateBuffer(GfxDevice* device, GfxBuffer* buffer, size_t offset, const void* data, size_t size);
void* gglStream(GfxDevice* device, size_t size, size_t align, GfxRef* ref);
void gglCopyBuffer(GfxDevice* device, GfxRef to, GfxRef from, size_t size);
GfxTexture* gglCreateTexture(GfxDevice* device, const struct GfxTextureInfo* info);
void gglDestroyTexture(GfxDevice* device, GfxTexture* texture);
void gglUploadTexture(GfxDevice* device, GfxTexture* texture, int x, int y, int width, int height, const void* pixels, size_t pitch);
void gglCopyTexture(GfxDevice* device, GfxTexture* to, int toX, int toY, GfxTexture* from, int fromX, int fromY, int width, int height);
void gglBlitTexture(GfxDevice* device, GfxTexture* to, const int toRect[4], GfxTexture* from, const int fromRect[4], enum GfxFilter filter);
void gglResolveTexture(GfxDevice* device, GfxTexture* to, GfxTexture* from, int x, int y, int width, int height);
void gglClearTexture(GfxDevice* device, GfxTexture* texture, const float value[4]);
GfxReadback* gglCreateReadback(GfxDevice* device, size_t size);
void gglDestroyReadback(GfxDevice* device, GfxReadback* readback);
void gglReadTexture(GfxDevice* device, GfxReadback* readback, GfxTexture* texture, int x, int y, int width, int height);
void gglReadBuffer(GfxDevice* device, GfxReadback* readback, GfxRef ref, size_t size);
const void* gglReadbackWait(GfxDevice* device, GfxReadback* readback);
GfxTimer* gglCreateTimer(GfxDevice* device);
void gglTimerFree(struct GglDev* d, struct GglTimer* t);
void gglDestroyTimer(GfxDevice* device, GfxTimer* timer);
void gglTimerStart(GfxDevice* device, GfxTimer* timer);
void gglTimerStop(GfxDevice* device, GfxTimer* timer);
bool gglTimerTake(GfxDevice* device, GfxTimer* timer, uint64_t* nanoseconds);
void gglFlush(GfxDevice* device);
void gglFinish(GfxDevice* device);
// commands.c
void gglProgramFree(struct GglDev* d, struct GglProg* p);
void gglPassRestore(struct GglDev* d);
// Returns the GL buffer that holds a buffer's byte at offset, and sets at to the offset in it. That's the
// buffer's own, or for a stream block without persistent mapping, the buffer of the send it went in.
GLuint gglBufferAt(const struct GglBuf* b, size_t offset, GLintptr* at);
// Resolves a rectangle of a multisampled texture into another, for a pass's resolve and gfxResolveTexture.
void gglResolveRect(struct GglDev* d, struct GglTex* to, struct GglTex* from, const int rect[4]);
// Call after something (an upload) binds a texture to GL_TEXTURE_2D on the active unit, so the units'
// bindings are known again.
void gglTextureBound(struct GglDev* d, GLuint name);
// Forgets what GL has bound: all of it, or what a texture or buffer that's being deleted is bound to.
void gglBindingsForget(struct GglDev* d);
void gglBindingsForgetTexture(struct GglDev* d, GLuint name);
void gglBindingsForgetBuffer(struct GglDev* d, GLuint name);
void gglRefsForget(struct GglDev* d, const struct GglBuf* b);
void gglFramebuffersForget(struct GglDev* d, struct GglTex* t);
void gglFramebuffersFree(struct GglDev* d);
GfxProgram* gglCreateProgram(GfxDevice* device, const struct GfxProgramInfo* info);
void gglDestroyProgram(GfxDevice* device, GfxProgram* program);
void gglPrepare(GfxDevice* device, GfxProgram* program, const struct GfxState* state, const struct GfxLayout* layout);
bool gglPrepared(GfxDevice* device, GfxProgram* program, const struct GfxState* state, const struct GfxLayout* layout);
void gglBeginPass(GfxDevice* device, const struct GfxPass* pass);
void gglEndPass(GfxDevice* device);
void gglViewport(GfxDevice* device, float x, float y, float width, float height);
void gglScissor(GfxDevice* device, int x, int y, int width, int height);
void gglBlendColor(GfxDevice* device, const float color[4]);
void gglStencilReference(GfxDevice* device, int reference);
void gglDepthBias(GfxDevice* device, float constant, float slope);
void gglClearRect(GfxDevice* device, int target, int x, int y, int width, int height, const float value[4]);
void gglUse(GfxDevice* device, GfxProgram* program, const struct GfxState* state);
void gglConstants(GfxDevice* device, const void* data, int size);
void gglBindBuffer(GfxDevice* device, int binding, GfxRef ref, size_t size);
void gglBindTexture(GfxDevice* device, int binding, GfxTexture* texture, struct GfxSampler sampler);
void gglBindStorageTexture(GfxDevice* device, int binding, GfxTexture* texture);
void gglBindVertices(GfxDevice* device, GfxRef ref);
void gglBindIndices(GfxDevice* device, GfxRef ref, bool wide);
void gglDraw(GfxDevice* device, int vertices, int first);
void gglDrawIndexed(GfxDevice* device, int indices, int first, int vertexOffset);
void gglDispatch(GfxDevice* device, int x, int y, int z);
