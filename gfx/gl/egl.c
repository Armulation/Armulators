/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#include "gfx-egl.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The few EGL names used here, so the build needs no EGL headers.
typedef void* EGLDisplay;
typedef void* EGLConfig;
typedef void* EGLContext;
typedef void* EGLSurface;
typedef int32_t EGLint;
typedef unsigned EGLBoolean;
typedef unsigned EGLenum;

enum {
	EGL_NONE = 0x3038, EGL_RENDERABLE_TYPE = 0x3040, EGL_SURFACE_TYPE = 0x3033, EGL_PBUFFER_BIT = 0x0001, EGL_OPENGL_ES3_BIT = 0x0040,
	EGL_OPENGL_ES_API = 0x30A0, EGL_OPENGL_API = 0x30A2, EGL_CONTEXT_MAJOR_VERSION = 0x3098, EGL_CONTEXT_MINOR_VERSION = 0x30FB,
	EGL_CONTEXT_OPENGL_PROFILE_MASK = 0x30FD, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT = 1, EGL_EXTENSIONS = 0x3055, EGL_WIDTH = 0x3057,
	EGL_HEIGHT = 0x3056, EGL_PLATFORM_SURFACELESS_MESA = 0x31DD, EGL_CONFIG_ID = 0x3028, EGL_CONTEXT_CLIENT_TYPE = 0x3097,
	EGL_CONTEXT_OPENGL_DEBUG = 0x31B0, EGL_TRUE = 1, EGL_CONTEXT_FLAGS_KHR = 0x30FC, EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR = 1,
};

struct GfxEgl {
	void* egl;
	void* gles;
	EGLDisplay display;
	EGLContext context;
	EGLSurface surface;
	// For a context sharing the frontend's: its API, and the frontend's GL functions.
	bool shared;
	EGLenum api;
	void* (*getProc)(const char* name);

