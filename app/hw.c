/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// A core that draws with the GPU (RETRO_ENVIRONMENT_SET_HW_RENDER) gets a GL context of its own beside
// the renderer's, current while the core runs, and a framebuffer it draws each frame into. The frame
// is read back as a picture, which then shows, records and goes under the menus as any core's does.

#include "frontend.h"

#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <unistd.h>
#include "pixels.h"

// The few GL names used here, the same in GL and GLES.
typedef unsigned GLuint;
typedef unsigned GLenum;
typedef int GLint;
typedef int GLsizei;
enum {
	GL_TEXTURE_2D = 0x0DE1,
	GL_UNSIGNED_BYTE = 0x1401,
	GL_RGBA = 0x1908,
	GL_PACK_ALIGNMENT = 0x0D05,
	GL_TEXTURE_MIN_FILTER = 0x2801,
	GL_NEAREST = 0x2600,
	GL_RGBA8 = 0x8058,
	GL_DEPTH24_STENCIL8 = 0x88F0,
	GL_DEPTH_COMPONENT16 = 0x81A5,
	GL_FRAMEBUFFER = 0x8D40,
	GL_RENDERBUFFER = 0x8D41,
	GL_COLOR_ATTACHMENT0 = 0x8CE0,
	GL_DEPTH_ATTACHMENT = 0x8D00,
	GL_DEPTH_STENCIL_ATTACHMENT = 0x821A,
	GL_FRAMEBUFFER_COMPLETE = 0x8CD5,
	GL_FRAMEBUFFER_BINDING = 0x8CA6, GL_TEXTURE_BINDING_2D = 0x8069,
	GL_RENDERBUFFER_BINDING = 0x8CA7, GL_MAX_TEXTURE_SIZE = 0x0D33,
	GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9, GL_COLOR_BUFFER_BIT = 0x4000,
};

