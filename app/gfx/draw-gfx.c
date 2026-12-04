/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// draw.h on gfx, with Vulkan or OpenGL. gfx gets a device on the window's surface (or on its GL context),
// and each frame is a pass into the swapchain's image. On OpenGL that's gfx's texture of the window, which
// is flipped the right way up into the window when the frame is shown. The menus' shapes and text go into
// batches, one draw for as long as the image stays the same, and plain colors are drawn with a white
// image. The picture is drawn on its own, with the Filter setting's look done in its shader. A core
// drawing with Vulkan (see hw.c) draws on the same device, and its image is used as the picture
// directly, without a copy.

#include "frontend.h"

#include "draw.h"
#include "gfx-gl.h"
#include "gfx-vulkan.h"

#include <SDL_vulkan.h>

#include <stdlib.h>
#include <string.h>

#include "draw.frag.h"
#include "draw.vert.h"
#include "effect.vert.h"
#include "picture.frag.h"
#include "sgsr.frag.h"
#include "half_sgsr.frag.h"
#include "picture.vert.h"

enum { BATCH_VERTICES = 65535 };

struct Vertex {
	float x, y;
	uint8_t rgba[4];
	float u, v;
};

static struct {
	GfxDevice* device;
	// Whether it's OpenGL, whether that's GLES rather than desktop GL, and the window's GL context.
	bool gl, gles;
	SDL_GLContext context;
	GfxProgram *drawProgram, *pictureProgram;
	// The SGSR filter's program. It's NULL when the GPU can't run it (GL without texture gathers).
	GfxProgram* sgsrProgram;
	DrawImage* white;
	// The swapchain's size, and whether it must be made again.
	int width, height;
	bool stale;
	// This frame's image, or NULL when there's nothing to draw into because the window has shrunk to
	// nothing. passOpen says whether its pass is open, and passUsed whether it has been opened this frame.
	// The pass opens on the first draw into the image, so an emulator's effects can draw into their own
	// textures first.
	GfxTexture* target;
	bool passOpen, passUsed;
	// The batch: its vertices and indices, its image, and the clip it's drawn in.
	struct Vertex* vertices;
	uint16_t* indices;
	int vertexCount, vertexCapacity, indexCount, indexCapacity;
	DrawImage* image;
	bool clipped;
	SDL_Rect clip;
	// The core's picture as it last gave it. That's either its pixels (picture) or the image it drew with
	// Vulkan (core), and showCore says which. The read fields further down are what the image is read
	// back through.
	DrawImage* picture;
	GfxTexture* core;
	int coreWidth, coreHeight;
	bool showCore;
	// The part of the core's image that holds its picture, as left, top, right and bottom in the texture's
	// 0 to 1 range. A GL core's picture can be part of a larger texture, with its bottom row first. On
	// OpenGL, glCore is the texture made from a GL core's texture, and glCoreName is which GL texture that
	// is.
	float coreUv[4];
	GfxTexture* glCore;
	unsigned glCoreName;
	int glCoreWidth, glCoreHeight;
	// How many pictures have been given, and how many of them an emulator's effects have taken.
	unsigned pictures, picturesTaken;
	GfxTexture* readTarget;
	GfxReadback* readback;
	int readWidth, readHeight;
} V;

static VkSurfaceKHR makeSurface(VkInstance instance, void* user) {
	(void) user;
	VkSurfaceKHR surface = VK_NULL_HANDLE;
	return SDL_Vulkan_CreateSurface(app.window, instance, &surface) ? surface : VK_NULL_HANDLE;
}

static void logged(void* user, const char* message) {
	(void) user;
	fprintf(stderr, APP_ID ": %s: %s\n", V.gl ? "OpenGL" : "Vulkan", message);
}

static void* glFunction(const char* name) {
	return SDL_GL_GetProcAddress(name);
}

