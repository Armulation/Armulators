/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// Tests for gfx (see tests/CMakeLists.txt). Each test gets a device of its own and runs once for each way
// the Vulkan backend can draw (dynamic rendering or render passes, push descriptors or descriptor sets).
// The tests read back what was drawn and check it. After them come tests of the pipelines kept between
// runs and of a libretro frontend's device, made with gfx's negotiation, that the picture is handed to.
// Any message from gfx also fails the test.

#define _POSIX_C_SOURCE 200809L

#include "gfx-gl.h"
#include "gfx-vulkan.h"

#ifdef GFX_TEST_GL
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif

#include "color.frag.h"
#include "coord.frag.h"
#include "color.vert.h"
#include "fetch.frag.h"
#include "fill.comp.h"
#include "small.comp.h"
#include "half.comp.h"
#include "wide.comp.h"
#include "gather.frag.h"
#include "pairs.frag.h"
#include "points.comp.h"
#include "points.vert.h"
#include "points.frag.h"
#include "fetch_points.frag.h"
#include "depth.vert.h"
#include "empty.frag.h"
#include "screen.vert.h"
#include "textured.frag.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { W = 64, H = 64 };

static int failures, messages;
static const char* config = "";

#define CHECK(condition, ...)                                                         \
	do {                                                                              \
		if (!(condition)) {                                                           \
			fprintf(stderr, "[%s] %s, line %d: ", config, __func__, __LINE__);       \
			fprintf(stderr, __VA_ARGS__);                                             \
			fputc('\n', stderr);                                                      \
			++failures;                                                               \
			return;                                                                   \
		}                                                                             \
	} while (0)

static void logged(void* user, const char* message) {
	(void) user;
	// The validation layer isn't installed everywhere. Its absence doesn't fail the test, but anything it
	// reports does.
	if (strstr(message, "validation layer (VK_LAYER_KHRONOS_validation) isn't installed")) {
		return;
	}
	fprintf(stderr, "[%s] gfx: %s\n", config, message);
	++messages;
}

struct Programs {
	GfxProgram *color, *textured, *fill;
};

struct Vertex {
	float x, y;
	uint8_t rgba[4];
};

static bool programs(GfxDevice* d, struct Programs* p) {
	p->color = gfxCreateProgram(d, &(struct GfxProgramInfo) { .vertex = GFX_CODE(color_vert), .fragment = GFX_CODE(color_frag),
	                                                          .constantBytes = 4, .name = "color" });
	p->textured = gfxCreateProgram(d, &(struct GfxProgramInfo) { .vertex = GFX_CODE(screen_vert),
	                                                             .fragment = GFX_CODE(textured_frag),
	                                                             .bindings = { [0] = GFX_BIND_TEXTURE, [1] = GFX_BIND_UNIFORM }, .specs = 1,
	                                                             .name = "textured" });
	p->fill = gfxCreateProgram(d, &(struct GfxProgramInfo) { .compute = GFX_CODE(fill_comp), .bindings = { [0] = GFX_BIND_STORAGE },
	                                                         .constantBytes = 4, .specs = 1, .name = "fill" });
	return p->color && p->textured && p->fill;
}

static struct GfxState colorState(void) {
	struct GfxState s = { .stride = sizeof(struct Vertex) };
	s.attributes[0] = (struct GfxVertexAttribute) { GFX_FLOAT2, 0, 0 };
	s.attributes[1] = (struct GfxVertexAttribute) { GFX_UBYTE4, 1, 8 };
	return s;
}

static GfxTexture* target(GfxDevice* d, int width, int height, enum GfxFormat format) {
	return gfxCreateTexture(d, &(struct GfxTextureInfo) { width, height, format, GFX_TEXTURE_TARGET | GFX_TEXTURE_SAMPLED, 1 });
}

static void color(uint8_t out[4], uint32_t rgba) {
	out[0] = (uint8_t) (rgba >> 24), out[1] = (uint8_t) (rgba >> 16), out[2] = (uint8_t) (rgba >> 8), out[3] = (uint8_t) rgba;
}

// Draws a rectangle of one color in clip space (x and y from -1 to 1, y down), with or without indices.
static void quad(GfxDevice* d, float x0, float y0, float x1, float y1, uint32_t rgba, bool indexed) {
	struct Vertex corners[4] = { { x0, y0, { 0 } }, { x1, y0, { 0 } }, { x1, y1, { 0 } }, { x0, y1, { 0 } } };
	static const uint16_t order[6] = { 0, 1, 2, 0, 2, 3 };
	for (int i = 0; i < 4; ++i) {
		color(corners[i].rgba, rgba);
	}
	GfxRef vertices, indices;
	if (indexed) {
		memcpy(gfxStream(d, sizeof corners, 4, &vertices), corners, sizeof corners);
		memcpy(gfxStream(d, sizeof order, 4, &indices), order, sizeof order);
		gfxBindVertices(d, vertices);
		gfxBindIndices(d, indices, false);
		gfxDrawIndexed(d, 6, 0, 0);
	} else {
		struct Vertex* v = gfxStream(d, 6 * sizeof *v, 4, &vertices);
		for (int i = 0; i < 6; ++i) {
			v[i] = corners[order[i]];
		}
		gfxBindVertices(d, vertices);
		gfxDraw(d, 6, 0);
	}
}

static void depthOf(GfxDevice* d, float depth) {
	gfxConstants(d, &depth, sizeof depth);
}

static uint32_t pixel(const uint8_t* p, int width, int x, int y) {
	const uint8_t* q = p + ((size_t) y * (size_t) width + (size_t) x) * 4;
	return (uint32_t) q[0] << 24 | (uint32_t) q[1] << 16 | (uint32_t) q[2] << 8 | q[3];
}

static bool near(uint32_t a, uint32_t b, int tolerance) {
	for (int shift = 0; shift < 32; shift += 8) {
		int const d = (int) ((a >> shift) & 255) - (int) ((b >> shift) & 255);
		if (d > tolerance || d < -tolerance) {
			return false;
		}
	}
	return true;
}

static const uint8_t* readAll(GfxDevice* d, GfxReadback* r, GfxTexture* t, int width, int height) {
	gfxReadTexture(d, r, t, 0, 0, width, height);
	return gfxReadbackWait(d, r);
}

static struct GfxPass cleared(GfxTexture* t, float r, float g, float b, float a) {
	return (struct GfxPass) { .colors = { { t, GFX_CLEAR, false, { r, g, b, a } } } };
}

static void beginCleared(GfxDevice* d, GfxTexture* t, float r, float g, float b, float a) {
	struct GfxPass const pass = cleared(t, r, g, b, a);
	gfxBeginPass(d, &pass);
}

// ---- The tests

static void testClear(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	(void) p;
	GfxTexture* t = target(d, W, H, GFX_FORMAT_RGBA8);
	CHECK(t, "no target: %s", gfxError(d));
	beginCleared(d, t, 1, 0, 0, 1);
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, t, W, H);
	CHECK(px, "no readback");
	for (int y = 0; y < H; ++y) {
		for (int x = 0; x < W; ++x) {
			CHECK(pixel(px, W, x, y) == 0xff0000ffu, "pixel %d,%d is %08x", x, y, pixel(px, W, x, y));
		}
	}
	gfxDestroyTexture(d, t);
}

// Framebuffer fetch. Twenty quads in one draw each add (1, 2, 3) to what's under them. They come after a
// draw that doesn't read the target, so the pass carries on in another layout, and before another such
// draw. Then the same again in a pass that begins with the quads. The sum only comes out right if each
// primitive reads what the one before it wrote.
// Draws quads over all of the target, each with the shade 1, 2, 3, which fetch.frag adds to what's under it.
static void fetchQuads(GfxDevice* d, int quads) {
	GfxRef ref;
	struct Vertex* v = gfxStream(d, (size_t) quads * 6 * sizeof *v, 4, &ref);
	static const float corners[6][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, -1 }, { 1, 1 }, { -1, 1 } };
	for (int q = 0; q < quads * 6; ++q) {
		v[q] = (struct Vertex) { corners[q % 6][0], corners[q % 6][1], { 1, 2, 3, 0 } };
	}
	gfxBindVertices(d, ref);
	gfxDraw(d, quads * 6, 0);
}

static void testFetch(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	if (!gfxCaps(d)->framebufferFetch) {
		return;
	}
	GfxProgram* fetch = gfxCreateProgram(d, &(struct GfxProgramInfo) { .vertex = GFX_CODE(color_vert), .fragment = GFX_CODE(fetch_frag),
	                                                                   .bindings = { [0] = GFX_BIND_TARGET }, .constantBytes = 4, .specs = 1,
	                                                                   .name = "fetch" });
	GfxTexture* t = gfxCreateTexture(d, &(struct GfxTextureInfo) { W, H, GFX_FORMAT_RGBA8, GFX_TEXTURE_TARGET | GFX_TEXTURE_SAMPLED | GFX_TEXTURE_FETCHED, 1 });
	CHECK(fetch && t, "no fetching program or target: %s", gfxError(d));
	struct GfxState const s = colorState();
	enum { QUADS = 20 };
	for (int first = 0; first < 2; ++first) {
		beginCleared(d, t, 0, 0, 0, 1);
		depthOf(d, 0.0f);
		if (!first) {
			gfxUse(d, p->color, &s);
			quad(d, -1, -1, 0, 1, 0x004000ffu, false);
		}
		gfxUse(d, fetch, &s);
		fetchQuads(d, QUADS);
		// After them, a quad over the bottom right that doesn't read the target.
		gfxUse(d, p->color, &s);
		quad(d, 0, 0, 1, 1, 0x0000ffffu, false);
		gfxEndPass(d);
		const uint8_t* px = readAll(d, r, t, W, H);
		uint32_t const left = first ? 0x14283cffu : 0x14683cffu;
		CHECK(px && pixel(px, W, 16, 8) == left && pixel(px, W, 48, 8) == 0x14283cffu && pixel(px, W, 48, 56) == 0x0000ffffu,
		      "begun %s: %08x %08x %08x", first ? "fetching" : "not fetching", px ? pixel(px, W, 16, 8) : 0, px ? pixel(px, W, 48, 8) : 0,
		      px ? pixel(px, W, 48, 56) : 0);
	}
	// Draws the program over the left half with a specialization that doesn't read the target (noFetch, so
	// no rasterization order for it), between draws that do read it. The later draws must read what it
	// wrote. The pass is begun ready for fetching (GfxPass.fetch).
	{
		struct GfxPass pass = cleared(t, 0, 0, 0, 1);
		pass.fetch = true;
		gfxBeginPass(d, &pass);
		depthOf(d, 0.0f);
		struct GfxState over = s;
		over.specs[0] = 1, over.noFetch = true;
		gfxUse(d, fetch, &s);
		fetchQuads(d, QUADS);
		gfxUse(d, fetch, &over);
		quad(d, -1, -1, 0, 1, 0x40100080u, false);
		gfxUse(d, fetch, &s);
		fetchQuads(d, QUADS);
		gfxEndPass(d);
		const uint8_t* px = readAll(d, r, t, W, H);
		CHECK(px && pixel(px, W, 16, 8) == 0x54383cffu && pixel(px, W, 48, 8) == 0x285078ffu, "a draw not reading the target between draws reading it: %08x %08x",
		      px ? pixel(px, W, 16, 8) : 0, px ? pixel(px, W, 48, 8) : 0);
	}
	// The pipeline made ahead with gfxPrepare must be the one its draws use. It has to become ready, and on
	// Vulkan no other pipeline may be made when it draws in a pass that reads its target.
	struct GfxLayout const layout = { { GFX_FORMAT_RGBA8 }, GFX_FORMAT_NONE, 1 };
	gfxPrepare(d, fetch, &s, &layout);
	bool ready = false;
	for (int wait = 0; wait < 1000 && !(ready = gfxPrepared(d, fetch, &s, &layout)); ++wait) {
		nanosleep(&(struct timespec) { 0, 10 * 1000 * 1000 }, NULL);
	}
	CHECK(ready, "the fetching program's prepared pipeline isn't ready after ten seconds");
	int const before = gfxCaps(d)->gl ? 0 : gfxVkPipelines(d);
	beginCleared(d, t, 0, 0, 0, 1);
	gfxUse(d, fetch, &s);
	fetchQuads(d, 1);
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, t, W, H);
	CHECK(px && pixel(px, W, 32, 32) == 0x010203ffu, "prepared fetching draw: %08x", px ? pixel(px, W, 32, 32) : 0);
	CHECK(gfxCaps(d)->gl || gfxVkPipelines(d) == before, "a fetching draw made %d pipelines besides the prepared one", gfxVkPipelines(d) - before);
	gfxDestroyProgram(d, fetch);
	gfxDestroyTexture(d, t);
}