static struct {
	void (*GenFramebuffers)(GLsizei, GLuint*);
	void (*DeleteFramebuffers)(GLsizei, const GLuint*);
	void (*BindFramebuffer)(GLenum, GLuint);
	void (*FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
	void (*FramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
	GLenum (*CheckFramebufferStatus)(GLenum);
	void (*GenRenderbuffers)(GLsizei, GLuint*);
	void (*DeleteRenderbuffers)(GLsizei, const GLuint*);
	void (*BindRenderbuffer)(GLenum, GLuint);
	void (*RenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
	void (*GenTextures)(GLsizei, GLuint*);
	void (*DeleteTextures)(GLsizei, const GLuint*);
	void (*BindTexture)(GLenum, GLuint);
	void (*TexParameteri)(GLenum, GLenum, GLint);
	void (*TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
	void (*PixelStorei)(GLenum, GLint);
	void (*ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
	void (*GetIntegerv)(GLenum, GLint*);
} gl;

static void (*blitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, unsigned, GLenum);
static void (*finish)(void);
static SDL_GLContext presentationContext;
static GLuint presentationFramebuffer;

// What the core asked for, its context, how deeply it's current, and its framebuffer.
static struct retro_hw_render_callback hw;
static bool asked;
static SDL_GLContext context;
static int depth;
static GLuint framebuffer, color, depthBuffer;
static uint8_t *readBack, *picture;
static size_t pictureSize;
static unsigned framebufferWidth, framebufferHeight;

static bool loadGl(void) {
	void** functions = (void**) &gl;
	const char* names[] = { "glGenFramebuffers", "glDeleteFramebuffers", "glBindFramebuffer", "glFramebufferTexture2D",
		"glFramebufferRenderbuffer", "glCheckFramebufferStatus", "glGenRenderbuffers", "glDeleteRenderbuffers", "glBindRenderbuffer",
		"glRenderbufferStorage", "glGenTextures", "glDeleteTextures", "glBindTexture", "glTexParameteri", "glTexImage2D",
		"glPixelStorei", "glReadPixels", "glGetIntegerv" };
	bool found = true;
	for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
		functions[i] = SDL_GL_GetProcAddress(names[i]);
		found &= functions[i] != NULL;
	}
	blitFramebuffer = (void*) SDL_GL_GetProcAddress("glBlitFramebuffer");
	finish = (void*) SDL_GL_GetProcAddress("glFinish");
	return found;
}

// GLES on Android and where the renderer is SDL's GLES one, desktop GL where it's SDL's GL one; none
// with the software renderer.
static bool gles(void) {
	SDL_RendererInfo info;
	return SDL_GetRendererInfo(app.renderer, &info) == 0 && !strncmp(info.name, "opengles", 8);
}

static bool glRenderer(void) {
	SDL_RendererInfo info;
	return app.renderer && SDL_GetRendererInfo(app.renderer, &info) == 0 && !strncmp(info.name, "opengl", 6);
}

bool hwPreferred(unsigned* type) {
	if (!glRenderer()) {
		return false;
	}
	*type = gles() ? RETRO_HW_CONTEXT_OPENGLES3 : RETRO_HW_CONTEXT_OPENGL_CORE;
	return true;
}

static uintptr_t currentFramebuffer(void) {
	return framebuffer;
}

static retro_proc_address_t procAddress(const char* name) {
	return (retro_proc_address_t) SDL_GL_GetProcAddress(name);
}

bool hwAsk(struct retro_hw_render_callback* callback) {
	if (callback->context_type == RETRO_HW_CONTEXT_VULKAN) return hwVulkanAsk(callback);
	bool const es = callback->context_type == RETRO_HW_CONTEXT_OPENGLES2 || callback->context_type == RETRO_HW_CONTEXT_OPENGLES3 ||
	                callback->context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION;
	bool const desktop = callback->context_type == RETRO_HW_CONTEXT_OPENGL || callback->context_type == RETRO_HW_CONTEXT_OPENGL_CORE;
	if (!glRenderer() || (es ? !gles() : !desktop || gles())) {
		return false;
	}
	callback->get_current_framebuffer = currentFramebuffer;
	callback->get_proc_address = procAddress;
	hw = *callback;
	asked = true;
	return true;
}

void hwBegin(void) {
	if (context && depth++ == 0) {
		SDL_GL_MakeCurrent(app.window, context);
	}
}

// The renderer makes its own context current again as it next draws.
void hwEnd(void) {
	if (context && --depth == 0) {
		SDL_GL_MakeCurrent(app.window, NULL);
	}
}

static void dropFramebuffer(void) {
	if (framebuffer) {
		gl.DeleteFramebuffers(1, &framebuffer);
		gl.DeleteTextures(1, &color);
		if (depthBuffer) {
			gl.DeleteRenderbuffers(1, &depthBuffer);
		}
	}
	framebuffer = color = depthBuffer = 0;
	framebufferWidth = framebufferHeight = 0;
}

// Allocate before replacing the old attachments: a rejected size keeps the last
// working framebuffer. The core's GL context and objects survive a scale change.
static bool sizeFramebuffer(unsigned width, unsigned height) {
	GLint maxSize, wasFramebuffer, wasTexture, wasRenderbuffer;
	gl.GetIntegerv(GL_MAX_TEXTURE_SIZE, &maxSize);
	if (!width || !height || width > (unsigned) maxSize || height > (unsigned) maxSize) return false;
	gl.GetIntegerv(GL_FRAMEBUFFER_BINDING, &wasFramebuffer);
	gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &wasTexture);
	gl.GetIntegerv(GL_RENDERBUFFER_BINDING, &wasRenderbuffer);
	GLuint nextFramebuffer = 0, nextColor = 0, nextDepth = 0;
	gl.GenTextures(1, &nextColor);
	gl.BindTexture(GL_TEXTURE_2D, nextColor);
	gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei) width, (GLsizei) height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	gl.GenFramebuffers(1, &nextFramebuffer);
	gl.BindFramebuffer(GL_FRAMEBUFFER, nextFramebuffer);
	gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, nextColor, 0);
	if (hw.depth) {
		gl.GenRenderbuffers(1, &nextDepth);
		gl.BindRenderbuffer(GL_RENDERBUFFER, nextDepth);
		gl.RenderbufferStorage(GL_RENDERBUFFER, hw.stencil ? GL_DEPTH24_STENCIL8 : GL_DEPTH_COMPONENT16, (GLsizei) width, (GLsizei) height);
		gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, hw.stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, nextDepth);
	}
	bool ok = gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	if (ok) {
		if (framebuffer && wasFramebuffer == (GLint) framebuffer) wasFramebuffer = (GLint) nextFramebuffer;
		if (color && wasTexture == (GLint) color) wasTexture = (GLint) nextColor;
		if (depthBuffer && wasRenderbuffer == (GLint) depthBuffer) wasRenderbuffer = (GLint) nextDepth;
		dropFramebuffer();
		framebuffer = nextFramebuffer; color = nextColor; depthBuffer = nextDepth;
		framebufferWidth = width; framebufferHeight = height;
	} else {
		gl.DeleteFramebuffers(1, &nextFramebuffer);
		gl.DeleteTextures(1, &nextColor);
		if (nextDepth) gl.DeleteRenderbuffers(1, &nextDepth);
	}
	gl.BindFramebuffer(GL_FRAMEBUFFER, (GLuint) wasFramebuffer);
	gl.BindTexture(GL_TEXTURE_2D, (GLuint) wasTexture);
	gl.BindRenderbuffer(GL_RENDERBUFFER, (GLuint) wasRenderbuffer);
	return ok;
}