// Makes the window's GL context. It tries GLES 3.0 first, since that's what a handheld's GPU has, then
// desktop GL 3.3 core. With APP_GL_DEBUG set, it asks for a debug context and logs the driver's messages.
static bool glStart(void) {
	static const struct {
		int profile, major, minor;
	} wants[] = { { SDL_GL_CONTEXT_PROFILE_ES, 3, 0 }, { SDL_GL_CONTEXT_PROFILE_CORE, 3, 3 } };
	bool const debug = getenv("APP_GL_DEBUG") != NULL;
	for (size_t i = 0; i < sizeof wants / sizeof *wants && !V.context; ++i) {
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, wants[i].profile);
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, wants[i].major);
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, wants[i].minor);
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, debug ? SDL_GL_CONTEXT_DEBUG_FLAG : 0);
		V.context = SDL_GL_CreateContext(app.window);
	}
	SDL_GL_ResetAttributes();
	if (!V.context) {
		fprintf(stderr, APP_ID ": OpenGL: no GLES 3.0 or GL 3.3 context: %s; SDL's renderer draws instead\n", SDL_GetError());
		return false;
	}
	SDL_GL_MakeCurrent(app.window, V.context);
	char error[256];
	V.device = gfxGlCreate(&(struct GfxGlOptions) { .getProcAddress = glFunction, .log = logged, .debug = debug }, error, sizeof error);
	if (!V.device) {
		fprintf(stderr, APP_ID ": OpenGL: %s; SDL's renderer draws instead\n", error);
		SDL_GL_MakeCurrent(app.window, NULL);
		SDL_GL_DeleteContext(V.context);
		V.context = NULL;
		return false;
	}
	gfxGlVersion(V.device, &V.gles);
	return true;
}

void drawGfxCurrent(void) {
	if (V.gl && V.context) {
		SDL_GL_MakeCurrent(app.window, V.context);
	}
}

bool drawGfxGles(void) {
	return V.gl && V.gles;
}

// Makes the Vulkan device on the window's surface.
static bool vulkanStart(void) {
	unsigned count = 0;
	const char* names[16];
	if (!SDL_Vulkan_GetInstanceExtensions(app.window, &count, NULL) || count > 16 ||
	    !SDL_Vulkan_GetInstanceExtensions(app.window, &count, names)) {
		fprintf(stderr, APP_ID ": Vulkan: the window has no surface: %s\n", SDL_GetError());
		return false;
	}
	struct GfxVkOptions const options = { .application = APP_NAME, .cacheDirectory = configDirectory,
		                                  .validation = getenv("APP_VULKAN_VALIDATION") != NULL, .log = logged, .instanceExtensions = names,
		                                  .instanceExtensionCount = (int) count, .surface = makeSurface };
	char error[256];
	V.device = gfxVkCreate(&options, error, sizeof error);
	if (!V.device) {
		fprintf(stderr, APP_ID ": Vulkan: %s; SDL's renderer draws instead\n", error);
		return false;
	}
	return true;
}

bool drawGfxStart(bool gl) {
	V.gl = gl;
	if (!(gl ? glStart() : vulkanStart())) {
		V.gl = false;
		return false;
	}
	V.drawProgram = gfxCreateProgram(V.device, &(struct GfxProgramInfo) { .vertex = GFX_CODE(draw_vert),
	                                                                      .fragment = GFX_CODE(draw_frag),
	                                                                      .bindings = { [0] = GFX_BIND_TEXTURE }, .constantBytes = 16,
	                                                                      .name = "the menus" });
	V.pictureProgram = gfxCreateProgram(V.device, &(struct GfxProgramInfo) { .vertex = GFX_CODE(picture_vert),
	                                                                         .fragment = GFX_CODE(picture_frag),
	                                                                         .bindings = { [0] = GFX_BIND_TEXTURE }, .constantBytes = 32,
	                                                                         .specs = 1, .name = "the picture" });
	// SGSR's texture gathers need Vulkan, GL 4.0 or GLES 3.1. If the context can't link it, the SGSR
	// filter falls back to Smooth. It uses fp16 when the GPU has 16-bit arithmetic, which is much faster
	// on Turnip.
	if (V.pictureProgram) {
		struct GfxCode const sgsr = gfxCaps(V.device)->smallMath ? (struct GfxCode) GFX_CODE(half_sgsr_frag) : (struct GfxCode) GFX_CODE(sgsr_frag);
		V.sgsrProgram = gfxCreateProgram(V.device, &(struct GfxProgramInfo) { .vertex = GFX_CODE(picture_vert), .fragment = sgsr,
		                                                                      .bindings = { [0] = GFX_BIND_TEXTURE }, .constantBytes = 32,
		                                                                      .name = "the SGSR filter" });
	}
	V.white = calloc(1, sizeof *V.white);
	if (V.white) {
		*V.white = (DrawImage) { NULL, NULL, 1, 1, DRAW_ARGB8888, DRAW_BLEND };
	}
	if (!V.drawProgram || !V.pictureProgram || !V.white || !drawGfxImageMake(V.white)) {
		fprintf(stderr, APP_ID ": %s: %s; SDL's renderer draws instead\n", gl ? "OpenGL" : "Vulkan", gfxError(V.device));
		drawGfxStop();
		return false;
	}
	uint32_t const white = 0xffffffffu;
	drawGfxImageUpload(V.white, &white, 4);
	V.stale = true;
	fprintf(stderr, APP_ID ": %s on %s\n", gl ? "OpenGL" : "Vulkan", gfxCaps(V.device)->renderer);
	return true;
}

