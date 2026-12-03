/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// What a backend (gfx/vk, later gfx/gl) provides to gfx.c: a table with one entry for each gfx.h call,
// and devices that begin with struct GfxDevice. Its buffers, textures, programs and readbacks are its own
// structs, passed through gfx.h's types unchanged.

#pragma once

#include "gfx.h"

#include <stdarg.h>

// R is a call that returns a value and V one that returns nothing. The device is always d. Destroy comes
// first in the table, outside this list, because gfxDestroy accepts a NULL device.
#define GFX_CALLS(R, V)                                                                                                      \
	R(struct GfxMemoryUse, MemoryUse, (GfxDevice * d), (d))                                                                       \
	R(GfxBuffer*, CreateBuffer, (GfxDevice * d, const struct GfxBufferInfo* info), (d, info))                               \
	V(DestroyBuffer, (GfxDevice * d, GfxBuffer * buffer), (d, buffer))                                                       \
	R(void*, MapBuffer, (GfxDevice * d, GfxBuffer * buffer), (d, buffer))                                                    \
	V(UpdateBuffer, (GfxDevice * d, GfxBuffer * buffer, size_t offset, const void* data, size_t size), (d, buffer, offset, data, size)) \
	R(void*, Stream, (GfxDevice * d, size_t size, size_t align, GfxRef * ref), (d, size, align, ref))                        \
	V(CopyBuffer, (GfxDevice * d, GfxRef to, GfxRef from, size_t size), (d, to, from, size))                                 \
	R(GfxTexture*, CreateTexture, (GfxDevice * d, const struct GfxTextureInfo* info), (d, info))                            \
	V(DestroyTexture, (GfxDevice * d, GfxTexture * texture), (d, texture))                                                   \
	V(UploadTexture, (GfxDevice * d, GfxTexture * texture, int x, int y, int width, int height, const void* pixels, size_t pitch), \
	  (d, texture, x, y, width, height, pixels, pitch))                                                                       \
	V(CopyTexture, (GfxDevice * d, GfxTexture * to, int toX, int toY, GfxTexture * from, int fromX, int fromY, int width, int height), \
	  (d, to, toX, toY, from, fromX, fromY, width, height))                                                                   \
	V(BlitTexture, (GfxDevice * d, GfxTexture * to, const int toRect[4], GfxTexture* from, const int fromRect[4], enum GfxFilter filter), \
	  (d, to, toRect, from, fromRect, filter))                                                                                \
	V(ResolveTexture, (GfxDevice * d, GfxTexture * to, GfxTexture * from, int x, int y, int width, int height),               \
	  (d, to, from, x, y, width, height))                                                                                     \
	V(ClearTexture, (GfxDevice * d, GfxTexture * texture, const float value[4]), (d, texture, value))                        \
	R(GfxProgram*, CreateProgram, (GfxDevice * d, const struct GfxProgramInfo* info), (d, info))                            \
	V(DestroyProgram, (GfxDevice * d, GfxProgram * program), (d, program))                                                   \
	V(Prepare, (GfxDevice * d, GfxProgram * program, const struct GfxState* state, const struct GfxLayout* layout), (d, program, state, layout)) \
	R(bool, Prepared, (GfxDevice * d, GfxProgram * program, const struct GfxState* state, const struct GfxLayout* layout), (d, program, state, layout)) \
	V(BeginPass, (GfxDevice * d, const struct GfxPass* pass), (d, pass))                                                     \
	V(EndPass, (GfxDevice * d), (d))                                                                                        \
	V(Viewport, (GfxDevice * d, float x, float y, float width, float height), (d, x, y, width, height))                     \
	V(Scissor, (GfxDevice * d, int x, int y, int width, int height), (d, x, y, width, height))                              \
	V(BlendColor, (GfxDevice * d, const float color[4]), (d, color))                                                         \
	V(StencilReference, (GfxDevice * d, int reference), (d, reference))                                                     \
	V(DepthBias, (GfxDevice * d, float constant, float slope), (d, constant, slope))                                        \
	V(ClearRect, (GfxDevice * d, int target, int x, int y, int width, int height, const float value[4]), (d, target, x, y, width, height, value)) \
	V(Use, (GfxDevice * d, GfxProgram * program, const struct GfxState* state), (d, program, state))                         \
	V(Constants, (GfxDevice * d, const void* data, int size), (d, data, size))                                              \
	V(BindBuffer, (GfxDevice * d, int binding, GfxRef ref, size_t size), (d, binding, ref, size))                           \
	V(BindTexture, (GfxDevice * d, int binding, GfxTexture * texture, struct GfxSampler sampler), (d, binding, texture, sampler)) \
	V(BindStorageTexture, (GfxDevice * d, int binding, GfxTexture * texture), (d, binding, texture))                         \
	V(BindVertices, (GfxDevice * d, GfxRef ref), (d, ref))                                                                  \
	V(BindIndices, (GfxDevice * d, GfxRef ref, bool wide), (d, ref, wide))                                                  \
	V(Draw, (GfxDevice * d, int vertices, int first), (d, vertices, first))                                                 \
	V(DrawIndexed, (GfxDevice * d, int indices, int first, int vertexOffset), (d, indices, first, vertexOffset))            \
	V(Dispatch, (GfxDevice * d, int x, int y, int z), (d, x, y, z))                                                         \
	R(GfxReadback*, CreateReadback, (GfxDevice * d, size_t size), (d, size))                                                 \
	V(DestroyReadback, (GfxDevice * d, GfxReadback * readback), (d, readback))                                               \
	V(ReadTexture, (GfxDevice * d, GfxReadback * readback, GfxTexture * texture, int x, int y, int width, int height),       \
	  (d, readback, texture, x, y, width, height))                                                                            \
	V(ReadBuffer, (GfxDevice * d, GfxReadback * readback, GfxRef ref, size_t size), (d, readback, ref, size))               \
	R(const void*, ReadbackWait, (GfxDevice * d, GfxReadback * readback), (d, readback))                                     \
	R(GfxTimer*, CreateTimer, (GfxDevice * d), (d))                                                                          \
	V(DestroyTimer, (GfxDevice * d, GfxTimer * timer), (d, timer))                                                           \
	V(TimerStart, (GfxDevice * d, GfxTimer * timer), (d, timer))                                                             \
	V(TimerStop, (GfxDevice * d, GfxTimer * timer), (d, timer))                                                              \
	R(bool, TimerTake, (GfxDevice * d, GfxTimer * timer, uint64_t * nanoseconds), (d, timer, nanoseconds))                  \
	V(Flush, (GfxDevice * d), (d))                                                                                          \
	V(Finish, (GfxDevice * d), (d))

struct GfxBackend {
	void (*Destroy)(GfxDevice* d);
#define GFX_R(ret, name, params, args) ret(*name) params;
#define GFX_V(name, params, args) void(*name) params;
	GFX_CALLS(GFX_R, GFX_V)
#undef GFX_R
#undef GFX_V
};

struct GfxDevice {
	const struct GfxBackend* backend;
	struct GfxCaps caps;
	char error[256];
	void (*log)(void* user, const char* message);
	void* user;
	// Each call's count and time while gfxCallTimes is on, NULL when it's off.
	struct GfxCallTimes* callTimes;
};

// Sends a message to the device's log.
void gfxLog(GfxDevice* d, const char* format, ...) __attribute__((format(printf, 2, 3)));
// Records a failure: keeps its message for gfxError and logs it.
void gfxFail(GfxDevice* d, const char* format, ...) __attribute__((format(printf, 2, 3)));

// Returns a format's bytes per pixel, or 0 for depth formats.
int gfxFormatBytes(enum GfxFormat format);
bool gfxFormatIsDepth(enum GfxFormat format);
