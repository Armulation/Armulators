/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// gfx is Arqulators' graphics layer: one C interface that renderers draw through, over the GPU's own
// API (Vulkan in gfx/vk, GL later), much as Ryubing's renderers sit on its GAL. A renderer creates
// buffers, textures and programs (SPIR-V from arqulators_spirv()), and records passes that draw into
// textures, compute dispatches, copies and readbacks. The device turns these into the API's own work and
// keeps barriers, layouts, descriptor sets, pipelines and memory out of the renderer's way.
//
// A device is a single stream of commands, used from one thread. Its work goes to the GPU on gfxFlush,
// and also as each pass that drew something ends, for the sake of tilers. A readback waits for the work
// it reads. A texture's row 0 is the first in memory and the top of a target. Clip space y points down
// and depth is in the range 0 to 1, as in Vulkan.
//
// Devices are created for a specific API: gfxVkCreate() and the others in gfx-vulkan.h.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct GfxDevice GfxDevice;
typedef struct GfxBuffer GfxBuffer;
typedef struct GfxTexture GfxTexture;
typedef struct GfxProgram GfxProgram;
typedef struct GfxReadback GfxReadback;
typedef struct GfxTimer GfxTimer;

enum {
	// Color targets in a pass.
	GFX_TARGETS_MAX = 4,
	// Bindings in a program: bindings 0 to 15 of set 0.
	GFX_BINDINGS_MAX = 16,
	GFX_ATTRIBUTES_MAX = 8,
	// Bytes of push constants.
	GFX_CONSTANTS_MAX = 128,
	// Specialization constants, 32 bits each, with constant_id from 0 up.
	GFX_SPECS_MAX = 8,
};

enum GfxFormat {
	GFX_FORMAT_NONE,
	GFX_FORMAT_RGBA8,
	// The byte order of a libretro XRGB8888 picture.
	GFX_FORMAT_BGRA8,
	// libretro's RGB565, with red in the top 5 bits.
	GFX_FORMAT_RGB565,
	GFX_FORMAT_R8,
	GFX_FORMAT_R16UI,
	GFX_FORMAT_R32UI,
	// Two 32-bit unsigned integers per pixel.
	GFX_FORMAT_RG32UI,
	GFX_FORMAT_R32F,
	GFX_FORMAT_RGBA16F,
	// 32-bit float depth.
	GFX_FORMAT_DEPTH,
	// Depth with 8 bits of stencil. The depth is 24-bit, or 32-bit float where the GPU can't draw into
	// 24-bit depth.
	GFX_FORMAT_DEPTH_STENCIL,
	GFX_FORMATS,
};

// GPU features a renderer may need to check.
struct GfxCaps {
	// The GPU and its API, as in "<GPU name> (Vulkan 1.3)".
	char renderer[256];
	int maxTextureSize;
	// The most samples a target can have (1, 2, 4...).
	int maxSamples;
	// Fragment programs can write storage buffers and textures.
	bool fragmentStores;
	// Features the backend uses where the GPU has them, reported for messages and tests. dynamicState
	// means one pipeline covers every cull, depth and stencil state (and depth bias) a program draws with,
	// and dynamicBlend means it covers every blend state too.
	bool dynamicRendering, pushDescriptors, rasterizationOrder, dynamicState, dynamicBlend;
	// Whether there are GPU timers (gfxCreateTimer), and whether two can run at once.
	bool timers, timersOverlap;
	// Framebuffer fetch: a fragment program can read the pixel it draws over (GFX_BIND_TARGET), as the
	// earlier primitives in the pass left it.
	bool framebufferFetch;
	// The backend is GL. GL drivers spend more CPU time on each draw than Vulkan drivers do, so a renderer
	// may want to trade fewer draws for more GPU work.
	bool gl;
	// Programs can read and write storage buffers a byte or a halfword at a time, and each store leaves
	// its neighbours alone. This is Vulkan's 8- and 16-bit storage (uint8_t and uint16_t in buffers, with
	// GL_EXT_shader_8bit_storage and _16bit_storage). Vulkan only, because SPIR-V that uses them has no
	// GLSL for GL.
	bool smallStorage;
	// Programs can do arithmetic in 16-bit floats and integers (float16_t, int16_t and uint16_t, with
	// GL_EXT_shader_explicit_arithmetic_types). Adreno fits two such values in one register, which can let
	// more waves run. Vulkan only.
	bool smallMath;
	// Programs can do atomic operations on 64-bit integers in storage buffers (uint64_t with
	// GL_EXT_shader_atomic_int64: shaderInt64 and shaderBufferInt64Atomics). Vulkan only.
	bool atomics64;
};