void drawGfxStop(void) {
	if (!V.device) {
		return;
	}
	gfxFinish(V.device);
	drawGfxCoreDone();
	if (V.picture) {
		drawGfxImageFree(V.picture);
		free(V.picture);
	}
	if (V.white) {
		drawGfxImageFree(V.white);
		free(V.white);
	}
	gfxDestroyProgram(V.device, V.drawProgram);
	gfxDestroyProgram(V.device, V.pictureProgram);
	if (V.sgsrProgram) {
		gfxDestroyProgram(V.device, V.sgsrProgram);
	}
	gfxDestroy(V.device);
	if (V.context) {
		SDL_GL_MakeCurrent(app.window, NULL);
		SDL_GL_DeleteContext(V.context);
	}
	free(V.vertices);
	free(V.indices);
	memset(&V, 0, sizeof V);
}

void drawGfxSize(int* width, int* height) {
	if (V.gl) {
		SDL_GL_GetDrawableSize(app.window, width, height);
	} else {
		SDL_Vulkan_GetDrawableSize(app.window, width, height);
	}
}

// Called when VSync changes. The swapchain is made again for the next frame, or on OpenGL the swap
// interval is set.
void drawGfxRestart(void) {
	V.stale = true;
}

// ---- Images

bool drawGfxImageMake(DrawImage* image) {
	// SDL's ARGB8888 has BGRA's byte order. RGB24 has no GPU format of its own, so it's widened on upload.
	enum GfxFormat const format = image->format == DRAW_RGB565 ? GFX_FORMAT_RGB565 : image->format == DRAW_RGB24 ? GFX_FORMAT_RGBA8 : GFX_FORMAT_BGRA8;
	image->gfx = gfxCreateTexture(V.device, &(struct GfxTextureInfo) { image->width, image->height, format, GFX_TEXTURE_SAMPLED, 1 });
	return image->gfx != NULL;
}

void drawGfxImageUpload(DrawImage* image, const void* pixels, int pitch) {
	if (image->format != DRAW_RGB24) {
		gfxUploadTexture(V.device, image->gfx, 0, 0, image->width, image->height, pixels, (size_t) pitch);
		return;
	}
	uint8_t* wide = malloc((size_t) image->width * (size_t) image->height * 4);
	if (!wide) {
		return;
	}
	for (int y = 0; y < image->height; ++y) {
		const uint8_t* in = (const uint8_t*) pixels + (size_t) y * (size_t) pitch;
		uint8_t* out = wide + (size_t) y * (size_t) image->width * 4;
		for (int x = 0; x < image->width; ++x, in += 3, out += 4) {
			out[0] = in[0], out[1] = in[1], out[2] = in[2], out[3] = 255;
		}
	}
	gfxUploadTexture(V.device, image->gfx, 0, 0, image->width, image->height, wide, 0);
	free(wide);
}

static void flush(void);

void drawGfxImageFree(DrawImage* image) {
	if (V.image == image) {
		flush();
	}
	gfxDestroyTexture(V.device, image->gfx);
	image->gfx = NULL;
}

// ---- The batch

// Opens the window's pass if it isn't open. The first opening in a frame clears the image, and later
// ones keep what's there.
static bool screenPass(void) {
	if (!V.target) {
		return false;
	}
	if (!V.passOpen) {
		struct GfxPass const pass = { .colors = { { V.target, V.passUsed ? GFX_LOAD : GFX_CLEAR, false, { 0, 0, 0, 1 } } } };
		gfxBeginPass(V.device, &pass);
		V.passOpen = V.passUsed = true;
	}
	return true;
}