// Draws into a multisampled target and resolves it. A quad makes half of it red and the rest keeps the
// clear's blue. Then part of it is resolved again after another draw, and the rest must stay as it was.
static void testResolve(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	int const samples = gfxCaps(d)->maxSamples >= 4 ? 4 : gfxCaps(d)->maxSamples;
	if (samples < 2) {
		return;
	}
	GfxTexture* ms = gfxCreateTexture(d, &(struct GfxTextureInfo) { W, H, GFX_FORMAT_RGBA8, GFX_TEXTURE_TARGET, samples });
	GfxTexture* t = target(d, W, H, GFX_FORMAT_RGBA8);
	CHECK(ms && t, "no multisampled target: %s", gfxError(d));
	struct GfxState const s = colorState();
	beginCleared(d, ms, 0, 0, 1, 1);
	gfxUse(d, p->color, &s);
	depthOf(d, 0.0f);
	quad(d, -1, -1, 0, 1, 0xff0000ffu, false);
	gfxEndPass(d);
	gfxResolveTexture(d, t, ms, 0, 0, W, H);
	const uint8_t* px = readAll(d, r, t, W, H);
	CHECK(px && pixel(px, W, 16, 32) == 0xff0000ffu && pixel(px, W, 48, 32) == 0x0000ffffu, "resolved: %08x %08x", px ? pixel(px, W, 16, 32) : 0,
	      px ? pixel(px, W, 48, 32) : 0);
	// Draw green over all of it, and resolve only the right side of the bottom half.
	struct GfxPass const again = { .colors = { { ms, GFX_LOAD, false, { 0 } } } };
	gfxBeginPass(d, &again);
	gfxUse(d, p->color, &s);
	depthOf(d, 0.0f);
	quad(d, -1, -1, 1, 1, 0xff00ff00u, false);
	gfxEndPass(d);
	gfxResolveTexture(d, t, ms, W / 2, H / 2, W / 2, H / 2);
	px = readAll(d, r, t, W, H);
	CHECK(px && pixel(px, W, 16, 8) == 0xff0000ffu && pixel(px, W, 48, 8) == 0x0000ffffu && pixel(px, W, 48, 56) == 0xff00ff00u, "resolved again: %08x %08x %08x",
	      px ? pixel(px, W, 16, 8) : 0, px ? pixel(px, W, 48, 8) : 0, px ? pixel(px, W, 48, 56) : 0);
	gfxDestroyTexture(d, ms);
	gfxDestroyTexture(d, t);
}

// A pass's area limits what it clears and draws, and the rest of the target is kept. The target is cleared
// green, then a pass clears the middle square red and draws blue over the left half, which must stay
// inside the square.
static void testArea(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	GfxTexture* t = target(d, W, H, GFX_FORMAT_RGBA8);
	CHECK(t, "no target: %s", gfxError(d));
	beginCleared(d, t, 0, 1, 0, 1);
	gfxEndPass(d);
	struct GfxPass pass = cleared(t, 1, 0, 0, 1);
	pass.area[0] = 16, pass.area[1] = 16, pass.area[2] = 32, pass.area[3] = 32;
	gfxBeginPass(d, &pass);
	struct GfxState const s = colorState();
	gfxUse(d, p->color, &s);
	depthOf(d, 0.0f);
	quad(d, -1, -1, 0, 1, 0x0000ffffu, false);
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, t, W, H);
	static const struct {
		int x, y;
		uint32_t want;
	} at[] = { { 8, 8, 0x00ff00ffu }, { 20, 20, 0x0000ffffu }, { 40, 20, 0xff0000ffu }, { 20, 56, 0x00ff00ffu }, { 8, 32, 0x00ff00ffu } };
	for (size_t i = 0; px && i < sizeof at / sizeof *at; ++i) {
		CHECK(pixel(px, W, at[i].x, at[i].y) == at[i].want, "area at %d,%d: %08x, not %08x", at[i].x, at[i].y, pixel(px, W, at[i].x, at[i].y), at[i].want);
	}
	CHECK(px, "no readback");
	gfxDestroyTexture(d, t);
}

// A resolve done by the pass. A transient multisampled target, discarded, is averaged into a texture as the
// pass ends, within its area (the top half): red on the left and the cleared blue on the right. The bottom
// half must keep its yellow.
static void testPassResolve(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	int const samples = gfxCaps(d)->maxSamples >= 4 ? 4 : gfxCaps(d)->maxSamples;
	if (samples < 2) {
		return;
	}
	GfxTexture* ms = gfxCreateTexture(d, &(struct GfxTextureInfo) { W, H, GFX_FORMAT_RGBA8, GFX_TEXTURE_TARGET | GFX_TEXTURE_TRANSIENT, samples });
	GfxTexture* t = target(d, W, H, GFX_FORMAT_RGBA8);
	CHECK(ms && t, "no multisampled target: %s", gfxError(d));
	if (!ms || !t) {
		return;
	}
	beginCleared(d, t, 1, 1, 0, 1);
	gfxEndPass(d);
	struct GfxPass pass = { .colors = { { ms, GFX_CLEAR, true, { 0, 0, 1, 1 } } }, .resolves = { t } };
	pass.area[2] = W, pass.area[3] = H / 2;
	gfxBeginPass(d, &pass);
	struct GfxState const s = colorState();
	gfxUse(d, p->color, &s);
	depthOf(d, 0.0f);
	quad(d, -1, -1, 0, 1, 0xff0000ffu, false);
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, t, W, H);
	CHECK(px && pixel(px, W, 16, 8) == 0xff0000ffu && pixel(px, W, 48, 8) == 0x0000ffffu && pixel(px, W, 16, 48) == 0xffff00ffu,
	      "resolved in the pass: %08x %08x %08x", px ? pixel(px, W, 16, 8) : 0, px ? pixel(px, W, 48, 8) : 0, px ? pixel(px, W, 16, 48) : 0);
	gfxDestroyTexture(d, ms);
	gfxDestroyTexture(d, t);
}

static void testTriangles(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	GfxTexture* t = target(d, W, H, GFX_FORMAT_RGBA8);
	struct GfxState const s = colorState();
	for (int indexed = 0; indexed < 2; ++indexed) {
		beginCleared(d, t, 0, 0, 1, 1);
		gfxUse(d, p->color, &s);
		depthOf(d, 0.0f);
		quad(d, -1, -1, 0, 1, 0xff0000ffu, indexed);
		gfxEndPass(d);
		const uint8_t* px = readAll(d, r, t, W, H);
		CHECK(px && pixel(px, W, 16, 32) == 0xff0000ffu && pixel(px, W, 48, 32) == 0x0000ffffu, "indexed %d: %08x %08x", indexed,
		      px ? pixel(px, W, 16, 32) : 0, px ? pixel(px, W, 48, 32) : 0);
	}
	gfxDestroyTexture(d, t);
}

static void testDepth(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	GfxTexture* t = target(d, W, H, GFX_FORMAT_RGBA8);
	// Once with a depth target that's kept, and once with one only the pass has (transient and discarded).
	for (int transient = 0; transient < 2; ++transient) {
		GfxTexture* z = gfxCreateTexture(d, &(struct GfxTextureInfo) { W, H, GFX_FORMAT_DEPTH,
		                                                               GFX_TEXTURE_TARGET | (transient ? GFX_TEXTURE_TRANSIENT : 0), 1 });
		CHECK(z, "no depth: %s", gfxError(d));
		struct GfxPass pass = cleared(t, 0, 0, 0, 1);
		pass.depth = (struct GfxTarget) { z, GFX_CLEAR, transient, { 1.0f } };
		gfxBeginPass(d, &pass);
		struct GfxState s = colorState();
		s.depthTest = s.depthWrite = true, s.depthCompare = GFX_LESS;
		gfxUse(d, p->color, &s);
		depthOf(d, 0.5f);
		quad(d, -1, -1, 1, 1, 0x00ff00ffu, false);
		depthOf(d, 0.8f);
		quad(d, -1, -1, 1, 1, 0xff0000ffu, false);
		depthOf(d, 0.2f);
		quad(d, -1, -1, 0, 1, 0x0000ffffu, false);
		gfxEndPass(d);
		const uint8_t* px = readAll(d, r, t, W, H);
		CHECK(px && pixel(px, W, 16, 32) == 0x0000ffffu && pixel(px, W, 48, 32) == 0x00ff00ffu, "transient %d: %08x %08x", transient,
		      px ? pixel(px, W, 16, 32) : 0, px ? pixel(px, W, 48, 32) : 0);
		gfxDestroyTexture(d, z);
	}

	// A pass with depth alone draws the left half at 0.25. It has no colors, so the pipeline has no blend
	// state to set. Then a pass with color draws a quad at 0.5 against that depth, which must only cover the
	// right half.
	{
		GfxTexture* z = gfxCreateTexture(d, &(struct GfxTextureInfo) { W, H, GFX_FORMAT_DEPTH, GFX_TEXTURE_TARGET, 1 });
		CHECK(z, "no depth: %s", gfxError(d));
		// A program that writes no color and reads only the position, because the validation layer warns
		// about anything unused.
		GfxProgram* depthOnly = gfxCreateProgram(d, &(struct GfxProgramInfo) { .vertex = GFX_CODE(depth_vert), .fragment = GFX_CODE(empty_frag),
		                                                                         .constantBytes = 4, .name = "depth only" });
		CHECK(depthOnly, "no depth-only program: %s", gfxError(d));
		gfxBeginPass(d, &(struct GfxPass) { .depth = { z, GFX_CLEAR, false, { 1.0f } } });
		struct GfxState s = { .stride = sizeof(struct Vertex) };
		s.attributes[0] = (struct GfxVertexAttribute) { GFX_FLOAT2, 0, 0 };
		s.depthTest = s.depthWrite = true, s.depthCompare = GFX_ALWAYS, s.noWrite = 15;
		gfxUse(d, depthOnly, &s);
		depthOf(d, 0.25f);
		quad(d, -1, -1, 0, 1, 0xffffffffu, false);
		gfxEndPass(d);
		gfxDestroyProgram(d, depthOnly);
		struct GfxPass pass = cleared(t, 0, 0, 0, 1);
		pass.depth = (struct GfxTarget) { z, GFX_LOAD, false, { 0 } };
		gfxBeginPass(d, &pass);
		s = colorState();
		s.depthTest = true, s.depthCompare = GFX_LESS;
		gfxUse(d, p->color, &s);
		depthOf(d, 0.5f);
		quad(d, -1, -1, 1, 1, 0x00ff00ffu, false);
		gfxEndPass(d);
		const uint8_t* px = readAll(d, r, t, W, H);
		CHECK(px && pixel(px, W, 16, 32) == 0x000000ffu && pixel(px, W, 48, 32) == 0x00ff00ffu, "depth alone: %08x %08x", px ? pixel(px, W, 16, 32) : 0,
		      px ? pixel(px, W, 48, 32) : 0);
		gfxDestroyTexture(d, z);
	}

	// Stencil: mark the left half, then draw only where it's marked.
	GfxTexture* z = gfxCreateTexture(d, &(struct GfxTextureInfo) { W, H, GFX_FORMAT_DEPTH_STENCIL, GFX_TEXTURE_TARGET, 1 });
	CHECK(z, "no depth and stencil: %s", gfxError(d));
	struct GfxPass pass = cleared(t, 0, 0, 0, 1);
	pass.depth = (struct GfxTarget) { z, GFX_CLEAR, false, { 1.0f, 0.0f } };
	gfxBeginPass(d, &pass);
	struct GfxState s = colorState();
	s.stencil = true, s.stencilCompare = GFX_ALWAYS, s.stencilPass = GFX_REPLACE, s.stencilRead = s.stencilWrite = 0xff, s.noWrite = 15;
	gfxUse(d, p->color, &s);
	gfxStencilReference(d, 1);
	depthOf(d, 0.0f);
	quad(d, -1, -1, 0, 1, 0xffffffffu, false);
	s.stencilCompare = GFX_EQUAL, s.stencilPass = GFX_KEEP, s.noWrite = 0;
	gfxUse(d, p->color, &s);
	quad(d, -1, -1, 1, 1, 0xffff00ffu, false);
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, t, W, H);
	CHECK(px && pixel(px, W, 16, 32) == 0xffff00ffu && pixel(px, W, 48, 32) == 0x000000ffu, "stencil: %08x %08x", px ? pixel(px, W, 16, 32) : 0,
	      px ? pixel(px, W, 48, 32) : 0);
	gfxDestroyTexture(d, z);

	// Copies depth and stencil into a texture twice as wide, then draws against the copy. The left half is
	// marked in stencil at depth 0.25, and the right half stays at depth 1. A quad at 0.5 is drawn only where
	// both stencil and depth let it, which is nowhere. One at 0.1 is drawn where the stencil lets it, which
	// is the left half.
	z = gfxCreateTexture(d, &(struct GfxTextureInfo) { W, H, GFX_FORMAT_DEPTH_STENCIL, GFX_TEXTURE_TARGET, 1 });
	GfxTexture* wide = gfxCreateTexture(d, &(struct GfxTextureInfo) { 2 * W, H, GFX_FORMAT_DEPTH_STENCIL, GFX_TEXTURE_TARGET, 1 });
	CHECK(z && wide, "no depth and stencil: %s", gfxError(d));
	pass = cleared(t, 0, 0, 0, 1);
	pass.depth = (struct GfxTarget) { z, GFX_CLEAR, false, { 1.0f, 0.0f } };
	gfxBeginPass(d, &pass);
	s = colorState();
	s.depthTest = s.depthWrite = true, s.depthCompare = GFX_ALWAYS, s.noWrite = 15;
	s.stencil = true, s.stencilCompare = GFX_ALWAYS, s.stencilPass = GFX_REPLACE, s.stencilRead = s.stencilWrite = 0xff;
	gfxUse(d, p->color, &s);
	gfxStencilReference(d, 1);
	depthOf(d, 0.25f);
	quad(d, -1, -1, 0, 1, 0xffffffffu, false);
	gfxEndPass(d);
	gfxCopyTexture(d, wide, W, 0, z, 0, 0, W, H);
	GfxTexture* t2 = target(d, 2 * W, H, GFX_FORMAT_RGBA8);
	pass = cleared(t2, 0, 0, 0, 1);
	pass.depth = (struct GfxTarget) { wide, GFX_LOAD, false, { 0 } };
	gfxBeginPass(d, &pass);
	s = colorState();
	s.depthTest = true, s.depthCompare = GFX_LESS;
	s.stencil = true, s.stencilCompare = GFX_EQUAL, s.stencilRead = s.stencilWrite = 0xff;
	gfxUse(d, p->color, &s);
	gfxStencilReference(d, 1);
	depthOf(d, 0.5f);
	quad(d, -1, -1, 1, 1, 0xff0000ffu, false);
	depthOf(d, 0.1f);
	quad(d, -1, -1, 1, 1, 0x00ff00ffu, false);
	gfxEndPass(d);
	GfxReadback* r2 = gfxCreateReadback(d, 2 * W * H * 4);
	px = r2 ? readAll(d, r2, t2, 2 * W, H) : NULL;
	CHECK(px && pixel(px, 2 * W, W + 16, 32) == 0x00ff00ffu && pixel(px, 2 * W, W + 48, 32) == 0x000000ffu && pixel(px, 2 * W, 16, 32) == 0x000000ffu,
	      "depth copied: %08x %08x %08x", px ? pixel(px, 2 * W, W + 16, 32) : 0, px ? pixel(px, 2 * W, W + 48, 32) : 0, px ? pixel(px, 2 * W, 16, 32) : 0);
	gfxDestroyReadback(d, r2);
	gfxDestroyTexture(d, t2);
	gfxDestroyTexture(d, wide);

	// Clears the stencil alone. All of the target is marked at depth 0.25, then the left half's stencil is
	// cleared. A quad at 0.5 is drawn where the stencil is clear, which is nowhere because the depth stayed.
	// One at 0.1 is drawn where it's marked, which is the right half.
	pass = cleared(t, 0, 0, 0, 1);
	pass.depth = (struct GfxTarget) { z, GFX_CLEAR, false, { 1.0f, 0.0f } };
	gfxBeginPass(d, &pass);
	s = colorState();
	s.depthTest = s.depthWrite = true, s.depthCompare = GFX_ALWAYS, s.noWrite = 15;
	s.stencil = true, s.stencilCompare = GFX_ALWAYS, s.stencilPass = GFX_REPLACE, s.stencilRead = s.stencilWrite = 0xff;
	gfxUse(d, p->color, &s);
	gfxStencilReference(d, 1);
	depthOf(d, 0.25f);
	quad(d, -1, -1, 1, 1, 0xffffffffu, false);
	gfxClearRect(d, GFX_CLEAR_STENCIL, 0, 0, W / 2, H, (const float[4]) { 0, 0, 0, 0 });
	s = colorState();
	s.depthTest = true, s.depthCompare = GFX_LESS;
	s.stencil = true, s.stencilCompare = GFX_EQUAL, s.stencilRead = s.stencilWrite = 0xff;
	gfxUse(d, p->color, &s);
	gfxStencilReference(d, 0);
	depthOf(d, 0.5f);
	quad(d, -1, -1, 1, 1, 0xff0000ffu, false);
	gfxStencilReference(d, 1);
	depthOf(d, 0.1f);
	quad(d, -1, -1, 1, 1, 0x00ff00ffu, false);
	gfxEndPass(d);
	px = readAll(d, r, t, W, H);
	CHECK(px && pixel(px, W, 16, 32) == 0x000000ffu && pixel(px, W, 48, 32) == 0x00ff00ffu, "stencil cleared: %08x %08x", px ? pixel(px, W, 16, 32) : 0,
	      px ? pixel(px, W, 48, 32) : 0);
	gfxDestroyTexture(d, z);
	gfxDestroyTexture(d, t);
}