bool hwResize(const struct retro_game_geometry* geometry) {
	if (hwVulkanRunning()) return hwVulkanResize(geometry);
	if (!context) return true;
	if (geometry->max_width == framebufferWidth && geometry->max_height == framebufferHeight) return true;
	hwBegin();
	bool ok = sizeFramebuffer(geometry->max_width, geometry->max_height);
	hwEnd();
	if (!ok) osd("Can't resize the framebuffer the core draws in");
	return ok;
}

void hwStop(void) {
	hwVulkanStop();
	if (context) {
		hwBegin();
		if (hw.context_destroy) {
			hw.context_destroy();
		}
		dropFramebuffer();
		if (presentationFramebuffer) gl.DeleteFramebuffers(1, &presentationFramebuffer);
		SDL_GL_MakeCurrent(app.window, NULL);
		SDL_GL_DeleteContext(context);
	}
	context = NULL;
	depth = 0;
	asked = false;
	free(readBack);
	free(picture);
	readBack = picture = NULL;
	pictureSize = 0;
	presentationFramebuffer = 0;
	presentationContext = NULL;
}

// After the game loads: the context the core asked for, its framebuffer as large as the core's
// largest picture, and the core told it has them.
bool hwStart(const struct retro_game_geometry* geometry) {
	if (!hwVulkanStart(geometry)) return false;
	if (!asked) {
		return true;
	}
	bool const es = hw.context_type != RETRO_HW_CONTEXT_OPENGL && hw.context_type != RETRO_HW_CONTEXT_OPENGL_CORE;
	unsigned major = hw.version_major, minor = hw.version_minor;
	if (hw.context_type == RETRO_HW_CONTEXT_OPENGLES2 || hw.context_type == RETRO_HW_CONTEXT_OPENGLES3) {
		major = hw.context_type == RETRO_HW_CONTEXT_OPENGLES2 ? 2 : 3;
		minor = 0;
	}
	int profile = 0, wasMajor = 0, wasMinor = 0;
	SDL_GL_GetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, &profile);
	SDL_GL_GetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, &wasMajor);
	SDL_GL_GetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, &wasMinor);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, es ? SDL_GL_CONTEXT_PROFILE_ES
	                                                 : hw.context_type == RETRO_HW_CONTEXT_OPENGL_CORE ? SDL_GL_CONTEXT_PROFILE_CORE : 0);
	if (major) {
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, (int) major);
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, (int) minor);
	}
	int wasSharing = 0;
	SDL_GL_GetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, &wasSharing);
	presentationContext = SDL_GL_GetCurrentContext();
	SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, presentationContext != NULL);
	context = SDL_GL_CreateContext(app.window);
	if (!context && presentationContext) {
		SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
		presentationContext = NULL;
		context = SDL_GL_CreateContext(app.window);
	}
	SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, wasSharing);
	// The renderer's own back: with others, SDL makes the window again as the renderer is (Reset All
	// Settings), and this context no longer draws to it.
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, profile);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, wasMajor);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, wasMinor);
	if (!context) {
		osd("Can't make the GL context the core draws with: %s", SDL_GetError());
		asked = false;
		return false;
	}
	depth = 1;
	bool found = loadGl();
	if (found) found = sizeFramebuffer(geometry->max_width, geometry->max_height);
	if (!found) {
		osd("Can't make the framebuffer the core draws in");
		hwStop();
		return false;
	}
	blitFramebuffer = (void*) SDL_GL_GetProcAddress("glBlitFramebuffer");
	finish = (void*) SDL_GL_GetProcAddress("glFinish");
	if (hw.context_reset) {
		hw.context_reset();
	}
	hwEnd();
	return true;
}