static void flush(void) {
	if (!V.indexCount || !screenPass()) {
		V.vertexCount = V.indexCount = 0;
		return;
	}
	gfxViewport(V.device, 0, 0, (float) V.width, (float) V.height);
	GfxRef vertices, indices;
	void* v = gfxStream(V.device, (size_t) V.vertexCount * sizeof(struct Vertex), 4, &vertices);
	void* i = gfxStream(V.device, (size_t) V.indexCount * sizeof(uint16_t), 4, &indices);
	if (v && i) {
		memcpy(v, V.vertices, (size_t) V.vertexCount * sizeof(struct Vertex));
		memcpy(i, V.indices, (size_t) V.indexCount * sizeof(uint16_t));
		bool const blend = V.image->flags & DRAW_BLEND;
		struct GfxState state = { .stride = sizeof(struct Vertex), .blend = blend };
		state.colorSrc = GFX_SRC_ALPHA, state.colorDst = GFX_ONE_MINUS_SRC_ALPHA, state.colorOp = GFX_ADD;
		state.alphaSrc = GFX_ONE, state.alphaDst = GFX_ONE_MINUS_SRC_ALPHA, state.alphaOp = GFX_ADD;
		state.attributes[0] = (struct GfxVertexAttribute) { GFX_FLOAT2, 0, 0 };
		state.attributes[1] = (struct GfxVertexAttribute) { GFX_UBYTE4, 1, 8 };
		state.attributes[2] = (struct GfxVertexAttribute) { GFX_FLOAT2, 2, 12 };
		gfxUse(V.device, V.drawProgram, &state);
		float const constants[4] = { 2.0f / (float) V.width, 2.0f / (float) V.height, -1.0f, -1.0f };
		gfxConstants(V.device, constants, sizeof constants);
		gfxBindTexture(V.device, 0, V.image->gfx, (struct GfxSampler) { V.image->flags & DRAW_SMOOTH ? GFX_LINEAR : GFX_NEAREST, 0, 0 });
		gfxBindVertices(V.device, vertices);
		gfxBindIndices(V.device, indices, false);
		if (V.clipped) {
			gfxScissor(V.device, V.clip.x, V.clip.y, V.clip.w, V.clip.h);
		} else {
			gfxScissor(V.device, 0, 0, V.width, V.height);
		}
		gfxDrawIndexed(V.device, V.indexCount, 0, 0);
	}
	V.vertexCount = V.indexCount = 0;
}

// Makes room for n vertices and m indices in a batch drawn with image, starting a new batch if the image
// is a different one. Returns false if it can't.
static bool room(DrawImage* image, int n, int m) {
	if (!V.target || !image || !image->gfx) {
		return false;
	}
	if (V.image != image || V.vertexCount + n > BATCH_VERTICES) {
		flush();
		V.image = image;
	}
	if (V.vertexCount + n > V.vertexCapacity) {
		int const capacity = (V.vertexCount + n) * 2;
		struct Vertex* more = realloc(V.vertices, (size_t) capacity * sizeof *more);
		if (!more) {
			return false;
		}
		V.vertices = more, V.vertexCapacity = capacity;
	}
	if (V.indexCount + m > V.indexCapacity) {
		int const capacity = (V.indexCount + m) * 2;
		uint16_t* more = realloc(V.indices, (size_t) capacity * sizeof *more);
		if (!more) {
			return false;
		}
		V.indices = more, V.indexCapacity = capacity;
	}
	return true;
}

static struct Vertex vertex(float x, float y, SDL_Color c, float u, float v) {
	return (struct Vertex) { x, y, { c.r, c.g, c.b, c.a }, u, v };
}

static void quad(DrawImage* image, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, SDL_Color c) {
	if (!room(image, 4, 6)) {
		return;
	}
	uint16_t const base = (uint16_t) V.vertexCount;
	V.vertices[V.vertexCount++] = vertex(x0, y0, c, u0, v0);
	V.vertices[V.vertexCount++] = vertex(x1, y0, c, u1, v0);
	V.vertices[V.vertexCount++] = vertex(x1, y1, c, u1, v1);
	V.vertices[V.vertexCount++] = vertex(x0, y1, c, u0, v1);
	static const uint16_t order[6] = { 0, 1, 2, 0, 2, 3 };
	for (int i = 0; i < 6; ++i) {
		V.indices[V.indexCount++] = (uint16_t) (base + order[i]);
	}
}