// GPU memory in bytes, for a renderer to choose its resolution and cache sizes by. used is what the
// device's objects take. reserved is what the device has from the driver for them, counting its pools
// and their spare room. budget is how much of the GPU's memory the driver says the process may have. On
// a handheld, where the GPU shares the RAM, that's much of the RAM. Where the driver doesn't say, it's an
// estimate.
struct GfxMemoryUse {
	size_t used, reserved, budget;
};

void gfxDestroy(GfxDevice* device);
const struct GfxCaps* gfxCaps(GfxDevice* device);
struct GfxMemoryUse gfxMemoryUse(GfxDevice* device);
// Returns the last failure's message.
const char* gfxError(GfxDevice* device);
// Times each gfx call on the CPU, counting the calls and the time spent in them, the driver's work
// included. It's for finding what costs a renderer CPU time. Times are kept from gfxCallTimes(on) until
// gfxCallTimes(off), and gfxCallReport logs (gfxLog) the calls that have taken the most so far.
void gfxCallTimes(GfxDevice* device, bool on);
void gfxCallReport(GfxDevice* device);

// ---- Buffers

enum {
	GFX_BUFFER_VERTEX = 1,
	GFX_BUFFER_INDEX = 2,
	GFX_BUFFER_UNIFORM = 4,
	GFX_BUFFER_STORAGE = 8,
};

enum GfxMemory {
	// GPU-only memory, written by gfxUpdateBuffer, copies and programs.
	GFX_MEMORY_GPU,
	// Memory both sides can see. The CPU writes it through gfxMapBuffer's pointer while the GPU isn't
	// using the part being written.
	GFX_MEMORY_SHARED,
};

struct GfxBufferInfo {
	size_t size;
	unsigned usage;
	enum GfxMemory memory;
};

// A position in a buffer, either one the renderer created or a stream's (gfxStream).
typedef struct GfxRef {
	GfxBuffer* buffer;
	size_t offset;
} GfxRef;

GfxBuffer* gfxCreateBuffer(GfxDevice* device, const struct GfxBufferInfo* info);
void gfxDestroyBuffer(GfxDevice* device, GfxBuffer* buffer);
void* gfxMapBuffer(GfxDevice* device, GfxBuffer* buffer);
// Writes data into the buffer in command order: commands before it see the old contents, and commands
// after it see the new.
void gfxUpdateBuffer(GfxDevice* device, GfxBuffer* buffer, size_t offset, const void* data, size_t size);
// Returns room for size bytes of data that the next commands read (vertices, indices, uniforms,
// storage), for the CPU to write through the pointer. It stays valid until the next gfxFlush. Returns
// NULL if the GPU has no memory left.
void* gfxStream(GfxDevice* device, size_t size, size_t align, GfxRef* ref);
void gfxCopyBuffer(GfxDevice* device, GfxRef to, GfxRef from, size_t size);

// ---- Textures