bool hwRunning(void) {
	return context != NULL || hwVulkanRunning();
}

bool hwCanPresent(void) {
	if (hwVulkanRunning()) return hwVulkanCanPresent();
	return context && presentationContext && blitFramebuffer && finish;
}

// The core's context shares texture objects with SDL's renderer. Copy directly into
// SDL's RGBA texture: no GPU -> CPU download, conversion and upload for each frame.
bool hwPresent(SDL_Texture* texture, unsigned width, unsigned height) {
	if (hwVulkanRunning()) return hwVulkanPresent(texture, width, height);
	if (!hwCanPresent() || width > framebufferWidth || height > framebufferHeight) return false;
	if (SDL_GL_BindTexture(texture, NULL, NULL)) {
		SDL_GL_MakeCurrent(app.window, context);
		return false;
	}
	GLint target;
	gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &target);
	bool sameContext = SDL_GL_GetCurrentContext() == presentationContext;
	// Finish SDL's previous reads before overwriting the texture, then finish our
	// copy before SDL reads it again. No GL3 sync calls are needed in SDL's ES2 context.
	finish();
	SDL_GL_UnbindTexture(texture);
	SDL_GL_MakeCurrent(app.window, context);
	if (!sameContext) { presentationContext = NULL; return false; }
	if (!presentationFramebuffer) gl.GenFramebuffers(1, &presentationFramebuffer);
	gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, presentationFramebuffer);
	gl.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, (GLuint) target, 0);
	bool ready = gl.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	if (ready) {
		gl.BindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
		blitFramebuffer(0, 0, width, height, 0, hw.bottom_left_origin ? height : 0,
			width, hw.bottom_left_origin ? 0 : height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		finish();
	}
	gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
	return ready;
}

// The frame the core drew, as XRGB8888 rows from the top (pitch width * 4), with the core's context
// current.
const void* hwRead(unsigned width, unsigned height) {
	if (hwVulkanRunning()) return hwVulkanRead(width, height);
	if (!context || !width || !height || width > framebufferWidth || height > framebufferHeight) return NULL;
	size_t const size = (size_t) width * height * 4;
	if (size > pictureSize) {
		free(readBack);
		free(picture);
		readBack = malloc(size);
		picture = malloc(size);
		pictureSize = readBack && picture ? size : 0;
		if (!pictureSize) {
			return NULL;
		}
	}
	gl.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	gl.PixelStorei(GL_PACK_ALIGNMENT, 4);
	gl.ReadPixels(0, 0, (GLsizei) width, (GLsizei) height, GL_RGBA, GL_UNSIGNED_BYTE, readBack);
	gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
	for (unsigned y = 0; y < height; ++y) {
		const uint32_t* in = (const uint32_t*) readBack + (size_t) (hw.bottom_left_origin ? height - 1 - y : y) * width;
		uint32_t* out = (uint32_t*) picture + (size_t) y * width;
		gpuPixelsToXrgb(out, in, width, false);
	}
	return picture;
}

const void* hwReadFrame(unsigned width, unsigned height, bool buffered) {
	return hwVulkanRunning() ? hwVulkanReadFrame(width, height, buffered) : hwRead(width, height);
}