void drawGfxImage(DrawImage* image, const SDL_Rect* from, const SDL_Rect* to, SDL_Color mod) {
	SDL_Rect const all = { 0, 0, image->width, image->height }, window = { 0, 0, V.width, V.height };
	from = from ? from : &all;
	to = to ? to : &window;
	float const w = (float) image->width, h = (float) image->height;
	if (!(image->flags & DRAW_BLEND)) {
		mod.a = 255;
	}
	quad(image, (float) to->x, (float) to->y, (float) (to->x + to->w), (float) (to->y + to->h), (float) from->x / w, (float) from->y / h,
	     (float) (from->x + from->w) / w, (float) (from->y + from->h) / h, mod);
}

void drawGfxFill(SDL_FRect r, SDL_Color color) {
	quad(V.white, r.x, r.y, r.x + r.w, r.y + r.h, 0.5f, 0.5f, 0.5f, 0.5f, color);
}

void drawGfxGeometry(const SDL_Vertex* vertices, int count, const int* indices, int indexCount) {
	int const m = indices ? indexCount : count;
	if (count > BATCH_VERTICES || !room(V.white, count, m)) {
		return;
	}
	uint16_t const base = (uint16_t) V.vertexCount;
	for (int i = 0; i < count; ++i) {
		V.vertices[V.vertexCount++] = vertex(vertices[i].position.x, vertices[i].position.y, vertices[i].color, 0.5f, 0.5f);
	}
	for (int i = 0; i < m; ++i) {
		V.indices[V.indexCount++] = (uint16_t) (base + (indices ? indices[i] : i));
	}
}

void drawGfxClip(const SDL_Rect* clip) {
	flush();
	V.clipped = clip != NULL;
	if (clip) {
		V.clip = *clip;
	}
}

// ---- Frames and the picture

void drawGfxFrameBegin(void) {
	int width, height;
	V.passOpen = V.passUsed = false;
	V.clipped = false;
	V.image = NULL;
	if (V.gl) {
		// A core's context may have been made current since the last frame.
		SDL_GL_MakeCurrent(app.window, V.context);
		SDL_GL_GetDrawableSize(app.window, &width, &height);
		if (V.stale) {
			SDL_GL_SetSwapInterval(settings.vsync ? 1 : 0);
			V.stale = false;
		}
		V.width = width, V.height = height;
		V.target = gfxGlScreen(V.device, 0, width, height);
		return;
	}
	SDL_Vulkan_GetDrawableSize(app.window, &width, &height);
	if (V.stale || width != V.width || height != V.height) {
		V.stale = !gfxVkSwapchain(V.device, width, height, settings.vsync);
		V.width = width, V.height = height;
	}
	V.target = V.stale ? NULL : gfxVkAcquire(V.device);
	if (!V.target && !V.stale) {
		// The window changed under the swapchain, so make it again, but only once.
		V.stale = !gfxVkSwapchain(V.device, width, height, settings.vsync);
		V.target = V.stale ? NULL : gfxVkAcquire(V.device);
	}
}

void drawGfxFrameEnd(void) {
	flush();
	if (screenPass()) {
		gfxEndPass(V.device);
		if (V.gl) {
			gfxGlPresent(V.device);
			SDL_GL_SwapWindow(app.window);
		} else {
			V.stale = !gfxVkPresent(V.device);
		}
	}
	V.target = NULL;
	V.passOpen = false;
}

void drawGfxPicture(const void* pixels, int width, int height, int pitch, bool xrgb) {
	enum DrawFormat const format = xrgb ? DRAW_ARGB8888 : DRAW_RGB565;
	if (!V.picture || V.picture->width != width || V.picture->height != height || V.picture->format != format) {
		if (V.picture) {
			drawGfxImageFree(V.picture);
			free(V.picture);
		}
		V.picture = calloc(1, sizeof *V.picture);
		if (!V.picture) {
			return;
		}
		*V.picture = (DrawImage) { NULL, NULL, width, height, format, 0 };
		if (!drawGfxImageMake(V.picture)) {
			free(V.picture);
			V.picture = NULL;
			return;
		}
	}
	drawGfxImageUpload(V.picture, pixels, pitch);
	V.showCore = false;
	++V.pictures;
}