enum {
	// Bound to a program (GFX_BIND_TEXTURE).
	GFX_TEXTURE_SAMPLED = 1,
	// Drawn into as a pass's color or depth target.
	GFX_TEXTURE_TARGET = 2,
	// Written by a program (GFX_BIND_STORAGE_TEXTURE).
	GFX_TEXTURE_STORAGE = 4,
	// Only together with TARGET: a target whose contents last no longer than one pass, such as a depth
	// or multisampled target the pass discards. A tiler keeps it on the chip and never in memory. It's
	// never sampled, copied, uploaded to or read back. Its contents start undefined, so a pass clears it.
	GFX_TEXTURE_TRANSIENT = 8,
	// With TARGET: a color target that the programs drawing into it also read (GFX_BIND_TARGET), where
	// the GPU has framebuffer fetch.
	GFX_TEXTURE_FETCHED = 16,
};

struct GfxTextureInfo {
	int width, height;
	enum GfxFormat format;
	// What it's used for. Every texture can also be copied, uploaded to and read back.
	unsigned usage;
	// 1 (or 0) for a texture, more for a multisampled target.
	int samples;
};

enum GfxFilter { GFX_NEAREST, GFX_LINEAR };
enum GfxWrap { GFX_CLAMP, GFX_REPEAT, GFX_MIRROR };

// How a texture is sampled. A zeroed sampler is nearest, clamped to the edge.
struct GfxSampler {
	uint8_t filter, wrapU, wrapV;
};

// A new texture's pixels are zero (depth 1, stencil 0).
GfxTexture* gfxCreateTexture(GfxDevice* device, const struct GfxTextureInfo* info);
void gfxDestroyTexture(GfxDevice* device, GfxTexture* texture);
// Uploads pixels into a rectangle of a color texture, in order with the commands around it. pitch is the
// number of bytes from one row to the next, or 0 for packed rows.
void gfxUploadTexture(GfxDevice* device, GfxTexture* texture, int x, int y, int width, int height, const void* pixels, size_t pitch);
// Copies a rectangle between textures with the same pixel size. Color textures copy their color, and
// depth textures of the same depth format copy both depth and stencil.
void gfxCopyTexture(GfxDevice* device, GfxTexture* to, int toX, int toY, GfxTexture* from, int fromX, int fromY, int width,
                    int height);
// Copies a rectangle (x, y, width, height) of one color texture into a rectangle of another, scaling it.
void gfxBlitTexture(GfxDevice* device, GfxTexture* to, const int toRect[4], GfxTexture* from, const int fromRect[4], enum GfxFilter filter);
// Resolves a rectangle of a multisampled color texture into the same rectangle of a single-sample
// texture of the same format, averaging each pixel's samples.
void gfxResolveTexture(GfxDevice* device, GfxTexture* to, GfxTexture* from, int x, int y, int width, int height);
// Clears a whole texture to value: red, green, blue and alpha, or depth then stencil.
void gfxClearTexture(GfxDevice* device, GfxTexture* texture, const float value[4]);

// ---- Programs and their state

enum GfxBindingType {
	GFX_BIND_NONE,
	GFX_BIND_UNIFORM,
	GFX_BIND_STORAGE,
	// A sampled texture (sampler2D).
	GFX_BIND_TEXTURE,
	// A storage image (image2D).
	GFX_BIND_STORAGE_TEXTURE,
	// The pass's color target 0 at the fragment's position, as the primitives drawn before it left it.
	// The shader declares a subpassInput with input_attachment_index 0 and reads it with subpassLoad
	// (framebuffer fetch, EXT_shader_framebuffer_fetch on GL). Nothing is bound to it. It's only for
	// fragment programs, only where gfxCaps' framebufferFetch is set, and the target must be
	// GFX_TEXTURE_FETCHED with one sample.
	GFX_BIND_TARGET,
};

// A shader as arqulators_spirv builds it: its SPIR-V for Vulkan, and its GLSL for GL (the struct
// ArqulatorsGlsl in its header). GFX_CODE(name) fills one in from the shader's header, as in
// GFX_CODE(blit_frag).
struct ArqulatorsGlsl;
struct GfxCode {
	const uint32_t* words;
	size_t size;
	const struct ArqulatorsGlsl* glsl;
};
#define GFX_CODE(name) { name, sizeof name, &name##_glsl }