enum {
	EGL_EXTENSIONS = 0x3055, EGL_WIDTH = 0x3057, EGL_HEIGHT = 0x3056, EGL_NONE = 0x3038,
	EGL_LINUX_DMA_BUF_EXT = 0x3270, EGL_LINUX_DRM_FOURCC_EXT = 0x3271,
	EGL_DMA_BUF_PLANE0_FD_EXT = 0x3272, EGL_DMA_BUF_PLANE0_OFFSET_EXT = 0x3273, EGL_DMA_BUF_PLANE0_PITCH_EXT = 0x3274,
	EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT = 0x3443, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT = 0x3444,
	DRM_FORMAT_ABGR8888 = 0x34324241,
	EGL_SYNC_NATIVE_FENCE_ANDROID = 0x3144, EGL_SYNC_NATIVE_FENCE_FD_ANDROID = 0x3145,
	GL_SYNC_GPU_COMMANDS_COMPLETE = 0x9117,
};
#define GL_TIMEOUT_IGNORED 0xFFFFFFFFFFFFFFFFull

static struct {
	SDL_GLContext context, renderer;
	void* display;
	void* library;
	void* (*currentDisplay)(void);
	const char* (*queryString)(void*, int);
	void* (*createImage)(void*, void*, unsigned, void*, const int*);
	unsigned (*destroyImage)(void*, void*);
	void (*imageTarget)(unsigned, void*);
	struct { uint64_t id; void* image; GLuint texture; } images[4];
	GLuint read, draw;
	bool ready, modifiers;
	// The hand-over on the GPU: Android native fences (sync files) between Vulkan and EGL, GL fences
	// between this context and SDL's.
	void* (*createSync)(void*, unsigned, const int*);
	unsigned (*destroySync)(void*, void*);
	int (*waitSync)(void*, void*, int);
	int (*dupNativeFence)(void*, void*);
	void* (*fenceSync)(GLenum, unsigned);
	void (*glWaitSync)(void*, unsigned, unsigned long long);
	void (*deleteSync)(void*);
	void (*flush)(void);
	bool fences;
} external;

bool hwSharedReady(void) { return external.ready; }

void hwSharedStop(void) {
	SDL_GLContext was = SDL_GL_GetCurrentContext();
	bool current = external.context && SDL_GL_MakeCurrent(app.window, external.context) == 0;
	if (current && finish) finish();
	for (unsigned i = 0; i < 4; i++) {
		if (current && external.images[i].texture) gl.DeleteTextures(1, &external.images[i].texture);
		if (external.images[i].image && external.destroyImage) external.destroyImage(external.display, external.images[i].image);
	}
	if (current && external.read) gl.DeleteFramebuffers(1, &external.read);
	if (current && external.draw) gl.DeleteFramebuffers(1, &external.draw);
	if (external.context) SDL_GL_DeleteContext(external.context);
	if (was != external.context) SDL_GL_MakeCurrent(app.window, was);
	if (external.library) SDL_UnloadObject(external.library);
	memset(&external, 0, sizeof external);
}