static void testBlend(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	GfxTexture* t = target(d, W, H, GFX_FORMAT_RGBA8);
	beginCleared(d, t, 0, 0, 1, 1);
	struct GfxState s = colorState();
	s.blend = true;
	s.colorSrc = GFX_SRC_ALPHA, s.colorDst = GFX_ONE_MINUS_SRC_ALPHA, s.colorOp = GFX_ADD;
	s.alphaSrc = GFX_ONE, s.alphaDst = GFX_ZERO, s.alphaOp = GFX_ADD;
	gfxUse(d, p->color, &s);
	depthOf(d, 0.0f);
	quad(d, -1, -1, 1, 1, 0xff000080u, false);
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, t, W, H);
	CHECK(px && near(pixel(px, W, 32, 32), 0x80007f80u, 2), "blended %08x", px ? pixel(px, W, 32, 32) : 0);
	gfxDestroyTexture(d, t);
}

// Draws the textured program over the target with texture t, nearest filtering, tinted white.
static void drawTextured(GfxDevice* d, struct Programs* p, GfxTexture* t, uint32_t mode) {
	struct GfxState s = { 0 };
	s.specs[0] = mode;
	gfxUse(d, p->textured, &s);
	gfxBindTexture(d, 0, t, (struct GfxSampler) { 0 });
	GfxRef tint;
	float* white = gfxStream(d, 16, 0, &tint);
	white[0] = white[1] = white[2] = white[3] = 1.0f;
	gfxBindBuffer(d, 1, tint, 16);
	gfxDraw(d, 3, 0);
}

// A program whose fragment stage needs a newer GLSL than its vertex stage, for a gather. It must draw, and
// on GL it's linked at the newer version.
static void testGather(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	(void) p;
	GfxProgram* gather = gfxCreateProgram(d, &(struct GfxProgramInfo) { .vertex = GFX_CODE(screen_vert), .fragment = GFX_CODE(gather_frag),
	                                                                     .bindings = { [0] = GFX_BIND_TEXTURE }, .name = "gather" });
	CHECK(gather, "no gather program: %s", gfxError(d));
	if (!gather) {
		return;
	}
	GfxTexture* out = target(d, 8, 8, GFX_FORMAT_RGBA8);
	GfxTexture* t = gfxCreateTexture(d, &(struct GfxTextureInfo) { 2, 2, GFX_FORMAT_RGBA8, GFX_TEXTURE_SAMPLED, 1 });
	static const uint8_t texels[2][2][4] = { { { 10, 0, 0, 255 }, { 20, 0, 0, 255 } }, { { 30, 0, 0, 255 }, { 40, 0, 0, 255 } } };
	gfxUploadTexture(d, t, 0, 0, 2, 2, texels, 0);
	beginCleared(d, out, 0, 0, 0, 0);
	struct GfxState s = { 0 };
	gfxUse(d, gather, &s);
	gfxBindTexture(d, 0, t, (struct GfxSampler) { 0 });
	gfxDraw(d, 3, 0);
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, out, 8, 8);
	CHECK(px, "no readback");
	// Gather's order, around texel 0,0: below-left, below-right, right, then 0,0 itself.
	CHECK(px && pixel(px, 8, 3, 3) == 0x1e28140au, "gathered 0x%08x, not 0x1e28140a", px ? pixel(px, 8, 3, 3) : 0);
	gfxDestroyTexture(d, t);
	gfxDestroyTexture(d, out);
	gfxDestroyProgram(d, gather);
}

// A texture with two 32-bit integers per pixel (RG32UI) is uploaded, sampled, cleared, drawn into (the left
// half) and read back.
static void testPairs(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	(void) p;
	GfxProgram* pairs = gfxCreateProgram(d, &(struct GfxProgramInfo) { .vertex = GFX_CODE(screen_vert), .fragment = GFX_CODE(pairs_frag),
	                                                                    .bindings = { [0] = GFX_BIND_TEXTURE }, .name = "pairs" });
	CHECK(pairs, "no pairs program: %s", gfxError(d));
	if (!pairs) {
		return;
	}
	GfxTexture* out = target(d, 8, 8, GFX_FORMAT_RG32UI);
	GfxTexture* t = gfxCreateTexture(d, &(struct GfxTextureInfo) { 2, 2, GFX_FORMAT_RG32UI, GFX_TEXTURE_SAMPLED, 1 });
	static const uint32_t texels[2][2][2] = { { { 0x80000000u, 0x7FFFFFF0u }, { 0x80000010u, 0x7FFFFF00u } },
		                                      { { 0x80000100u, 0x7FFFF000u }, { 0x80001000u, 0x7FFF0000u } } };
	gfxUploadTexture(d, t, 0, 0, 2, 2, texels, 0);
	beginCleared(d, out, 7, 9, 0, 0);
	gfxUse(d, pairs, &(struct GfxState) { 0 });
	gfxBindTexture(d, 0, t, (struct GfxSampler) { 0 });
	gfxScissor(d, 0, 0, 4, 8);
	gfxDraw(d, 3, 0);
	gfxEndPass(d);
	const uint32_t* px = (const uint32_t*) readAll(d, r, out, 8, 8);
	CHECK(px, "no readback");
	static const struct {
		int x, y;
		uint32_t pair[2];
	} wanted[] = { { 2, 3, { 0x80000102u, 0x7FFFF003u } }, { 3, 2, { 0x80000013u, 0x7FFFFF02u } }, { 6, 1, { 7, 9 } } };
	for (size_t i = 0; px && i < sizeof wanted / sizeof *wanted; ++i) {
		const uint32_t* got = px + ((size_t) wanted[i].y * 8 + (size_t) wanted[i].x) * 2;
		CHECK(got[0] == wanted[i].pair[0] && got[1] == wanted[i].pair[1], "RG32UI at %d,%d: 0x%08x 0x%08x, not 0x%08x 0x%08x", wanted[i].x,
		      wanted[i].y, got[0], got[1], wanted[i].pair[0], wanted[i].pair[1]);
	}
	gfxDestroyTexture(d, t);
	gfxDestroyTexture(d, out);
	gfxDestroyProgram(d, pairs);
}

static void testTextures(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	GfxTexture* out = target(d, 8, 8, GFX_FORMAT_RGBA8);
	// RGBA8, with a color of its own in each texel.
	GfxTexture* t = gfxCreateTexture(d, &(struct GfxTextureInfo) { 4, 4, GFX_FORMAT_RGBA8, GFX_TEXTURE_SAMPLED, 1 });
	uint8_t texels[4][4][4];
	for (int y = 0; y < 4; ++y) {
		for (int x = 0; x < 4; ++x) {
			uint8_t const c[4] = { (uint8_t) (x * 80), (uint8_t) (y * 80), (uint8_t) (255 - x * 60), 255 };
			memcpy(texels[y][x], c, 4);
		}
	}
	gfxUploadTexture(d, t, 0, 0, 4, 4, texels, 0);
	beginCleared(d, out, 0, 0, 0, 0);
	drawTextured(d, p, t, 0);
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, out, 8, 8);
	CHECK(px, "no readback");
	for (int y = 0; y < 8; ++y) {
		for (int x = 0; x < 8; ++x) {
			uint8_t const* c = texels[y / 2][x / 2];
			uint32_t const want = (uint32_t) c[0] << 24 | (uint32_t) c[1] << 16 | (uint32_t) c[2] << 8 | c[3];
			CHECK(pixel(px, 8, x, y) == want, "RGBA8 at %d,%d: %08x, not %08x", x, y, pixel(px, 8, x, y), want);
		}
	}
	gfxDestroyTexture(d, t);

	// RGB565 (red in the top bits) and BGRA8 (libretro's XRGB8888 bytes).
	static const uint16_t pixels565[4] = { 0xf800, 0x07e0, 0x001f, 0xffff };
	static const uint8_t pixelsBgra[4][4] = { { 0, 0, 255, 255 }, { 0, 255, 0, 255 }, { 255, 0, 0, 255 }, { 255, 255, 255, 255 } };
	static const uint32_t want[4] = { 0xff0000ffu, 0x00ff00ffu, 0x0000ffffu, 0xffffffffu };
	for (int bgra = 0; bgra < 2; ++bgra) {
		t = gfxCreateTexture(d, &(struct GfxTextureInfo) { 2, 2, bgra ? GFX_FORMAT_BGRA8 : GFX_FORMAT_RGB565, GFX_TEXTURE_SAMPLED, 1 });
		CHECK(t, "no texture: %s", gfxError(d));
		gfxUploadTexture(d, t, 0, 0, 2, 2, bgra ? (const void*) pixelsBgra : (const void*) pixels565, 0);
		beginCleared(d, out, 0, 0, 0, 0);
		drawTextured(d, p, t, 0);
		gfxEndPass(d);
		px = readAll(d, r, out, 8, 8);
		CHECK(px, "no readback");
		for (int i = 0; i < 4; ++i) {
			uint32_t const got = pixel(px, 8, (i % 2) * 4 + 1, (i / 2) * 4 + 1);
			CHECK(got == want[i], "%s texel %d: %08x", bgra ? "BGRA8" : "RGB565", i, got);
		}
		gfxDestroyTexture(d, t);
	}
	gfxDestroyTexture(d, out);
}