struct GfxProgramInfo {
	// Either a vertex and a fragment program, or a compute program.
	struct GfxCode vertex, fragment, compute;
	// The type of each of set 0's bindings, GFX_BIND_NONE for those the program doesn't have.
	enum GfxBindingType bindings[GFX_BINDINGS_MAX];
	// The size of its push constants in bytes, and how many specialization constants it has.
	int constantBytes, specs;
	// Used in messages.
	const char* name;
};

enum GfxTopology { GFX_TRIANGLES, GFX_TRIANGLE_STRIP, GFX_TRIANGLE_FAN, GFX_LINES, GFX_LINE_STRIP, GFX_POINTS };
// These values match Vulkan's.
enum GfxCull { GFX_CULL_NONE, GFX_CULL_FRONT, GFX_CULL_BACK };
enum GfxCompare { GFX_NEVER, GFX_LESS, GFX_EQUAL, GFX_LESS_EQUAL, GFX_GREATER, GFX_NOT_EQUAL, GFX_GREATER_EQUAL, GFX_ALWAYS };
enum GfxBlendFactor {
	GFX_ZERO, GFX_ONE, GFX_SRC_COLOR, GFX_ONE_MINUS_SRC_COLOR, GFX_DST_COLOR, GFX_ONE_MINUS_DST_COLOR, GFX_SRC_ALPHA,
	GFX_ONE_MINUS_SRC_ALPHA, GFX_DST_ALPHA, GFX_ONE_MINUS_DST_ALPHA, GFX_CONSTANT_COLOR, GFX_ONE_MINUS_CONSTANT_COLOR,
	GFX_CONSTANT_ALPHA, GFX_ONE_MINUS_CONSTANT_ALPHA, GFX_SRC_ALPHA_SATURATE,
};
enum GfxBlendOp { GFX_ADD, GFX_SUBTRACT, GFX_REVERSE_SUBTRACT, GFX_MIN, GFX_MAX };
enum GfxStencilOp { GFX_KEEP, GFX_STENCIL_ZERO, GFX_REPLACE, GFX_INCREMENT, GFX_DECREMENT, GFX_INVERT, GFX_INCREMENT_WRAP, GFX_DECREMENT_WRAP };
enum GfxAttribute {
	GFX_ATTRIBUTE_NONE,
	GFX_FLOAT, GFX_FLOAT2, GFX_FLOAT3, GFX_FLOAT4,
	// Four bytes read as 0 to 1, as for a color.
	GFX_UBYTE4,
	GFX_UBYTE4_UINT,
	GFX_SHORT2, GFX_USHORT2,
	GFX_INT, GFX_INT2, GFX_INT4,
	GFX_UINT, GFX_UINT2, GFX_UINT4,
};
enum { GFX_NO_RED = 1, GFX_NO_GREEN = 2, GFX_NO_BLUE = 4, GFX_NO_ALPHA = 8 };

struct GfxVertexAttribute {
	uint8_t format, location;
	uint16_t offset;
};

// A draw's fixed-function state. A zeroed state draws triangles, culls nothing, writes every channel and
// tests nothing. A pipeline is built once for each state a program draws with.
struct GfxState {
	uint8_t topology;
	uint8_t cull;
	bool clockwise;
	bool depthTest, depthWrite, depthBias;
	uint8_t depthCompare;
	bool blend;
	uint8_t colorSrc, colorDst, colorOp, alphaSrc, alphaDst, alphaOp;
	// Channels not to write, as GFX_NO_ flags.
	uint8_t noWrite;
	// For a program that reads its target (GFX_BIND_TARGET): this draw's specialization never reads it,
	// so its primitives don't have to stay in rasterization order with earlier ones. Where they do, a
	// tiler that draws straight to memory, as Turnip mostly does, waits on each primitive's overlaps. GL
	// works this out from the linked shader itself.
	bool noFetch;
	bool stencil;
	uint8_t stencilCompare, stencilFail, stencilPass, stencilDepthFail, stencilRead, stencilWrite;
	// The stride in bytes from one vertex to the next in the vertex buffer (gfxBindVertices), and the
	// vertex attributes.
	uint16_t stride;
	struct GfxVertexAttribute attributes[GFX_ATTRIBUTES_MAX];
	// The specialization constants' values. The program's specs count says how many are used.
	uint32_t specs[GFX_SPECS_MAX];
};