bool hwSharedStart(void) {
	if (external.ready) return true;
	if (getenv("ARMULATORS_VULKAN_READBACK")) return false;
	if (!glRenderer()) return false;
	// SDL may have released its context after the previous core stopped.
	SDL_RenderFlush(app.renderer);
	SDL_RenderClear(app.renderer);
	external.renderer = SDL_GL_GetCurrentContext();
	if (!external.renderer) return false;
	int profile, major, minor, sharing;
	SDL_GL_GetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, &profile);
	SDL_GL_GetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, &major);
	SDL_GL_GetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, &minor);
	SDL_GL_GetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, &sharing);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, gles() ? SDL_GL_CONTEXT_PROFILE_ES : 0);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
	SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
	external.context = SDL_GL_CreateContext(app.window);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, profile);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, major);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, minor);
	SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, sharing);
	if (!external.context) return false;
	// GLX may return non-callable placeholders for EGL names. Resolve EGL from
	// its library, and only import when this context has an actual EGL display.
	external.library = SDL_LoadObject("libEGL.so.1");
	if (!external.library) external.library = SDL_LoadObject("libEGL.so");
	external.currentDisplay = external.library ? (void*) SDL_LoadFunction(external.library, "eglGetCurrentDisplay") : NULL;
	external.queryString = external.library ? (void*) SDL_LoadFunction(external.library, "eglQueryString") : NULL;
	void* (*getProc)(const char*) = external.library ? (void*) SDL_LoadFunction(external.library, "eglGetProcAddress") : NULL;
	external.createImage = getProc ? getProc("eglCreateImageKHR") : NULL;
	external.destroyImage = getProc ? getProc("eglDestroyImageKHR") : NULL;
	external.imageTarget = (void*) SDL_GL_GetProcAddress("glEGLImageTargetTexture2DOES");
	external.display = external.currentDisplay ? external.currentDisplay() : NULL;
	const char* extensions = external.display && external.queryString ? external.queryString(external.display, EGL_EXTENSIONS) : NULL;
	external.modifiers = extensions && strstr(extensions, "EGL_EXT_image_dma_buf_import_modifiers");
	external.ready = external.createImage && external.destroyImage && external.imageTarget && extensions &&
		strstr(extensions, "EGL_EXT_image_dma_buf_import") && loadGl() && blitFramebuffer && finish;
	external.createSync = getProc ? getProc("eglCreateSyncKHR") : NULL;
	external.destroySync = getProc ? getProc("eglDestroySyncKHR") : NULL;
	external.waitSync = getProc ? getProc("eglWaitSyncKHR") : NULL;
	external.dupNativeFence = getProc ? getProc("eglDupNativeFenceFDANDROID") : NULL;
	external.fenceSync = (void*) SDL_GL_GetProcAddress("glFenceSync");
	external.glWaitSync = (void*) SDL_GL_GetProcAddress("glWaitSync");
	external.deleteSync = (void*) SDL_GL_GetProcAddress("glDeleteSync");
	external.flush = (void*) SDL_GL_GetProcAddress("glFlush");
	external.fences = external.ready && !getenv("ARMULATORS_CPU_HANDOVER") && strstr(extensions, "EGL_ANDROID_native_fence_sync") &&
		strstr(extensions, "EGL_KHR_wait_sync") && external.createSync && external.destroySync && external.waitSync &&
		external.dupNativeFence && external.fenceSync && external.glWaitSync && external.deleteSync && external.flush;
	SDL_GL_MakeCurrent(app.window, external.renderer);
	if (!external.ready) hwSharedStop();
	return external.ready;
}

// The picture's EGL image and texture in the external context (current), made again when the image
// behind the index changes; false when EGL won't import it.
static bool sharedImport(unsigned index, const struct HwSharedImage* image) {
	if (external.images[index].id != image->serial) {
		if (external.images[index].texture) gl.DeleteTextures(1, &external.images[index].texture);
		if (external.images[index].image) external.destroyImage(external.display, external.images[index].image);
		memset(&external.images[index], 0, sizeof external.images[index]);
		const int attributes[] = { EGL_WIDTH, image->width, EGL_HEIGHT, image->height, EGL_LINUX_DRM_FOURCC_EXT, DRM_FORMAT_ABGR8888,
			EGL_DMA_BUF_PLANE0_FD_EXT, image->fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, image->offset, EGL_DMA_BUF_PLANE0_PITCH_EXT, image->pitch,
			external.modifiers ? EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT : EGL_NONE, 0, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, 0, EGL_NONE };
		external.images[index].image = external.createImage(external.display, NULL, EGL_LINUX_DMA_BUF_EXT, NULL, attributes);
		if (external.images[index].image) {
			gl.GenTextures(1, &external.images[index].texture);
			gl.BindTexture(GL_TEXTURE_2D, external.images[index].texture);
			external.imageTarget(GL_TEXTURE_2D, external.images[index].image);
			external.images[index].id = image->serial;
		}
	}
	return external.images[index].image != NULL;
}

// The picture copied into SDL's texture (target), in the external context.
static bool sharedCopy(unsigned index, const struct HwSharedImage* image, GLint target) {
	if (!external.read) gl.GenFramebuffers(1, &external.read);
	if (!external.draw) gl.GenFramebuffers(1, &external.draw);
	gl.BindFramebuffer(GL_READ_FRAMEBUFFER, external.read);
	gl.FramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, external.images[index].texture, 0);
	gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, external.draw);
	gl.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
	bool const complete = gl.CheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
		gl.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	if (complete) blitFramebuffer(0, 0, image->width, image->height, 0, 0, image->width, image->height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
	return complete;
}