// A draw that reads no vertex buffer, on a device that has never had one (this is the first test), and
// first in its command buffer, the way the app's picture is drawn. Its pipeline has no vertex binding, so
// it has no stride for one, whether that's dynamic state or not.
static void testNoVertices(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	GfxTexture* out = target(d, 8, 8, GFX_FORMAT_RGBA8);
	GfxTexture* t = gfxCreateTexture(d, &(struct GfxTextureInfo) { 1, 1, GFX_FORMAT_RGBA8, GFX_TEXTURE_SAMPLED, 1 });
	CHECK(out && t, "no texture: %s", gfxError(d));
	static const uint8_t texel[4] = { 10, 200, 30, 255 };
	gfxUploadTexture(d, t, 0, 0, 1, 1, texel, 0);
	gfxFinish(d);
	beginCleared(d, out, 0, 0, 0, 0);
	drawTextured(d, p, t, 0);
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, out, 8, 8);
	CHECK(px && pixel(px, 8, 3, 3) == 0x0ac81effu, "drawn %08x", px ? pixel(px, 8, 3, 3) : 0);
	gfxDestroyTexture(d, t);
	gfxDestroyTexture(d, out);
}

// Uploads to a texture the pass has already drawn with. The upload must happen in order, and the pass must
// carry on after it.
static void testUploadInPass(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	GfxTexture* out = target(d, W, H, GFX_FORMAT_RGBA8);
	GfxTexture* t = gfxCreateTexture(d, &(struct GfxTextureInfo) { 1, 1, GFX_FORMAT_RGBA8, GFX_TEXTURE_SAMPLED, 1 });
	static const uint8_t red[4] = { 255, 0, 0, 255 }, green[4] = { 0, 255, 0, 255 };
	gfxUploadTexture(d, t, 0, 0, 1, 1, red, 0);
	beginCleared(d, out, 0, 0, 0, 1);
	gfxScissor(d, 0, 0, W / 2, H);
	drawTextured(d, p, t, 0);
	gfxUploadTexture(d, t, 0, 0, 1, 1, green, 0);
	gfxScissor(d, W / 2, 0, W / 2, H);
	drawTextured(d, p, t, 0);
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, out, W, H);
	CHECK(px && pixel(px, W, 16, 32) == 0xff0000ffu && pixel(px, W, 48, 32) == 0x00ff00ffu, "%08x %08x", px ? pixel(px, W, 16, 32) : 0,
	      px ? pixel(px, W, 48, 32) : 0);
	gfxDestroyTexture(d, t);
	gfxDestroyTexture(d, out);
}

static void testSpecs(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	GfxTexture* out = target(d, W, H, GFX_FORMAT_RGBA8);
	GfxTexture* t = gfxCreateTexture(d, &(struct GfxTextureInfo) { 1, 1, GFX_FORMAT_RGBA8, GFX_TEXTURE_SAMPLED, 1 });
	static const uint8_t white[4] = { 255, 255, 255, 255 };
	gfxUploadTexture(d, t, 0, 0, 1, 1, white, 0);
	beginCleared(d, out, 0, 0, 0, 1);
	gfxScissor(d, 0, 0, W / 2, H);
	drawTextured(d, p, t, 0);
	gfxScissor(d, W / 2, 0, W / 2, H);
	drawTextured(d, p, t, 1);
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, out, W, H);
	CHECK(px && pixel(px, W, 16, 32) == 0xffffffffu && pixel(px, W, 48, 32) == 0xff00ffffu, "%08x %08x", px ? pixel(px, W, 16, 32) : 0,
	      px ? pixel(px, W, 48, 32) : 0);
	gfxDestroyTexture(d, t);
	gfxDestroyTexture(d, out);
}

static void testCompute(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	enum { WORDS = 256 };
	GfxBuffer* b = gfxCreateBuffer(d, &(struct GfxBufferInfo) { WORDS * 4, GFX_BUFFER_STORAGE, GFX_MEMORY_GPU });
	CHECK(b, "no buffer: %s", gfxError(d));
	for (uint32_t add = 7; add <= 8; ++add) {
		struct GfxState s = { 0 };
		s.specs[0] = 3;
		gfxUse(d, p->fill, &s);
		gfxConstants(d, &add, sizeof add);
		gfxBindBuffer(d, 0, (GfxRef) { b, 0 }, WORDS * 4);
		gfxDispatch(d, WORDS / 64, 1, 1);
		gfxReadBuffer(d, r, (GfxRef) { b, 0 }, WORDS * 4);
		const uint32_t* words = gfxReadbackWait(d, r);
		CHECK(words, "no readback");
		for (uint32_t i = 0; i < WORDS; ++i) {
			CHECK(words[i] == i * 3 + add, "word %u is %u", i, words[i]);
		}
	}
	// An update after the dispatch must happen in order with it.
	static const uint32_t five[4] = { 5, 5, 5, 5 };
	gfxUpdateBuffer(d, b, 16, five, sizeof five);
	gfxReadBuffer(d, r, (GfxRef) { b, 0 }, 32);
	const uint32_t* words = gfxReadbackWait(d, r);
	CHECK(words && words[3] == 3 * 3 + 8 && words[4] == 5 && words[7] == 5, "updated: %u %u %u", words ? words[3] : 0, words ? words[4] : 0,
	      words ? words[7] : 0);
	gfxDestroyBuffer(d, b);
}

// A compute program writes the vertices of points, drawn after it into a 16-bit integer target. Two points
// land on each of 16x8 pixels, and the later one must be the one left; the points marked to be left out
// must leave nothing. With framebuffer fetch, each point reads what the one before it left.
static void testComputedPoints(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	(void) p;
	enum { POINTS = 320 };
	bool const fetch = gfxCaps(d)->framebufferFetch;
	GfxProgram* make = gfxCreateProgram(d, &(struct GfxProgramInfo) { .compute = GFX_CODE(points_comp), .bindings = { [0] = GFX_BIND_STORAGE },
	                                                                  .name = "points' vertices" });
	GfxProgram* draw = gfxCreateProgram(d, &(struct GfxProgramInfo) { .vertex = GFX_CODE(points_vert), .fragment = GFX_CODE(points_frag),
	                                                                  .name = "points" });
	GfxProgram* drawFetching = fetch ? gfxCreateProgram(d, &(struct GfxProgramInfo) { .vertex = GFX_CODE(points_vert), .fragment = GFX_CODE(fetch_points_frag),
	                                                                                  .bindings = { [0] = GFX_BIND_TARGET }, .name = "fetching points" })
	                                 : NULL;
	GfxBuffer* b = gfxCreateBuffer(d, &(struct GfxBufferInfo) { POINTS * 8, GFX_BUFFER_STORAGE | GFX_BUFFER_VERTEX, GFX_MEMORY_GPU });
	GfxTexture* t = gfxCreateTexture(d, &(struct GfxTextureInfo) { W, H, GFX_FORMAT_R16UI,
	                                                               GFX_TEXTURE_TARGET | GFX_TEXTURE_SAMPLED | (fetch ? GFX_TEXTURE_FETCHED : 0), 1 });
	CHECK(make && draw && (!fetch || drawFetching) && b && t, "no programs, buffer or target: %s", gfxError(d));
	gfxUse(d, make, &(struct GfxState) { 0 });
	gfxBindBuffer(d, 0, (GfxRef) { b, 0 }, POINTS * 8);
	gfxDispatch(d, POINTS / 64, 1, 1);
	struct GfxState s = { .stride = 8, .topology = GFX_POINTS };
	s.attributes[0] = (struct GfxVertexAttribute) { GFX_UINT2, 0, 0 };
	for (int fetching = 0; fetching <= (int) fetch; ++fetching) {
		beginCleared(d, t, 1, 0, 0, 0);
		gfxUse(d, fetching ? drawFetching : draw, &s);
		gfxBindVertices(d, (GfxRef) { b, 0 });
		gfxDraw(d, POINTS, 0);
		gfxEndPass(d);
		const uint16_t* px = (const uint16_t*) readAll(d, r, t, W, H);
		CHECK(px, "no readback");
		for (int y = 0; y < 9; ++y) {
			for (int x = 0; x < 17; ++x) {
				int want = 1;
				if (x < 16 && y < 8) {
					int const first = ((y * 16 + x) & 7) + 1, second = first + 7;
					want = fetching ? (((1 << 4) | first) << 4) | second : second;
				}
				CHECK(px[y * W + x] == want, "%s, pixel %d,%d: %d, not %d", fetching ? "fetching" : "not fetching", x, y, px[y * W + x], want);
			}
		}
	}
	gfxDestroyTexture(d, t);
	gfxDestroyBuffer(d, b);
	gfxDestroyProgram(d, make);
	gfxDestroyProgram(d, draw);
	if (drawFetching) {
		gfxDestroyProgram(d, drawFetching);
	}
}

// Neighbouring invocations store bytes and halfwords (8- and 16-bit storage), if the GPU has it.
static void testSmallStorage(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	(void) p;
	if (!gfxCaps(d)->smallStorage) {
		return;
	}
	enum { SIZE = 1536 };
	GfxProgram* small = gfxCreateProgram(d, &(struct GfxProgramInfo) { .compute = GFX_CODE(small_comp), .bindings = { [0] = GFX_BIND_STORAGE },
	                                                                    .name = "small" });
	GfxBuffer* b = gfxCreateBuffer(d, &(struct GfxBufferInfo) { SIZE, GFX_BUFFER_STORAGE, GFX_MEMORY_GPU });
	CHECK(small && b, "no program or buffer: %s", gfxError(d));
	if (!small || !b) {
		return;
	}
	uint8_t start[SIZE];
	memset(start, 0xFF, sizeof start);
	for (int i = 0; i < 256; ++i) {
		start[1280 + i] = (uint8_t) (i * 3);
	}
	gfxUpdateBuffer(d, b, 0, start, SIZE);
	struct GfxState s = { 0 };
	gfxUse(d, small, &s);
	gfxBindBuffer(d, 0, (GfxRef) { b, 0 }, SIZE);
	gfxDispatch(d, 256 / 64, 1, 1);
	gfxReadBuffer(d, r, (GfxRef) { b, 0 }, SIZE);
	const uint8_t* got = gfxReadbackWait(d, r);
	CHECK(got, "no readback");
	for (int i = 0; got && i < 256; ++i) {
		uint16_t half, sum;
		memcpy(&half, got + 256 + 2 * i, 2);
		memcpy(&sum, got + 768 + 2 * i, 2);
		CHECK(got[i] == (uint8_t) (i * 7 + 1), "byte %d is %u", i, got[i]);
		CHECK(half == (uint16_t) ((i * 257) ^ 0x1234), "halfword %d is 0x%04x", 128 + i, half);
		CHECK(sum == (uint8_t) (i * 3) + 1, "halfword %d is %u", 384 + i, sum);
	}
	gfxDestroyBuffer(d, b);
	gfxDestroyProgram(d, small);
}

// 16-bit integer and float arithmetic in a program, where the GPU has it.
static void testSmallMath(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	(void) p;
	if (!gfxCaps(d)->smallMath) {
		return;
	}
	enum { WORDS = 256 };
	GfxProgram* half = gfxCreateProgram(d, &(struct GfxProgramInfo) { .compute = GFX_CODE(half_comp), .bindings = { [0] = GFX_BIND_STORAGE },
	                                                                   .name = "half" });
	GfxBuffer* b = gfxCreateBuffer(d, &(struct GfxBufferInfo) { WORDS * 4, GFX_BUFFER_STORAGE, GFX_MEMORY_GPU });
	CHECK(half && b, "no program or buffer: %s", gfxError(d));
	if (!half || !b) {
		return;
	}
	struct GfxState s = { 0 };
	gfxUse(d, half, &s);
	gfxBindBuffer(d, 0, (GfxRef) { b, 0 }, WORDS * 4);
	gfxDispatch(d, WORDS / 64, 1, 1);
	gfxReadBuffer(d, r, (GfxRef) { b, 0 }, WORDS * 4);
	const uint32_t* words = gfxReadbackWait(d, r);
	CHECK(words, "no readback");
	for (uint32_t i = 0; words && i < WORDS; ++i) {
		// Builds i / 4 + 0.5 as fp16, with an exponent and 10 bits of mantissa.
		float m = (float) i * 0.25f + 0.5f;
		int e = 0;
		for (; m >= 2.0f; m *= 0.5f) {
			++e;
		}
		for (; m < 1.0f; m *= 2.0f) {
			--e;
		}
		uint32_t const bits = (uint32_t) (e + 15) << 10 | (uint32_t) ((m - 1.0f) * 1024.0f);
		CHECK((words[i] & 0xFFFF) == i * 3 + 1 && words[i] >> 16 == bits, "word %u is 0x%08x, not 0x%04x%04x", i, words[i], bits, i * 3 + 1);
	}
	gfxDestroyBuffer(d, b);
	gfxDestroyProgram(d, half);
}