// The formats and sample count a pass draws into. A program's pipelines are built for a layout.
struct GfxLayout {
	enum GfxFormat colors[GFX_TARGETS_MAX];
	enum GfxFormat depth;
	int samples;
};

GfxProgram* gfxCreateProgram(GfxDevice* device, const struct GfxProgramInfo* info);
void gfxDestroyProgram(GfxDevice* device, GfxProgram* program);
// Builds a pipeline ahead of time on one of the device's threads, for the draws that will need it, so
// the first of them doesn't wait for the driver's compiler. A compute program's pipeline needs no layout.
void gfxPrepare(GfxDevice* device, GfxProgram* program, const struct GfxState* state, const struct GfxLayout* layout);
// Checks whether that pipeline is built, by gfxPrepare or by a draw, so that a draw with it won't wait
// for the compiler. It never waits itself. It returns false while the pipeline is being built and for one
// that was never requested. Meanwhile a renderer can draw with a slower, more general program.
bool gfxPrepared(GfxDevice* device, GfxProgram* program, const struct GfxState* state, const struct GfxLayout* layout);

// ---- Passes and draws

enum GfxLoad {
	// Keep what it held.
	GFX_LOAD,
	GFX_CLEAR,
	// Contents undefined, because the pass draws over all of it.
	GFX_DISCARD,
};

struct GfxTarget {
	GfxTexture* texture;
	enum GfxLoad load;
	// Don't keep the contents after the pass, as for a depth target only this pass needs.
	bool discard;
	// Red, green, blue and alpha, or depth then stencil.
	float clear[4];
};

struct GfxPass {
	struct GfxTarget colors[GFX_TARGETS_MAX];
	struct GfxTarget depth;
	// The pass's draws read color target 0, with programs that use GFX_BIND_TARGET and the target created
	// with GFX_TEXTURE_FETCHED. The pass begins set up for them instead of switching over at the first
	// one. On Vulkan that switch ends the pass and begins it again, which costs a tiler a load and a store
	// of the targets and costs every GPU a wait. This only works with dynamic rendering. Some drivers
	// (Turnip, with its feedback loops) make every pipeline in a render pass that reads its target wait on
	// its overlaps, so with render passes the pass still switches at its first such draw.
	bool fetch;
	// The region of the targets the pass works in, as x, y, width and height in pixels, or all of them if
	// width is 0. It's what the pass loads, clears, stores, resolves and draws. Outside it the targets keep
	// their contents and draws are dropped. A tiler loads and stores only this region.
	int area[4];
	// For each multisampled color target, an optional single-sample texture of the same format. When the
	// pass ends, the target's samples are averaged into it over the area, and also whenever the pass is
	// ended for a moment. A tiler does this as it stores each tile, so the multisampled target itself
	// needn't be stored: if it's discarded, it can be GFX_TEXTURE_TRANSIENT and never take memory at all.
	// Not for integer formats.
	GfxTexture* resolves[GFX_TARGETS_MAX];
};

// Begins drawing into the pass's targets, until gfxEndPass. Commands that can't happen inside a pass (an
// upload to a texture used since the last flush, a copy, a readback, a dispatch) end it for a moment, and
// it resumes after them, loading what was drawn. The viewport and scissor start as the whole target.
void gfxBeginPass(GfxDevice* device, const struct GfxPass* pass);
void gfxEndPass(GfxDevice* device);
void gfxViewport(GfxDevice* device, float x, float y, float width, float height);
void gfxScissor(GfxDevice* device, int x, int y, int width, int height);
void gfxBlendColor(GfxDevice* device, const float color[4]);
void gfxStencilReference(GfxDevice* device, int reference);
void gfxDepthBias(GfxDevice* device, float constant, float slope);
// Clears a rectangle of one of the pass's targets to value. target is a color target index (0 up), or -1
// for the depth target, with value holding depth then stencil. GFX_CLEAR_STENCIL clears only the depth
// target's stencil, to value[1], and keeps its depth.
enum { GFX_CLEAR_STENCIL = -2 };
void gfxClearRect(GfxDevice* device, int target, int x, int y, int width, int height, const float value[4]);