bool hwSharedPresent(SDL_Texture* texture, unsigned index, const struct HwSharedImage* image) {
	if (!external.ready || index >= 4 || image->fd < 0 || image->offset > INT32_MAX || image->pitch > INT32_MAX) return false;
	if (SDL_GL_BindTexture(texture, NULL, NULL)) return false;
	SDL_GLContext renderer = SDL_GL_GetCurrentContext();
	GLint target;
	gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &target);
	finish();
	SDL_GL_UnbindTexture(texture);
	if (renderer != external.renderer) {
		hwSharedStop();
		if (!hwSharedStart()) return false;
		return hwSharedPresent(texture, index, image);
	}
	if (SDL_GL_MakeCurrent(app.window, external.context)) return false;
	bool const ready = sharedImport(index, image) && sharedCopy(index, image, target);
	if (ready) finish();
	SDL_GL_MakeCurrent(app.window, renderer);
	return ready;
}

bool hwSharedFences(void) { return external.ready && external.fences; }

// A sync file waited for on the CPU, where the GPU can't take it.
static void waitFile(int fd) {
	if (fd < 0) return;
	struct pollfd p = { fd, POLLIN, 0 };
	poll(&p, 1, -1);
	close(fd);
}

// hwSharedPresent with its waits on the GPU: GL waits for ready (Vulkan's sync file for the
// picture, owned here; -1 for none) and gives back in done the sync file of its copy (-1 when the
// copy was finished on the CPU instead), and SDL's context and this one wait on each other's GL
// fences instead of glFinish.
bool hwSharedPresentFenced(SDL_Texture* texture, unsigned index, const struct HwSharedImage* image, int ready, int* done) {
	*done = -1;
	if (!external.fences) {
		waitFile(ready);
		return hwSharedPresent(texture, index, image);
	}
	if (index >= 4 || image->fd < 0 || image->offset > INT32_MAX || image->pitch > INT32_MAX || SDL_GL_BindTexture(texture, NULL, NULL)) {
		waitFile(ready);
		return false;
	}
	SDL_GLContext renderer = SDL_GL_GetCurrentContext();
	GLint target;
	gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &target);
	// SDL's drawing with the texture comes before the copy into it.
	void* drawn = external.fenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	external.flush();
	SDL_GL_UnbindTexture(texture);
	if (renderer != external.renderer) {
		if (drawn) external.deleteSync(drawn);
		hwSharedStop();
		if (!hwSharedStart()) {
			waitFile(ready);
			return false;
		}
		return hwSharedPresentFenced(texture, index, image, ready, done);
	}
	if (SDL_GL_MakeCurrent(app.window, external.context)) {
		if (drawn) external.deleteSync(drawn);
		waitFile(ready);
		return false;
	}
	if (drawn) {
		external.glWaitSync(drawn, 0, GL_TIMEOUT_IGNORED);
		external.deleteSync(drawn);
	}
	// Vulkan's picture is done before the copy from it.
	if (ready >= 0) {
		const int attributes[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, ready, EGL_NONE };
		void* sync = external.createSync(external.display, EGL_SYNC_NATIVE_FENCE_ANDROID, attributes);
		if (sync) {
			external.waitSync(external.display, sync, 0);
			external.destroySync(external.display, sync);
		} else {
			waitFile(ready);
		}
	}
	bool const shown = sharedImport(index, image) && sharedCopy(index, image, target);
	// The copy's end: a sync file for Vulkan, which writes the picture again after it, and a GL fence
	// for SDL's drawing with the texture.
	const int none[] = { EGL_NONE };
	void* copied = external.createSync(external.display, EGL_SYNC_NATIVE_FENCE_ANDROID, none);
	void* blitted = external.fenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	external.flush();
	if (copied) {
		*done = external.dupNativeFence(external.display, copied);
		external.destroySync(external.display, copied);
	}
	if (*done < 0) finish();
	SDL_GL_MakeCurrent(app.window, renderer);
	if (blitted) {
		external.glWaitSync(blitted, 0, GL_TIMEOUT_IGNORED);
		external.deleteSync(blitted);
	}
	return shown;
}

void hwRendererGoing(void) {
	presentationContext = NULL;
	hwSharedStop();
}

void hwRendererReady(void) { hwVulkanRendererReady(); }