// atomicMax and atomicAdd on 64-bit words in a storage buffer, where the GPU has them.
static void testAtomics64(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	(void) p;
	if (!gfxCaps(d)->atomics64) {
		return;
	}
	enum { INVOCATIONS = 256 };
	GfxProgram* wide = gfxCreateProgram(d, &(struct GfxProgramInfo) { .compute = GFX_CODE(wide_comp), .bindings = { [0] = GFX_BIND_STORAGE },
	                                                                   .name = "wide" });
	GfxBuffer* b = gfxCreateBuffer(d, &(struct GfxBufferInfo) { 5 * 8, GFX_BUFFER_STORAGE, GFX_MEMORY_GPU });
	CHECK(wide && b, "no program or buffer: %s", gfxError(d));
	if (!wide || !b) {
		return;
	}
	uint64_t want[5] = { 0 };
	for (uint32_t i = 0; i < INVOCATIONS; ++i) {
		uint64_t const value = (uint64_t) (i / 64) << 32 | (uint32_t) (i * 2654435761u);
		want[i % 4] = value > want[i % 4] ? value : want[i % 4];
		want[4] += 0x80000001u;
	}
	gfxUpdateBuffer(d, b, 0, (const uint64_t[5]) { 0 }, 5 * 8);
	struct GfxState s = { 0 };
	gfxUse(d, wide, &s);
	gfxBindBuffer(d, 0, (GfxRef) { b, 0 }, 5 * 8);
	gfxDispatch(d, INVOCATIONS / 64, 1, 1);
	gfxReadBuffer(d, r, (GfxRef) { b, 0 }, 5 * 8);
	const uint8_t* got = gfxReadbackWait(d, r);
	CHECK(got, "no readback");
	for (int i = 0; got && i < 5; ++i) {
		uint64_t word;
		memcpy(&word, got + 8 * i, 8);
		CHECK(word == want[i], "word %d is 0x%016llx, not 0x%016llx", i, (unsigned long long) word, (unsigned long long) want[i]);
	}
	gfxDestroyBuffer(d, b);
	gfxDestroyProgram(d, wide);
}

static void testClearRect(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	(void) p;
	GfxTexture* t = target(d, W, H, GFX_FORMAT_RGBA8);
	beginCleared(d, t, 0, 0, 0, 1);
	gfxClearRect(d, 0, 0, 0, 16, 16, (const float[4]) { 1, 1, 1, 1 });
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, t, W, H);
	CHECK(px && pixel(px, W, 8, 8) == 0xffffffffu && pixel(px, W, 32, 32) == 0x000000ffu, "%08x %08x", px ? pixel(px, W, 8, 8) : 0,
	      px ? pixel(px, W, 32, 32) : 0);
	gfxDestroyTexture(d, t);
}

static void testCopies(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	(void) p;
	GfxTexture* a = gfxCreateTexture(d, &(struct GfxTextureInfo) { 4, 4, GFX_FORMAT_RGBA8, GFX_TEXTURE_SAMPLED, 1 });
	GfxTexture* b = gfxCreateTexture(d, &(struct GfxTextureInfo) { 4, 4, GFX_FORMAT_RGBA8, GFX_TEXTURE_SAMPLED, 1 });
	GfxTexture* big = gfxCreateTexture(d, &(struct GfxTextureInfo) { 8, 8, GFX_FORMAT_RGBA8, GFX_TEXTURE_SAMPLED, 1 });
	uint32_t texels[16];
	for (int i = 0; i < 16; ++i) {
		uint8_t const c[4] = { (uint8_t) (i * 16), (uint8_t) (255 - i * 16), (uint8_t) i, 255 };
		memcpy(&texels[i], c, 4);
	}
	gfxUploadTexture(d, a, 0, 0, 4, 4, texels, 0);
	gfxCopyTexture(d, b, 0, 0, a, 0, 0, 4, 4);
	const uint8_t* px = readAll(d, r, b, 4, 4);
	CHECK(px && !memcmp(px, texels, sizeof texels), "the copy isn't the original");
	gfxBlitTexture(d, big, (const int[4]) { 0, 0, 8, 8 }, a, (const int[4]) { 0, 0, 4, 4 }, GFX_NEAREST);
	px = readAll(d, r, big, 8, 8);
	CHECK(px, "no readback");
	for (int y = 0; y < 8; ++y) {
		for (int x = 0; x < 8; ++x) {
			CHECK(!memcmp(px + (y * 8 + x) * 4, &texels[(y / 2) * 4 + x / 2], 4), "blit at %d,%d", x, y);
		}
	}
	gfxDestroyTexture(d, a);
	gfxDestroyTexture(d, b);
	gfxDestroyTexture(d, big);
}

// Draws more frames than there are turns, each in its own color, and streams enough to go past a turn's
// first stream.
static void testFrames(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	GfxTexture* t = target(d, W, H, GFX_FORMAT_RGBA8);
	struct GfxState const s = colorState();
	for (int frame = 0; frame < 8; ++frame) {
		GfxRef big;
		uint8_t* filler = gfxStream(d, 9 << 20, 0, &big);
		CHECK(filler, "no stream: %s", gfxError(d));
		filler[0] = (uint8_t) frame;
		beginCleared(d, t, (float) frame / 8.0f, 0, 0, 1);
		gfxUse(d, p->color, &s);
		depthOf(d, 0.0f);
		quad(d, -1, -1, -0.5f, 1, 0x00ff00ffu, frame & 1);
		gfxEndPass(d);
		gfxFlush(d);
		const uint8_t* px = readAll(d, r, t, W, H);
		uint32_t const want = (uint32_t) (frame * 32) << 24 | 0xff;
		CHECK(px && near(pixel(px, W, 40, 32), want, 1) && pixel(px, W, 4, 32) == 0x00ff00ffu, "frame %d: %08x %08x", frame,
		      px ? pixel(px, W, 40, 32) : 0, px ? pixel(px, W, 4, 32) : 0);
	}
	gfxDestroyTexture(d, t);
}

// GPU timers. Each frame gets a time, taken in order once its turn is done. A timer that times nothing
// (stopped right after it starts) runs next to one around draws. Nothing can be taken before any frame is
// done.
static void testTimers(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	(void) r;
	if (!gfxCaps(d)->timers) {
		printf("[%s] no GPU timers\n", config);
		CHECK(!gfxCreateTimer(d), "a timer without caps.timers");
		return;
	}
	GfxTimer* frame = gfxCreateTimer(d);
	GfxTimer* empty = gfxCreateTimer(d);
	CHECK(frame && empty, "no timers: %s", gfxError(d));
	uint64_t ns = 0;
	CHECK(!gfxTimerTake(d, frame, &ns), "a time before any");
	GfxTexture* t = target(d, W, H, GFX_FORMAT_RGBA8);
	struct GfxState const s = colorState();
	bool const overlap = gfxCaps(d)->timersOverlap;
	int taken = 0, emptyTaken = 0;
	uint64_t total = 0;
	for (int f = 0; f < 12; ++f) {
		gfxTimerStart(d, frame);
		// Inside the frame's timer, where timers can overlap.
		if (overlap && f & 1) {
			gfxTimerStart(d, empty);
			gfxTimerStop(d, empty);
		}
		beginCleared(d, t, 0, 0, 0, 1);
		gfxUse(d, p->color, &s);
		depthOf(d, 0.0f);
		for (int i = 0; i < 64; ++i) {
			quad(d, -1, -1, 1, 1, 0x10203040u + (uint32_t) i, i & 1);
		}
		gfxEndPass(d);
		gfxTimerStop(d, frame);
		if (!overlap) {
			gfxTimerStart(d, empty);
			gfxTimerStop(d, empty);
		}
		gfxFlush(d);
		while (gfxTimerTake(d, frame, &ns)) {
			total += ns, ++taken;
		}
		while (gfxTimerTake(d, empty, &ns)) {
			++emptyTaken;
		}
	}
	gfxFinish(d);
	while (gfxTimerTake(d, frame, &ns)) {
		total += ns, ++taken;
	}
	while (gfxTimerTake(d, empty, &ns)) {
		++emptyTaken;
	}
	// GLES can lose times to a disjoint event. The others mustn't lose any.
	CHECK(taken > 0 && taken <= 12 && (taken == 12 || !overlap || strstr(gfxCaps(d)->renderer, "OpenGL ES")), "%d frame times", taken);
	CHECK(emptyTaken > 0, "no empty times");
	CHECK(total > 0, "frames took no GPU time");
	printf("[%s] GPU time: %.3f ms a frame over %d frames\n", config, (double) total / taken / 1e6, taken);
	gfxTimerStop(d, empty);
	gfxDestroyTimer(d, frame);
	gfxDestroyTimer(d, empty);
	gfxDestroyTimer(d, NULL);
	gfxDestroyTexture(d, t);
}

// Makes pipelines ahead of time on the worker thread, then draws with them.
static void testPrepare(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	struct GfxLayout const layout = { { GFX_FORMAT_RGBA8 }, GFX_FORMAT_NONE, 1 };
	struct GfxState states[3] = { colorState(), colorState(), colorState() };
	states[1].blend = true, states[1].colorSrc = states[1].alphaSrc = GFX_ONE;
	// quad's corners go clockwise on the target (y down), so with clockwise as front these are front faces.
	states[2].cull = GFX_CULL_BACK, states[2].clockwise = true;
	for (int i = 0; i < 3; ++i) {
		gfxPrepare(d, p->color, &states[i], &layout);
	}
	struct GfxState fill = { 0 };
	fill.specs[0] = 9;
	gfxPrepare(d, p->fill, &fill, NULL);
	// Each one is ready once the device says it's made, and asking doesn't wait. One that was never asked
	// for isn't ready.
	struct GfxState never = { 0 };
	never.specs[0] = 77;
	CHECK(!gfxPrepared(d, p->fill, &never, NULL), "a pipeline never asked for is ready");
	for (int i = 0; i < 3; ++i) {
		bool ready = false;
		for (int wait = 0; wait < 1000 && !(ready = gfxPrepared(d, p->color, &states[i], &layout)); ++wait) {
			nanosleep(&(struct timespec) { 0, 10 * 1000 * 1000 }, NULL);
		}
		CHECK(ready, "prepared %d isn't ready after ten seconds", i);
	}
	GfxTexture* t = target(d, W, H, GFX_FORMAT_RGBA8);
	for (int i = 0; i < 3; ++i) {
		beginCleared(d, t, 0, 0, 1, 1);
		gfxUse(d, p->color, &states[i]);
		depthOf(d, 0.0f);
		quad(d, -1, -1, 0, 1, 0xff0000ffu, false);
		gfxEndPass(d);
		const uint8_t* px = readAll(d, r, t, W, H);
		CHECK(px && pixel(px, W, 16, 32) == 0xff0000ffu, "prepared %d: %08x", i, px ? pixel(px, W, 16, 32) : 0);
	}
	gfxDestroyTexture(d, t);
	// The compute pipeline too. The dispatch waits for it, so none is still being made when the next test
	// counts its pipelines.
	GfxBuffer* b = gfxCreateBuffer(d, &(struct GfxBufferInfo) { 64 * 4, GFX_BUFFER_STORAGE, GFX_MEMORY_GPU });
	uint32_t const add = 1;
	gfxUse(d, p->fill, &fill);
	gfxConstants(d, &add, sizeof add);
	gfxBindBuffer(d, 0, (GfxRef) { b, 0 }, 64 * 4);
	gfxDispatch(d, 1, 1, 1);
	gfxReadBuffer(d, r, (GfxRef) { b, 0 }, 64 * 4);
	const uint32_t* words = gfxReadbackWait(d, r);
	CHECK(words && words[5] == 5 * 9 + 1, "the prepared compute pipeline's word 5: %u", words ? words[5] : 0);
	gfxDestroyBuffer(d, b);
}