static const float wholeTexture[4] = { 0, 0, 1, 1 };

// Draws the part of a picture's texture that uv gives into `to`, in a target of width by height, with
// the filter.
static void drawTexture(GfxTexture* texture, const float uv[4], SDL_Rect to, int width, int height, int filter) {
	struct GfxState state = { .topology = GFX_TRIANGLE_STRIP };
	bool const sgsr = filter == FILTER_SGSR && V.sgsrProgram;
	filter = filter == FILTER_SGSR ? FILTER_SMOOTH : filter;
	state.specs[0] = filter == FILTER_SMOOTH ? 1 : filter == FILTER_SHARP_SMOOTH ? 2 : 0;
	gfxUse(V.device, sgsr ? V.sgsrProgram : V.pictureProgram, &state);
	float const constants[8] = {
		2.0f * (float) to.x / (float) width - 1.0f, 2.0f * (float) to.y / (float) height - 1.0f,
		2.0f * (float) (to.x + to.w) / (float) width - 1.0f, 2.0f * (float) (to.y + to.h) / (float) height - 1.0f,
		uv[0], uv[1], uv[2], uv[3],
	};
	gfxConstants(V.device, constants, sizeof constants);
	gfxBindTexture(V.device, 0, texture, (struct GfxSampler) { filter == FILTER_SHARP ? GFX_NEAREST : GFX_LINEAR, 0, 0 });
	gfxViewport(V.device, 0, 0, (float) width, (float) height);
	gfxScissor(V.device, 0, 0, width, height);
	gfxDraw(V.device, 4, 0);
}

void drawGfxPictureDraw(SDL_Rect to, int filter) {
	flush();
	GfxTexture* const texture = V.showCore ? V.core : V.picture ? V.picture->gfx : NULL;
	if (!texture || !V.width || !V.height || !screenPass()) {
		return;
	}
	drawTexture(texture, V.showCore ? V.coreUv : wholeTexture, to, V.width, V.height, filter);
	V.image = NULL;
}

// ---- A core drawing with Vulkan (or with GL, on OpenGL)

const void* drawGfxCoreInterface(void) {
	return V.device && !V.gl ? gfxVkFrontend(V.device) : NULL;
}

bool drawGfxCoreFrame(int width, int height) {
	GfxTexture* const image = V.device && !V.gl ? gfxVkCorePicture(V.device, width, height) : NULL;
	if (!image) {
		return false;
	}
	V.core = image, V.coreWidth = width, V.coreHeight = height;
	memcpy(V.coreUv, wholeTexture, sizeof V.coreUv);
	V.showCore = true;
	++V.pictures;
	return true;
}

bool drawGfxGlFrame(unsigned texture, int textureWidth, int textureHeight, int width, int height, bool bottomLeft, void* fence) {
	if (!V.device || !V.gl || width < 1 || height < 1 || textureWidth < width || textureHeight < height) {
		return false;
	}
	gfxGlWait(V.device, fence);
	if (!V.glCore || V.glCoreName != texture || V.glCoreWidth != textureWidth || V.glCoreHeight != textureHeight) {
		flush();
		if (V.core == V.glCore) {
			V.core = NULL, V.showCore = false;
		}
		gfxDestroyTexture(V.device, V.glCore);
		V.glCore = gfxGlWrap(V.device, texture, textureWidth, textureHeight, GFX_FORMAT_RGBA8);
		V.glCoreName = texture, V.glCoreWidth = textureWidth, V.glCoreHeight = textureHeight;
		if (!V.glCore) {
			return false;
		}
	}
	V.core = V.glCore, V.coreWidth = width, V.coreHeight = height;
	float const u = (float) width / (float) textureWidth, v = (float) height / (float) textureHeight;
	float const uv[4] = { 0, bottomLeft ? v : 0, u, bottomLeft ? 0 : v };
	memcpy(V.coreUv, uv, sizeof uv);
	V.showCore = true;
	++V.pictures;
	return true;
}