	EGLDisplay (*eglGetDisplay)(void*);
	EGLDisplay (*eglGetPlatformDisplayEXT)(EGLenum, void*, const EGLint*);
	EGLBoolean (*eglInitialize)(EGLDisplay, EGLint*, EGLint*);
	EGLBoolean (*eglTerminate)(EGLDisplay);
	EGLBoolean (*eglBindAPI)(EGLenum);
	EGLenum (*eglQueryAPI)(void);
	EGLContext (*eglGetCurrentContext)(void);
	EGLDisplay (*eglGetCurrentDisplay)(void);
	EGLBoolean (*eglQueryContext)(EGLDisplay, EGLContext, EGLint, EGLint*);
	EGLBoolean (*eglChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*);
	EGLContext (*eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*);
	EGLSurface (*eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint*);
	EGLBoolean (*eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
	EGLBoolean (*eglDestroyContext)(EGLDisplay, EGLContext);
	EGLBoolean (*eglDestroySurface)(EGLDisplay, EGLSurface);
	const char* (*eglQueryString)(EGLDisplay, EGLint);
	void* (*eglGetProcAddress)(const char*);
};

void* gfxEglProc(struct GfxEgl* g, const char* name) {
	if (g->shared && g->getProc && !strncmp(name, "gl", 2)) {
		return g->getProc(name);
	}
	void* f = g->gles ? dlsym(g->gles, name) : NULL;
	if (!f && g->egl) {
		f = dlsym(g->egl, name);
	}
	if (!f && g->eglGetProcAddress) {
		f = g->eglGetProcAddress(name);
	}
	return f;
}

#define LOAD(name) (*(void**) &g->name = gfxEglProc(g, #name), g->name != NULL)

static bool loadEgl(struct GfxEgl* g, char* error, size_t errorSize) {
	g->egl = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
	if (!g->egl) {
		g->egl = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
	}
	if (!g->egl) {
		snprintf(error, errorSize, "no libEGL");
		return false;
	}
	*(void**) &g->eglGetProcAddress = dlsym(g->egl, "eglGetProcAddress");
	(void) LOAD(eglGetPlatformDisplayEXT);
	if (!(LOAD(eglGetDisplay) && LOAD(eglInitialize) && LOAD(eglTerminate) && LOAD(eglBindAPI) && LOAD(eglQueryAPI) && LOAD(eglGetCurrentContext) &&
	      LOAD(eglGetCurrentDisplay) && LOAD(eglQueryContext) && LOAD(eglChooseConfig) && LOAD(eglCreateContext) && LOAD(eglCreatePbufferSurface) &&
	      LOAD(eglMakeCurrent) && LOAD(eglDestroyContext) && LOAD(eglDestroySurface) && LOAD(eglQueryString))) {
		snprintf(error, errorSize, "an incomplete libEGL");
		return false;
	}
	return true;
}

// Makes a GLES 3.0 context on the display, current with no surface, or with a 1x1 pbuffer if that
// fails. With debug, it asks for a debug context where the display can make one, through EGL 1.5's
// attribute, then EGL_KHR_create_context's flag, and otherwise makes an ordinary one.
static bool makeContext(struct GfxEgl* g, EGLDisplay display, bool debug) {
	g->eglBindAPI(EGL_OPENGL_ES_API);
	EGLint const attributes[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
	EGLint const pbufferAttributes[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE };
	EGLint const debugs[][2] = { { EGL_CONTEXT_OPENGL_DEBUG, EGL_TRUE }, { EGL_CONTEXT_FLAGS_KHR, EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR } };
	EGLConfig config = NULL;
	EGLint count = 0;
	if (!g->eglChooseConfig(display, attributes, &config, 1, &count) || !count) {
		config = NULL;
	}
	EGLContext context = NULL;
	for (int i = debug ? 0 : 2; i <= 2 && !context; ++i) {
		EGLint const version[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, i < 2 ? debugs[i][0] : EGL_NONE, i < 2 ? debugs[i][1] : 0,
			                       EGL_NONE };
		context = g->eglCreateContext(display, config, NULL, version);
	}
	if (!context) {
		return false;
	}
	if (g->eglMakeCurrent(display, NULL, NULL, context)) {
		g->context = context;
		return true;
	}
	EGLConfig pbufferConfig = NULL;
	EGLint const size[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
	EGLSurface surface = NULL;
	if (g->eglChooseConfig(display, pbufferAttributes, &pbufferConfig, 1, &count) && count &&
	    (surface = g->eglCreatePbufferSurface(display, pbufferConfig, size)) && g->eglMakeCurrent(display, surface, surface, context)) {
		g->context = context;
		g->surface = surface;
		return true;
	}
	if (surface) {
		g->eglDestroySurface(display, surface);
	}
	g->eglDestroyContext(display, context);
	return false;
}

static struct GfxEgl* failed(struct GfxEgl* g) {
	gfxEglDestroy(g);
	return NULL;
}

struct GfxEgl* gfxEglCreate(bool debug, char* error, size_t errorSize) {
	struct GfxEgl* g = calloc(1, sizeof *g);
	if (!g) {
		snprintf(error, errorSize, "out of memory");
		return NULL;
	}
	if (!loadEgl(g, error, errorSize)) {
		return failed(g);
	}
	g->gles = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_LOCAL);
	g->api = EGL_OPENGL_ES_API;
	char const* clientExtensions = g->eglQueryString(NULL, EGL_EXTENSIONS);
	bool const surfaceless = g->eglGetPlatformDisplayEXT && clientExtensions && strstr(clientExtensions, "EGL_MESA_platform_surfaceless");
	for (int attempt = surfaceless ? 0 : 1; attempt < 2 && !g->context; ++attempt) {
		EGLDisplay display = attempt == 0 ? g->eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, NULL, NULL) : g->eglGetDisplay(NULL);
		if (!display || !g->eglInitialize(display, NULL, NULL)) {
			continue;
		}
		if (makeContext(g, display, debug)) {
			g->display = display;
		} else {
			g->eglTerminate(display);
		}
	}
	if (!g->context) {
		snprintf(error, errorSize, "no GLES 3.0 context from EGL");
		return failed(g);
	}
	return g;
}

struct GfxEgl* gfxEglCreateShared(void* (*getProc)(const char* name), char* error, size_t errorSize) {
	struct GfxEgl* g = calloc(1, sizeof *g);
	if (!g) {
		snprintf(error, errorSize, "out of memory");
		return NULL;
	}
	g->shared = true, g->getProc = getProc;
	if (!loadEgl(g, error, errorSize)) {
		return failed(g);
	}
	EGLContext const frontend = g->eglGetCurrentContext();
	EGLint configId = 0, type = 0, count = 0;
	EGLConfig config = NULL;
	if (!frontend || !(g->display = g->eglGetCurrentDisplay()) || !g->eglQueryContext(g->display, frontend, EGL_CONFIG_ID, &configId) ||
	    !g->eglQueryContext(g->display, frontend, EGL_CONTEXT_CLIENT_TYPE, &type)) {
		// The display is the frontend's, so it's not ours to terminate.
		g->display = NULL;
		snprintf(error, errorSize, "the frontend's context isn't an EGL one");
		return failed(g);
	}
	EGLint const byId[] = { EGL_CONFIG_ID, configId, EGL_NONE };
	g->eglChooseConfig(g->display, byId, &config, 1, &count);
	EGLint const es[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE };
	EGLint const core[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3, EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
		                    EGL_NONE };
	g->api = (EGLenum) type;
	EGLenum const api = g->eglQueryAPI();
	g->eglBindAPI(g->api);
	if (count) {
		g->context = g->eglCreateContext(g->display, config, frontend, g->api == EGL_OPENGL_API ? core : es);
	}
	g->eglBindAPI(api);
	char const* extensions = g->eglQueryString(g->display, EGL_EXTENSIONS);
	if (g->context && !(extensions && strstr(extensions, "EGL_KHR_surfaceless_context"))) {
		EGLint const size[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
		g->surface = g->eglCreatePbufferSurface(g->display, config, size);
		if (!g->surface) {
			g->eglDestroyContext(g->display, g->context);
			g->context = NULL;
		}
	}
	if (!g->context) {
		g->display = NULL;
		snprintf(error, errorSize, "no context sharing the frontend's");
		return failed(g);
	}
	return g;
}

void gfxEglUse(struct GfxEgl* g) {
	if (g->shared) {
		g->eglBindAPI(g->api);
	}
	if (g->eglGetCurrentContext() != g->context) {
		g->eglMakeCurrent(g->display, g->surface, g->surface, g->context);
	}
}

void gfxEglRelease(struct GfxEgl* g) {
	if (g->shared) {
		g->eglBindAPI(g->api);
	}
	if (g->eglGetCurrentContext() == g->context) {
		g->eglMakeCurrent(g->display, NULL, NULL, NULL);
	}
}

void gfxEglDestroy(struct GfxEgl* g) {
	if (!g) {
		return;
	}
	if (g->context) {
		gfxEglRelease(g);
		g->eglDestroyContext(g->display, g->context);
	}
	if (g->surface) {
		g->eglDestroySurface(g->display, g->surface);
	}
	// A shared context's display is the frontend's.
	if (g->display && !g->shared) {
		g->eglTerminate(g->display);
	}
	if (g->gles) {
		dlclose(g->gles);
	}
	if (g->egl) {
		dlclose(g->egl);
	}
	free(g);
}

// The context gfxEglDevice's device loads its functions from while it's being made. gfxGlCreate looks
// them all up then.
static _Thread_local struct GfxEgl* making;

static void* makingProc(const char* name) {
	return gfxEglProc(making, name);
}

GfxDevice* gfxEglDevice(struct GfxEgl* g, const struct GfxGlOptions* options, char* error, size_t errorSize) {
	struct GfxGlOptions o = options ? *options : (struct GfxGlOptions) { 0 };
	o.getProcAddress = makingProc;
	gfxEglUse(g);
	making = g;
	GfxDevice* d = gfxGlCreate(&o, error, errorSize);
	making = NULL;
	return d;
}