// States that differ only in what dynamic state can set while the GPU draws (cull, depth and stencil
// tests, blend, write mask). With extended dynamic state 1 and 3 they need one pipeline for all of them.
// With 1 alone they need three, because blend and write mask are still part of the pipeline. Without
// either they need six. The picture must be the same each way.
static void testDynamic(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	(void) p;
	// A program of its own, so the pipelines counted are only this test's.
	GfxProgram* program = gfxCreateProgram(d, &(struct GfxProgramInfo) { .vertex = GFX_CODE(color_vert),
	                                                                     .fragment = GFX_CODE(color_frag), .constantBytes = 4,
	                                                                     .name = "dynamic" });
	GfxTexture* t = target(d, W, H, GFX_FORMAT_RGBA8);
	GfxTexture* z = gfxCreateTexture(d, &(struct GfxTextureInfo) { W, H, GFX_FORMAT_DEPTH_STENCIL, GFX_TEXTURE_TARGET, 1 });
	CHECK(program && t && z, "no program or targets: %s", gfxError(d));
	int const before = gfxVkPipelines(d);
	struct GfxPass pass = cleared(t, 0, 0, 0, 1);
	pass.depth = (struct GfxTarget) { z, GFX_CLEAR, false, { 1.0f, 0.0f } };
	gfxBeginPass(d, &pass);
	struct GfxState s[6] = { colorState(), colorState(), colorState(), colorState(), colorState(), colorState() };
	// Red everywhere at 0.5, writing depth. Then green on the left at 0.5 again, which passes LESS_EQUAL
	// and doesn't write depth.
	s[0].depthTest = s[0].depthWrite = true, s[0].depthCompare = GFX_LESS;
	s[1].depthTest = true, s[1].depthCompare = GFX_LESS_EQUAL;
	// Blue added on the right, which makes magenta with the red.
	s[2].blend = true, s[2].colorSrc = s[2].colorDst = s[2].alphaSrc = s[2].alphaDst = GFX_ONE;
	// White everywhere, but culled. Clockwise quads are back faces when counter-clockwise ones are front.
	s[3].cull = GFX_CULL_BACK;
	// Set the top half's stencil to 1 without touching its color, then draw yellow where the stencil is 1.
	s[4].stencil = true, s[4].stencilCompare = GFX_ALWAYS, s[4].stencilPass = GFX_REPLACE, s[4].stencilRead = s[4].stencilWrite = 0xff;
	s[4].noWrite = 15;
	s[5].stencil = true, s[5].stencilCompare = GFX_EQUAL, s[5].stencilRead = 0xff;
	float const depths[6] = { 0.5f, 0.5f, 0, 0, 0, 0 };
	float const rects[6][4] = { { -1, -1, 1, 1 }, { -1, -1, 0, 1 }, { 0, -1, 1, 1 }, { -1, -1, 1, 1 }, { -1, -1, 1, 0 }, { -1, -1, 1, 1 } };
	uint32_t const colors[6] = { 0xff0000ffu, 0x00ff00ffu, 0x0000ffffu, 0xffffffffu, 0xffffffffu, 0xffff00ffu };
	gfxStencilReference(d, 1);
	for (int i = 0; i < 6; ++i) {
		gfxUse(d, program, &s[i]);
		depthOf(d, depths[i]);
		quad(d, rects[i][0], rects[i][1], rects[i][2], rects[i][3], colors[i], i & 1);
	}
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, t, W, H);
	CHECK(px, "no readback");
	uint32_t const want[4] = { 0xffff00ffu, 0xffff00ffu, 0x00ff00ffu, 0xff00ffffu };
	int const at[4][2] = { { 16, 16 }, { 48, 16 }, { 16, 48 }, { 48, 48 } };
	for (int i = 0; i < 4; ++i) {
		CHECK(pixel(px, W, at[i][0], at[i][1]) == want[i], "at %d,%d: %08x, not %08x", at[i][0], at[i][1], pixel(px, W, at[i][0], at[i][1]), want[i]);
	}
	struct GfxCaps const* caps = gfxCaps(d);
	int const made = gfxVkPipelines(d) - before, expected = caps->dynamicState ? caps->dynamicBlend ? 1 : 3 : 6;
	CHECK(made == expected, "%d pipelines for the six states, not %d", made, expected);
	gfxDestroyTexture(d, z);
	gfxDestroyTexture(d, t);
	gfxDestroyProgram(d, program);
}

// gfxMemoryUse counts a texture while it exists and drops it once the turn's garbage is freed. A turn's
// stream grows for big frames and gives the memory back after quiet ones.
static void testMemory(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	(void) p, (void) r;
	struct GfxMemoryUse const before = gfxMemoryUse(d);
	CHECK(before.budget > 0 && before.reserved >= before.used, "%zu used, %zu reserved, %zu budget", before.used, before.reserved, before.budget);
	GfxTexture* t = gfxCreateTexture(d, &(struct GfxTextureInfo) { 1024, 1024, GFX_FORMAT_RGBA8, GFX_TEXTURE_SAMPLED, 1 });
	struct GfxMemoryUse const with = gfxMemoryUse(d);
	CHECK(t && with.used >= before.used + (4 << 20), "a 4 MB texture: %zu used, %zu before", with.used, before.used);
	gfxDestroyTexture(d, t);
	for (int i = 0; i < 4; ++i) {
		gfxFlush(d);
	}
	struct GfxMemoryUse const after = gfxMemoryUse(d);
	CHECK(after.used + (4 << 20) <= with.used, "the texture's memory kept: %zu used, %zu with it", after.used, with.used);
	GfxRef ref;
	for (int i = 0; i < 12; ++i) {
		CHECK(gfxStream(d, i < 6 ? 9 << 20 : 1024, 0, &ref), "no stream: %s", gfxError(d));
		gfxFlush(d);
	}
	struct GfxMemoryUse const big = gfxMemoryUse(d);
	for (int i = 0; i < 3 * 125; ++i) {
		CHECK(gfxStream(d, 1024, 0, &ref), "no stream: %s", gfxError(d));
		gfxFlush(d);
	}
	struct GfxMemoryUse const small = gfxMemoryUse(d);
	CHECK(small.reserved + (16 << 20) <= big.reserved, "the streams kept their size: %zu reserved, %zu before", small.reserved, big.reserved);
}

// ---- Each way of drawing

static void run(const char* name, bool noDynamicRendering, bool noPushDescriptors, bool noDynamicState) {
	config = name;
	char error[256] = "";
	struct GfxVkOptions const options = { .application = "gfx-test", .validation = true, .log = logged,
		                                  .noDynamicRendering = noDynamicRendering, .noPushDescriptors = noPushDescriptors,
		                                  .noDynamicState = noDynamicState };
	GfxDevice* d = gfxVkCreate(&options, error, sizeof error);
	if (!d) {
		fprintf(stderr, "[%s] no device: %s\n", config, error);
		++failures;
		return;
	}
	struct GfxCaps const* caps = gfxCaps(d);
	printf("[%s] %s: dynamic rendering %d, push descriptors %d, dynamic state %d, dynamic blend %d, rasterization order %d, framebuffer fetch %d, "
	       "8- and 16-bit storage %d, 16-bit arithmetic %d, 64-bit atomics %d\n",
	       config, caps->renderer, caps->dynamicRendering, caps->pushDescriptors, caps->dynamicState, caps->dynamicBlend, caps->rasterizationOrder,
	       caps->framebufferFetch, caps->smallStorage, caps->smallMath, caps->atomics64);
	struct Programs p;
	GfxReadback* r = gfxCreateReadback(d, W * H * 4);
	if (programs(d, &p) && r) {
		void (*const tests[])(GfxDevice*, struct Programs*, GfxReadback*) = {
			testNoVertices, testClear, testTriangles, testDepth, testBlend, testTextures, testPairs, testUploadInPass, testSpecs, testCompute, testComputedPoints, testSmallStorage, testSmallMath, testAtomics64, testGather, testClearRect, testCopies,
			testFrames, testPrepare, testDynamic, testMemory, testTimers, testResolve, testFetch, testArea, testPassResolve,
		};
		for (size_t i = 0; i < sizeof tests / sizeof *tests; ++i) {
			tests[i](d, &p, r);
		}
	} else {
		fprintf(stderr, "[%s] no programs: %s\n", config, gfxError(d));
		++failures;
	}
	gfxDestroyReadback(d, r);
	gfxDestroyProgram(d, p.color);
	gfxDestroyProgram(d, p.textured);
	gfxDestroyProgram(d, p.fill);
	int const errors = gfxVkValidationErrors(d);
	gfxDestroy(d);
	if (errors) {
		fprintf(stderr, "[%s] %d validation errors\n", config, errors);
		++failures;
	}
}

// ---- The same on GL, in an EGL context of its own with no window (Mesa's surfaceless platform)

#ifdef GFX_TEST_GL
static void* glFunction(const char* name) {
	return (void*) eglGetProcAddress(name);
}

// A texture made by GL itself, the way a core's context sharing the device's would, with a fence after
// it. gfx wraps it, waits for the fence, draws from it and reads the result back.
static void testGlWrap(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	void (*genTextures)(int, unsigned*) = glFunction("glGenTextures");
	void (*bindTexture)(unsigned, unsigned) = glFunction("glBindTexture");
	void (*texImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*) = glFunction("glTexImage2D");
	void (*texParameteri)(unsigned, unsigned, int) = glFunction("glTexParameteri");
	void (*deleteTextures)(int, const unsigned*) = glFunction("glDeleteTextures");
	void* (*fenceSync)(unsigned, unsigned) = glFunction("glFenceSync");
	CHECK(genTextures && bindTexture && texImage2D && texParameteri && deleteTextures && fenceSync, "no GL functions");
	unsigned name = 0;
	static const uint8_t texels[4] = { 30, 60, 200, 255 };
	genTextures(1, &name);
	bindTexture(0x0DE1, name);
	texImage2D(0x0DE1, 0, 0x8058, 1, 1, 0, 0x1908, 0x1401, texels);
	texParameteri(0x0DE1, 0x813D, 0);
	gfxGlWait(d, fenceSync(0x9117, 0));
	GfxTexture* wrapped = gfxGlWrap(d, name, 1, 1, GFX_FORMAT_RGBA8);
	GfxTexture* out = target(d, 8, 8, GFX_FORMAT_RGBA8);
	CHECK(wrapped && out, "no texture: %s", gfxError(d));
	beginCleared(d, out, 0, 0, 0, 0);
	drawTextured(d, p, wrapped, 0);
	gfxEndPass(d);
	const uint8_t* px = readAll(d, r, out, 8, 8);
	CHECK(px && pixel(px, 8, 4, 4) == 0x1e3cc8ffu, "drawn %08x", px ? pixel(px, 8, 4, 4) : 0);
	gfxDestroyTexture(d, wrapped);
	gfxDestroyTexture(d, out);
	deleteTextures(1, &name);
}