// Sets the program and state that the next draws or dispatches use.
void gfxUse(GfxDevice* device, GfxProgram* program, const struct GfxState* state);
void gfxConstants(GfxDevice* device, const void* data, int size);
void gfxBindBuffer(GfxDevice* device, int binding, GfxRef ref, size_t size);
void gfxBindTexture(GfxDevice* device, int binding, GfxTexture* texture, struct GfxSampler sampler);
void gfxBindStorageTexture(GfxDevice* device, int binding, GfxTexture* texture);
void gfxBindVertices(GfxDevice* device, GfxRef ref);
// Indices are 16-bit, or 32-bit when wide is set.
void gfxBindIndices(GfxDevice* device, GfxRef ref, bool wide);
void gfxDraw(GfxDevice* device, int vertices, int first);
void gfxDrawIndexed(GfxDevice* device, int indices, int first, int vertexOffset);
// Runs a compute program's workgroups. It runs outside any pass, after what was drawn before it.
void gfxDispatch(GfxDevice* device, int x, int y, int z);

// ---- Readbacks and the GPU's work

// Creates room for size bytes read back from the GPU. A readback can be reused for many reads.
GfxReadback* gfxCreateReadback(GfxDevice* device, size_t size);
void gfxDestroyReadback(GfxDevice* device, GfxReadback* readback);
// Reads a rectangle of a color texture into the readback with its rows packed, as the commands before it
// leave the texture.
void gfxReadTexture(GfxDevice* device, GfxReadback* readback, GfxTexture* texture, int x, int y, int width, int height);
void gfxReadBuffer(GfxDevice* device, GfxReadback* readback, GfxRef ref, size_t size);
// Waits until the GPU has done the last read into the readback and returns what it read. Flushes first if
// that read hasn't been flushed yet. Returns NULL if it failed.
const void* gfxReadbackWait(GfxDevice* device, GfxReadback* readback);

// ---- GPU time, for profiling

enum {
	// How many untaken times a timer keeps.
	GFX_TIMES = 8,
};

// A stopwatch on the GPU's clock, where caps.timers says there is one (NULL without). A time runs from
// when the GPU has finished everything before gfxTimerStart to when it has finished everything before
// gfxTimerStop, so it includes any time the GPU spends waiting for commands from the CPU. It's taken a
// turn or two later, without waiting for the GPU. A tiler draws a pass only when the pass ends, so time
// whole passes, not draws inside one. Where caps.timersOverlap is false (GLES whose timer queries have no
// timestamps), a timer started while another is running times nothing.
GfxTimer* gfxCreateTimer(GfxDevice* device);
void gfxDestroyTimer(GfxDevice* device, GfxTimer* timer);
// Starting a running timer, or stopping one that isn't running, does nothing.
void gfxTimerStart(GfxDevice* device, GfxTimer* timer);
void gfxTimerStop(GfxDevice* device, GfxTimer* timer);
// Takes the oldest time the GPU has finished from the timer, in nanoseconds. Returns false while there's
// none. A timer keeps up to GFX_TIMES untaken times and drops the oldest to make room for more. On GL a
// time can also be lost to a disjoint event, when the GPU's clock changes.
bool gfxTimerTake(GfxDevice* device, GfxTimer* timer, uint64_t* nanoseconds);

// Sends the commands so far to the GPU. Streams start over.
void gfxFlush(GfxDevice* device);
// Sends the commands so far to the GPU and waits until they're done.
void gfxFinish(GfxDevice* device);