static void readFree(void) {
	gfxDestroyTexture(V.device, V.readTarget);
	gfxDestroyReadback(V.device, V.readback);
	V.readTarget = NULL, V.readback = NULL;
}

// Draws the core's image unchanged into a target of our own, which can be copied from where the core's
// image can't, and reads that back.
bool drawGfxCoreRead(void* pixels, bool keep) {
	if (!V.showCore || !V.core || V.target) {
		return false;
	}
	int const w = V.coreWidth, h = V.coreHeight;
	if (!V.readTarget || !V.readback || V.readWidth != w || V.readHeight != h) {
		readFree();
		V.readTarget = gfxCreateTexture(V.device, &(struct GfxTextureInfo) { w, h, GFX_FORMAT_BGRA8, GFX_TEXTURE_TARGET | GFX_TEXTURE_SAMPLED, 1 });
		V.readback = gfxCreateReadback(V.device, (size_t) w * (size_t) h * 4);
		V.readWidth = w, V.readHeight = h;
	}
	bool read = false;
	if (V.readTarget && V.readback) {
		struct GfxPass const pass = { .colors = { { V.readTarget, GFX_DISCARD, false, { 0, 0, 0, 0 } } } };
		gfxBeginPass(V.device, &pass);
		drawTexture(V.core, V.coreUv, (SDL_Rect) { 0, 0, w, h }, w, h, FILTER_SHARP);
		gfxEndPass(V.device);
		gfxReadTexture(V.device, V.readback, V.readTarget, 0, 0, w, h);
		const void* data = gfxReadbackWait(V.device, V.readback);
		if (data) {
			memcpy(pixels, data, (size_t) w * (size_t) h * 4);
			read = true;
		}
	}
	if (!keep) {
		readFree();
	}
	return read;
}

// ---- An emulator's effects

GfxDevice* drawGfxEffects(void) {
	flush();
	if (V.passOpen) {
		gfxEndPass(V.device);
		V.passOpen = false;
	}
	return V.device;
}

GfxTexture* drawGfxPictureTexture(int* width, int* height, bool* fresh) {
	*fresh = V.pictures != V.picturesTaken;
	V.picturesTaken = V.pictures;
	if (V.showCore) {
		// An effect takes a whole picture with row 0 at the top. A GL core's picture is part of its texture
		// and upside down, so it's drawn plainly instead.
		*width = V.coreWidth, *height = V.coreHeight;
		return memcmp(V.coreUv, wholeTexture, sizeof wholeTexture) ? NULL : V.core;
	}
	*width = V.picture ? V.picture->width : 0, *height = V.picture ? V.picture->height : 0;
	return V.picture ? V.picture->gfx : NULL;
}

GfxProgram* drawGfxProgram(const struct GfxProgramInfo* info) {
	struct GfxProgramInfo program = *info;
	program.vertex = (struct GfxCode) GFX_CODE(effect_vert);
	return gfxCreateProgram(V.device, &program);
}

bool drawGfxScreen(SDL_Rect to) {
	if (!screenPass() || to.w < 1 || to.h < 1) {
		return false;
	}
	gfxViewport(V.device, (float) to.x, (float) to.y, (float) to.w, (float) to.h);
	int const x0 = SDL_max(to.x, 0), y0 = SDL_max(to.y, 0), x1 = SDL_min(to.x + to.w, V.width), y1 = SDL_min(to.y + to.h, V.height);
	if (x1 <= x0 || y1 <= y0) {
		return false;
	}
	gfxScissor(V.device, x0, y0, x1 - x0, y1 - y0);
	V.image = NULL;
	return true;
}

void drawGfxTexture(GfxTexture* texture, SDL_Rect to, int filter) {
	flush();
	if (!texture || !V.width || !V.height || !screenPass()) {
		return;
	}
	drawTexture(texture, wholeTexture, to, V.width, V.height, filter);
	V.image = NULL;
}

void drawGfxCoreDone(void) {
	if (!V.device) {
		return;
	}
	readFree();
	V.core = NULL;
	V.showCore = false;
	if (V.gl) {
		gfxDestroyTexture(V.device, V.glCore);
		V.glCore = NULL, V.glCoreName = 0;
	} else {
		gfxVkCoreDone(V.device);
	}
}