// Targets that GL shows bottom row first, which gfx draws upside down. One is a framebuffer of the
// context's (gfxGlScreen, like a window's or a libretro frontend's). The other is a texture to draw into
// (gfxGlWrapTarget, like the attachment of a frontend's framebuffer). Each must hold what one of gfx's
// own targets does, turned over: the triangle, its gl_FragCoord and position, the scissor and a
// rectangle's clear. A copy into one is checked too.
static void testGlBottomUp(GfxDevice* d, struct Programs* p, GfxReadback* r) {
	enum { S = 8 };
	void (*genFramebuffers)(int, unsigned*) = glFunction("glGenFramebuffers");
	void (*bindFramebuffer)(unsigned, unsigned) = glFunction("glBindFramebuffer");
	void (*framebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int) = glFunction("glFramebufferTexture2D");
	void (*deleteFramebuffers)(int, const unsigned*) = glFunction("glDeleteFramebuffers");
	CHECK(genFramebuffers && bindFramebuffer && framebufferTexture2D && deleteFramebuffers, "no GL functions");
	(void) p;
	GfxProgram* coord = gfxCreateProgram(d, &(struct GfxProgramInfo) { .vertex = GFX_CODE(screen_vert), .fragment = GFX_CODE(coord_frag), .name = "coord" });
	GfxTexture *mine = target(d, S, S, GFX_FORMAT_RGBA8), *under = target(d, S, S, GFX_FORMAT_RGBA8), *behind = target(d, S, S, GFX_FORMAT_RGBA8);
	CHECK(coord && mine && under && behind, "no program or texture: %s", gfxError(d));
	// GL's own framebuffer, like a frontend's. Afterwards gfx is told to forget what it had bound.
	unsigned framebuffer = 0;
	genFramebuffers(1, &framebuffer);
	bindFramebuffer(0x8D40, framebuffer);
	framebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, gfxGlTexture(behind), 0);
	gfxGlForget(d);
	GfxTexture* wrapped = gfxGlWrapTarget(d, gfxGlTexture(under), false, S, S, true);
	GfxTexture* screen = gfxGlScreen(d, framebuffer, S, S);
	CHECK(wrapped && screen, "no target: %s", gfxError(d));
	GfxTexture* const into[3] = { mine, wrapped, screen };
	static const float white[4] = { 1, 1, 1, 1 };
	for (int i = 0; i < 3; ++i) {
		beginCleared(d, into[i], 0, 0, 0, 1);
		gfxUse(d, coord, &(struct GfxState) { 0 });
		gfxScissor(d, 0, 0, S, S / 2);
		gfxDraw(d, 3, 0);
		gfxClearRect(d, 0, S - 2, S - 2, 2, 2, white);
		gfxEndPass(d);
	}
	uint8_t drawn[S * S * 4], turned[2][S * S * 4];
	const uint8_t* px = readAll(d, r, mine, S, S);
	CHECK(px, "no readback");
	memcpy(drawn, px, sizeof drawn);
	CHECK((pixel(drawn, S, 3, 2) & 0xFFFF00FFu) == 0x302000FFu, "gl_FragCoord (3, 2) drawn as %08x", pixel(drawn, S, 3, 2));
	CHECK(pixel(drawn, S, 3, 6) == 0x000000FFu && pixel(drawn, S, 7, 7) == 0xFFFFFFFFu, "scissor or clear: %08x %08x", pixel(drawn, S, 3, 6), pixel(drawn, S, 7, 7));
	CHECK((pixel(drawn, S, 0, 0) >> 8 & 255) < (pixel(drawn, S, 0, 3) >> 8 & 255), "position's y doesn't grow down");
	for (int k = 0; k < 2; ++k) {
		px = readAll(d, r, k ? behind : under, S, S);
		CHECK(px, "no readback");
		memcpy(turned[k], px, sizeof turned[k]);
	}
	for (int y = 0; y < S; ++y) {
		for (int x = 0; x < S; ++x) {
			uint32_t const want = pixel(drawn, S, x, y);
			CHECK(pixel(turned[0], S, x, S - 1 - y) == want, "the wrapped target's (%d, %d) is %08x, not %08x", x, S - 1 - y, pixel(turned[0], S, x, S - 1 - y), want);
			CHECK(pixel(turned[1], S, x, S - 1 - y) == want, "the framebuffer's (%d, %d) is %08x, not %08x", x, S - 1 - y, pixel(turned[1], S, x, S - 1 - y), want);
		}
	}
	// A copy into one is turned over too.
	gfxCopyTexture(d, wrapped, 0, 0, mine, 0, 0, S, S);
	px = readAll(d, r, under, S, S);
	CHECK(px && pixel(px, S, 7, 0) == 0xFFFFFFFFu && pixel(px, S, 3, 5) == pixel(drawn, S, 3, 2), "copied turned over: %08x %08x", px ? pixel(px, S, 7, 0) : 0,
	      px ? pixel(px, S, 3, 5) : 0);
	gfxDestroyTexture(d, wrapped);
	gfxDestroyTexture(d, screen);
	deleteFramebuffers(1, &framebuffer);
	gfxDestroyTexture(d, mine);
	gfxDestroyTexture(d, under);
	gfxDestroyTexture(d, behind);
	gfxDestroyProgram(d, coord);
}

static void runGl(const char* name, bool es) {
	config = name;
	EGLDisplay const display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	EGLint major = 0, minor = 0;
	CHECK(display != EGL_NO_DISPLAY && eglInitialize(display, &major, &minor), "no EGL display (%#x)", eglGetError());
	CHECK(eglBindAPI(es ? EGL_OPENGL_ES_API : EGL_OPENGL_API), "no %s in EGL", es ? "GLES" : "GL");
	// Only desktop GL has a profile.
	EGLint const attributes[] = { EGL_CONTEXT_MAJOR_VERSION, es ? 3 : 4, EGL_CONTEXT_MINOR_VERSION, es ? 2 : 5, EGL_CONTEXT_OPENGL_DEBUG, EGL_TRUE,
		                          es ? EGL_NONE : EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
	EGLContext const context = eglCreateContext(display, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attributes);
	CHECK(context != EGL_NO_CONTEXT && eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context), "no GL context (%#x)", eglGetError());
	char error[256] = "";
	GfxDevice* d = gfxGlCreate(&(struct GfxGlOptions) { .getProcAddress = glFunction, .log = logged, .debug = true }, error, sizeof error);
	if (!d) {
		fprintf(stderr, "[%s] no device: %s\n", config, error);
		++failures;
	} else {
		bool contextEs;
		int const version = gfxGlVersion(d, &contextEs);
		printf("[%s] %s: framebuffer fetch %d\n", config, gfxCaps(d)->renderer, gfxCaps(d)->framebufferFetch);
		struct Programs p;
		GfxReadback* r = gfxCreateReadback(d, W * H * 4);
		if (programs(d, &p) && r) {
			void (*const tests[])(GfxDevice*, struct Programs*, GfxReadback*) = {
				testNoVertices, testClear, testTriangles, testDepth, testBlend, testTextures, testPairs, testUploadInPass, testSpecs, testClearRect,
				testCopies, testFrames, testMemory, testTimers, testResolve, testFetch, testArea, testPassResolve,
			};
			for (size_t i = 0; i < sizeof tests / sizeof *tests; ++i) {
				tests[i](d, &p, r);
			}
			// Compute needs GLES 3.1 or GL 4.3, and texture gathers need GLES 3.1 or GL 4.0.
			if (version >= (contextEs ? 31 : 43)) {
				testCompute(d, &p, r);
				testComputedPoints(d, &p, r);
			}
			if (version >= (contextEs ? 31 : 40)) {
				testGather(d, &p, r);
			}
			testGlWrap(d, &p, r);
			testGlBottomUp(d, &p, r);
		} else {
			fprintf(stderr, "[%s] no programs: %s\n", config, gfxError(d));
			++failures;
		}
		gfxDestroyReadback(d, r);
		gfxDestroyProgram(d, p.color);
		gfxDestroyProgram(d, p.textured);
		gfxDestroyProgram(d, p.fill);
		int const errors = gfxGlErrors(d);
		gfxDestroy(d);
		if (errors) {
			fprintf(stderr, "[%s] %d GL errors\n", config, errors);
			++failures;
		}
		// Programs kept between runs. A second device on the same folder loads them from it and draws with
		// them, if the driver gives program binaries back.
		char folder[] = "/tmp/gfx-test-gl-XXXXXX";
		CHECK(mkdtemp(folder), "no folder for the cache");
		int loaded[2] = { 0, 0 };
		for (int run = 0; run < 2; ++run) {
			GfxDevice* c = gfxGlCreate(&(struct GfxGlOptions) { .getProcAddress = glFunction, .log = logged, .debug = true, .cacheDirectory = folder },
			                           error, sizeof error);
			CHECK(c, "no device: %s", error);
			struct Programs q;
			GfxReadback* rc = gfxCreateReadback(c, W * H * 4);
			if (programs(c, &q) && rc) {
				testTriangles(c, &q, rc);
				testTextures(c, &q, rc);
			}
			loaded[run] = gfxGlProgramsLoaded(c);
			gfxDestroyReadback(c, rc);
			gfxDestroyProgram(c, q.color);
			gfxDestroyProgram(c, q.textured);
			gfxDestroyProgram(c, q.fill);
			gfxDestroy(c);
		}
		char command[256];
		snprintf(command, sizeof command, "rm -rf %s", folder);
		(void) !system(command);
		if (loaded[1] == 0) {
			printf("[%s] no program binaries from this driver: the cache is left out\n", config);
		} else {
			CHECK(loaded[0] == 0 && loaded[1] >= 2, "programs taken from the cache: %d, then %d", loaded[0], loaded[1]);
			printf("[%s] the second device took %d programs from the cache\n", config, loaded[1]);
		}
	}
	eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroyContext(display, context);
	eglTerminate(display);
}
#endif

// ---- Pipelines kept between runs

static void testCache(void) {
	config = "cache";
	char folder[] = "/tmp/gfx-test-XXXXXX";
	if (!mkdtemp(folder)) {
		fprintf(stderr, "[cache] no folder\n");
		++failures;
		return;
	}
	char error[256];
	for (int run = 0; run < 2; ++run) {
		GfxDevice* d = gfxVkCreate(&(struct GfxVkOptions) { .cacheDirectory = folder, .log = logged }, error, sizeof error);
		CHECK(d, "no device: %s", error);
		struct Programs p;
		CHECK(programs(d, &p), "no programs");
		struct GfxState const s = colorState();
		GfxTexture* t = target(d, 8, 8, GFX_FORMAT_RGBA8);
		beginCleared(d, t, 0, 0, 0, 1);
		gfxUse(d, p.color, &s);
		depthOf(d, 0.0f);
		quad(d, -1, -1, 1, 1, 0xffffffffu, false);
		gfxEndPass(d);
		gfxFinish(d);
		gfxDestroyTexture(d, t);
		gfxDestroyProgram(d, p.color);
		gfxDestroyProgram(d, p.textured);
		gfxDestroyProgram(d, p.fill);
		gfxDestroy(d);
	}
	char command[128];
	snprintf(command, sizeof command, "ls %s/gfx-vk-*.bin >/dev/null 2>&1", folder);
	CHECK(!system(command), "no pipeline cache kept in %s", folder);
	snprintf(command, sizeof command, "rm -rf %s", folder);
	if (system(command)) {
		fprintf(stderr, "[cache] %s left\n", folder);
	}
}

// ---- A window's swapchain, on a headless surface (VK_EXT_headless_surface, which lavapipe has)

static PFN_vkGetInstanceProcAddr headlessGet;

static VkSurfaceKHR headlessSurface(VkInstance instance, void* user) {
	(void) user;
	PFN_vkCreateHeadlessSurfaceEXT create = (PFN_vkCreateHeadlessSurfaceEXT) headlessGet(instance, "vkCreateHeadlessSurfaceEXT");
	VkHeadlessSurfaceCreateInfoEXT const info = { VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT, NULL, 0 };
	VkSurfaceKHR surface = VK_NULL_HANDLE;
	return create && create(instance, &info, NULL, &surface) == VK_SUCCESS ? surface : VK_NULL_HANDLE;
}

// Draws frames into the swapchain's images and presents them, reading each one back before it goes. They
// are green, which has the same bytes in BGRA as in RGBA. This runs with vsync, then without at another
// size.
static void testSwapchain(void) {
	config = "swapchain";
	void* library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
	CHECK(library, "no libvulkan");
	headlessGet = (PFN_vkGetInstanceProcAddr) dlsym(library, "vkGetInstanceProcAddr");
	static const char* const extensions[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME };
	char error[256];
	GfxDevice* d = gfxVkCreate(&(struct GfxVkOptions) { .log = logged, .validation = true, .instanceExtensions = extensions,
	                                                   .instanceExtensionCount = 2, .surface = headlessSurface },
	                           error, sizeof error);
	CHECK(d, "no device with a surface: %s", error);
	GfxReadback* r = gfxCreateReadback(d, 80 * 60 * 4);
	int const sizes[2][2] = { { 64, 48 }, { 80, 60 } };
	for (int s = 0; s < 2; ++s) {
		CHECK(gfxVkSwapchain(d, sizes[s][0], sizes[s][1], s == 0), "no swapchain: %s", gfxError(d));
		for (int frame = 0; frame < 6; ++frame) {
			GfxTexture* image = gfxVkAcquire(d);
			CHECK(image, "no image acquired");
			beginCleared(d, image, 0, 1, 0, 1);
			gfxEndPass(d);
			gfxReadTexture(d, r, image, 0, 0, sizes[s][0], sizes[s][1]);
			CHECK(gfxVkPresent(d), "the present failed");
			const uint8_t* px = gfxReadbackWait(d, r);
			CHECK(px && pixel(px, sizes[s][0], sizes[s][0] - 1, sizes[s][1] - 1) == 0x00ff00ffu, "size %d frame %d: %08x", s, frame,
			      px ? pixel(px, sizes[s][0], sizes[s][0] - 1, sizes[s][1] - 1) : 0);
		}
	}
	gfxDestroyReadback(d, r);
	int const errors = gfxVkValidationErrors(d);
	gfxDestroy(d);
	CHECK(!errors, "%d validation errors", errors);
	dlclose(library);
}

// ---- A libretro frontend's device

static struct {
	PFN_vkGetInstanceProcAddr get;
	VkInstance instance;
	uint32_t sync;
	int images, waits, locks, unlocks;
	struct retro_vulkan_image image;
} fe;

static void feSetImage(void* handle, const struct retro_vulkan_image* image, uint32_t count, const VkSemaphore* semaphores, uint32_t family) {
	(void) handle, (void) count, (void) semaphores, (void) family;
	fe.image = *image;
	++fe.images;
}

static uint32_t feSyncIndex(void* handle) {
	(void) handle;
	return fe.sync;
}

static uint32_t feSyncMask(void* handle) {
	(void) handle;
	return 3;
}

static void feWait(void* handle) {
	(void) handle;
	++fe.waits;
}

static void feLock(void* handle) {
	(void) handle;
	++fe.locks;
}

static void feUnlock(void* handle) {
	(void) handle;
	++fe.unlocks;
}

static VkDevice feCreateDevice(VkPhysicalDevice gpu, void* opaque, const VkDeviceCreateInfo* info) {
	(void) opaque;
	PFN_vkCreateDevice create = (PFN_vkCreateDevice) fe.get(fe.instance, "vkCreateDevice");
	VkDevice device = VK_NULL_HANDLE;
	return create(gpu, info, NULL, &device) == VK_SUCCESS ? device : VK_NULL_HANDLE;
}

static VkInstance feCreateInstance(void* opaque, const VkInstanceCreateInfo* info) {
	(void) opaque;
	PFN_vkCreateInstance create = (PFN_vkCreateInstance) fe.get(NULL, "vkCreateInstance");
	VkInstance instance = VK_NULL_HANDLE;
	return create(info, NULL, &instance) == VK_SUCCESS ? instance : VK_NULL_HANDLE;
}

// A frontend's device made by the core's negotiation, either on the frontend's own Vulkan 1.1 instance or
// on the instance the negotiation makes, as RetroArch does. On the latter it gets what 1.3 makes core.
static void testLibretro(bool coreInstance) {
	config = coreInstance ? "libretro, the core's instance" : "libretro";
	memset(&fe, 0, sizeof fe);
	void* library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
	CHECK(library, "no libvulkan");
	fe.get = (PFN_vkGetInstanceProcAddr) dlsym(library, "vkGetInstanceProcAddr");
	PFN_vkCreateInstance createInstance = (PFN_vkCreateInstance) fe.get(NULL, "vkCreateInstance");
	VkApplicationInfo const app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "gfx-test", 1, "frontend", 1, VK_API_VERSION_1_1 };
	VkInstanceCreateInfo const info = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
	const struct retro_hw_render_context_negotiation_interface_vulkan* negotiation = gfxVkNegotiation(&app);
	CHECK(negotiation->interface_version == 2 && negotiation->create_device2 && negotiation->create_instance &&
	          negotiation->get_application_info() == &app,
	      "no negotiation");
	if (coreInstance) {
		fe.instance = negotiation->create_instance(fe.get, negotiation->get_application_info(), feCreateInstance, NULL);
		CHECK(fe.instance, "the negotiation made no instance");
	} else {
		CHECK(createInstance(&info, NULL, &fe.instance) == VK_SUCCESS, "no instance");
	}
	struct retro_vulkan_context context;
	CHECK(negotiation->create_device2(&context, fe.instance, VK_NULL_HANDLE, VK_NULL_HANDLE, fe.get, feCreateDevice, NULL), "no device made");
	struct retro_hw_render_interface_vulkan const frontend = {
		.interface_type = RETRO_HW_RENDER_INTERFACE_VULKAN,
		.interface_version = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION,
		.instance = fe.instance,
		.gpu = context.gpu,
		.device = context.device,
		.get_device_proc_addr = (PFN_vkGetDeviceProcAddr) fe.get(fe.instance, "vkGetDeviceProcAddr"),
		.get_instance_proc_addr = fe.get,
		.queue = context.queue,
		.queue_index = context.queue_family_index,
		.set_image = feSetImage,
		.get_sync_index = feSyncIndex,
		.get_sync_index_mask = feSyncMask,
		.wait_sync_index = feWait,
		.lock_queue = feLock,
		.unlock_queue = feUnlock,
	};
	char error[256];
	GfxDevice* d = gfxVkCreateLibretro(&frontend, &(struct GfxVkOptions) { .log = logged }, error, sizeof error);
	CHECK(d, "no device on the frontend's: %s", error);
	printf("[%s] %s: push descriptors %d, dynamic state %d, dynamic blend %d, dynamic rendering %d (asked for in the negotiation)\n", config,
	       gfxCaps(d)->renderer, gfxCaps(d)->pushDescriptors, gfxCaps(d)->dynamicState, gfxCaps(d)->dynamicBlend, gfxCaps(d)->dynamicRendering);
	// No dynamic rendering on the frontend's own instance, because its Vulkan version isn't known. On the
	// core's instance it's there if the GPU has 1.3.
	CHECK(coreInstance || !gfxCaps(d)->dynamicRendering, "dynamic rendering on an instance of unknown Vulkan");
	GfxReadback* r = gfxCreateReadback(d, 32 * 16 * 4);
	GfxTexture* pictures[4];
	for (int frame = 0; frame < 4; ++frame) {
		fe.sync = (uint32_t) frame % 2;
		pictures[frame] = gfxVkPicture(d, 32, 16, GFX_FORMAT_RGBA8);
		CHECK(pictures[frame], "no picture: %s", gfxError(d));
		beginCleared(d, pictures[frame], 1, (float) frame / 4.0f, 0, 1);
		gfxEndPass(d);
		gfxVkShow(d, pictures[frame]);
		CHECK(fe.images == frame + 1 && fe.image.image_view == gfxVkImageView(pictures[frame]) && fe.image.image_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		      "frame %d's picture isn't the one set", frame);
		const uint8_t* px = readAll(d, r, pictures[frame], 32, 16);
		uint32_t const want = 0xff0000ffu | (uint32_t) (frame * 64) << 16;
		CHECK(px && near(pixel(px, 32, 5, 5), want, 1), "frame %d: %08x", frame, px ? pixel(px, 32, 5, 5) : 0);
	}
	CHECK(pictures[0] == pictures[2] && pictures[1] == pictures[3] && pictures[0] != pictures[1], "a picture for each frame in flight");
	CHECK(fe.waits == 4 && fe.locks > 0 && fe.locks == fe.unlocks, "waits %d, locks %d, unlocks %d", fe.waits, fe.locks, fe.unlocks);
	gfxDestroyReadback(d, r);
	gfxDestroy(d);
	PFN_vkDestroyDevice destroyDevice = (PFN_vkDestroyDevice) fe.get(fe.instance, "vkDestroyDevice");
	PFN_vkDestroyInstance destroyInstance = (PFN_vkDestroyInstance) fe.get(fe.instance, "vkDestroyInstance");
	destroyDevice(context.device, NULL);
	destroyInstance(fe.instance, NULL);
	dlclose(library);
}

// ---- gfx as a frontend, with a core on the device it gives (gfx's own core side here)

// A core on an app's device draws frames, and the app draws from them. Each frame's picture must be the
// one set, the sync index must go round, and the core's semaphores, command buffers and signal semaphore
// must go with the app's submissions. The validation layer reports a semaphore that's waited on without a
// signal, or signaled twice.
static void testFrontend(void) {
	config = "frontend";
	char error[256];
	GfxDevice* app = gfxVkCreate(&(struct GfxVkOptions) { .application = "gfx-test", .validation = true, .log = logged }, error, sizeof error);
	CHECK(app, "no device: %s", error);
	const struct retro_hw_render_interface_vulkan* fe = gfxVkFrontend(app);
	CHECK(fe && fe->interface_version == RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION && fe->device == gfxVkDevice(app), "no interface");
	CHECK(fe->get_sync_index_mask(fe->handle) == (1u << GFX_VK_TURNS) - 1, "sync index mask %x", fe->get_sync_index_mask(fe->handle));
	GfxDevice* core = gfxVkCreateLibretro(fe, &(struct GfxVkOptions) { .log = logged }, error, sizeof error);
	CHECK(core, "no device on the app's: %s", error);
	CHECK(gfxCaps(core)->dynamicState == gfxCaps(app)->dynamicState, "the core's device doesn't know what the app's was made with");

	// Act like a core that drives Vulkan itself, with its own semaphores, submissions and command buffers.
	VkDevice const vk = fe->device;
#define GET(name) PFN_vk##name name = (PFN_vk##name) fe->get_device_proc_addr(vk, "vk" #name)
	GET(CreateSemaphore);
	GET(DestroySemaphore);
	GET(QueueSubmit);
	GET(QueueWaitIdle);
	GET(CreateCommandPool);
	GET(DestroyCommandPool);
	GET(AllocateCommandBuffers);
	GET(BeginCommandBuffer);
	GET(EndCommandBuffer);
#undef GET
	VkSemaphore given = VK_NULL_HANDLE, signaled = VK_NULL_HANDLE;
	VkSemaphoreCreateInfo const semaphore = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0 };
	CreateSemaphore(vk, &semaphore, NULL, &given);
	CreateSemaphore(vk, &semaphore, NULL, &signaled);
	VkCommandPool pool = VK_NULL_HANDLE;
	VkCommandPoolCreateInfo const poolInfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, fe->queue_index };
	CreateCommandPool(vk, &poolInfo, NULL, &pool);
	VkCommandBuffer commands = VK_NULL_HANDLE;
	VkCommandBufferAllocateInfo const allocate = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
	AllocateCommandBuffers(vk, &allocate, &commands);
	VkCommandBufferBeginInfo const begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
	BeginCommandBuffer(commands, &begin);
	EndCommandBuffer(commands);

	struct Programs p;
	CHECK(programs(app, &p), "no programs: %s", gfxError(app));
	GfxTexture* out = target(app, 32, 16, GFX_FORMAT_RGBA8);
	GfxReadback* r = gfxCreateReadback(app, 32 * 16 * 4);
	uint32_t last = UINT32_MAX;
	for (int frame = 0; frame < 6; ++frame) {
		uint32_t const index = fe->get_sync_index(fe->handle);
		CHECK(index < GFX_VK_TURNS && index != last, "frame %d's sync index %u (the last %u)", frame, index, last);
		last = index;
		// The core's frame.
		GfxTexture* picture = gfxVkPicture(core, 32, 16, GFX_FORMAT_RGBA8);
		CHECK(picture, "no picture: %s", gfxError(core));
		beginCleared(core, picture, (float) frame / 8.0f, 1, 0, 1);
		gfxEndPass(core);
		gfxVkShow(core, picture);
		if (frame == 2) {
			// The core signals a semaphore of its own and passes it with the image again.
			VkSubmitInfo const signal = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 0, NULL, 1, &given };
			fe->lock_queue(fe->handle);
			QueueSubmit(fe->queue, 1, &signal, VK_NULL_HANDLE);
			fe->unlock_queue(fe->handle);
			struct retro_vulkan_image const image = { gfxVkImageView(picture), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
				                                      { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = gfxVkImage(picture),
				                                        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
				                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } } };
			fe->set_image(fe->handle, &image, 1, &given, VK_QUEUE_FAMILY_IGNORED);
		}
		if (frame == 3) {
			fe->set_command_buffers(fe->handle, 1, &commands);
		}
		if (frame == 4) {
			fe->set_signal_semaphore(fe->handle, signaled);
		}
		// The app's frame draws the picture and reads it back, which ends its turn the way a present would.
		GfxTexture* shown = gfxVkCorePicture(app, 32, 16);
		CHECK(shown, "no picture from the core: %s", gfxError(app));
		beginCleared(app, out, 0, 0, 0, 0);
		drawTextured(app, &p, shown, 0);
		gfxEndPass(app);
		const uint8_t* px = readAll(app, r, out, 32, 16);
		uint32_t const want = 0x00ff00ffu | (uint32_t) (frame * 32) << 24;
		CHECK(px && near(pixel(px, 32, 5, 5), want, 1), "frame %d: %08x, not %08x", frame, px ? pixel(px, 32, 5, 5) : 0, want);
		if (frame == 4) {
			// The app's last submission signaled it, so the core's next submission waits for it.
			VkPipelineStageFlags const stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
			VkSubmitInfo const wait = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &signaled, &stage, 0, NULL, 0, NULL };
			fe->lock_queue(fe->handle);
			QueueSubmit(fe->queue, 1, &wait, VK_NULL_HANDLE);
			fe->unlock_queue(fe->handle);
		}
	}
	gfxVkCoreDone(app);
	fe->lock_queue(fe->handle);
	QueueWaitIdle(fe->queue);
	fe->unlock_queue(fe->handle);
	DestroySemaphore(vk, given, NULL);
	DestroySemaphore(vk, signaled, NULL);
	DestroyCommandPool(vk, pool, NULL);
	gfxDestroy(core);
	CHECK(gfxVkValidationErrors(app) == 0, "%d validation errors", gfxVkValidationErrors(app));
	gfxDestroyReadback(app, r);
	gfxDestroyTexture(app, out);
	gfxDestroyProgram(app, p.color);
	gfxDestroyProgram(app, p.textured);
	gfxDestroyProgram(app, p.fill);
	gfxDestroy(app);
}

int main(void) {
	run("everything", false, false, false);
	run("render passes, descriptor sets, a pipeline for each state", true, true, true);
	run("dynamic rendering, descriptor sets, dynamic state", false, true, false);
	run("render passes, push descriptors, dynamic state", true, false, false);
	run("dynamic rendering, push descriptors, a pipeline for each state", false, false, true);
	run("render passes, descriptor sets, dynamic state", true, true, false);
	testCache();
	testSwapchain();
	testLibretro(false);
	testLibretro(true);
	testFrontend();
#ifdef GFX_TEST_GL
	runGl("GLES", true);
	runGl("GL core", false);
#endif
	if (messages) {
		fprintf(stderr, "%d messages from gfx\n", messages);
	}
	if (failures || messages) {
		fprintf(stderr, "gfx: %d failed\n", failures);
		return 1;
	}
	printf("gfx: every test passed\n");
	return 0;
}
