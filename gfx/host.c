/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#include "gfx-egl.h"
#include "gfx-gl.h"
#include "gfx-host.h"
#include "gfx-vulkan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- A headless runner's host

static GfxDevice* ownDevice(void* user, char* error, size_t errorSize) {
	struct GfxOwnHost* h = user;
	if (h->vulkan) {
		return gfxVkCreate(&(struct GfxVkOptions) { .application = h->application, .cacheDirectory = h->cacheDirectory, .validation = h->validation,
		                                           .log = h->log, .user = h->user },
		                   error, errorSize);
	}
	// Created here, because this is the thread the renderer draws on.
	if (!h->egl && !(h->egl = gfxEglCreate(h->validation, error, errorSize))) {
		return NULL;
	}
	// On GL, validation means the driver's own debug output, including its warnings and performance messages.
	GfxDevice* d = gfxEglDevice(h->egl, &(struct GfxGlOptions) { .log = h->log, .user = h->user, .debug = h->validation, .cacheDirectory = h->cacheDirectory },
	                            error, errorSize);
	if (!d) {
		gfxEglDestroy(h->egl);
		h->egl = NULL;
	}
	return d;
}

// With GFX_CALL_TIMES=1, every gfx call is timed, and the calls that took the most are logged when the
// device is dropped.
static GfxDevice* ownMake(void* user, char* error, size_t errorSize) {
	GfxDevice* d = ownDevice(user, error, errorSize);
	if (d && getenv("GFX_CALL_TIMES") && strcmp(getenv("GFX_CALL_TIMES"), "0")) {
		gfxCallTimes(d, true);
	}
	return d;
}

static void ownDrop(void* user, GfxDevice* device) {
	struct GfxOwnHost* h = user;
	gfxCallReport(device);
	int const errors = h->vulkan ? gfxVkValidationErrors(device) : gfxGlErrors(device);
	if (errors) {
		fprintf(stderr, "gfx: %d %s errors\n", errors, h->vulkan ? "validation" : "GL");
	}
	gfxDestroy(device);
	gfxEglDestroy(h->egl);
	h->egl = NULL;
}

static void ownUse(void* user, GfxDevice* device) {
	(void) device;
	struct GfxOwnHost* h = user;
	if (h->egl) {
		gfxEglUse(h->egl);
	}
}

// Flushes, as a frontend showing the picture would.
static void ownFrame(void* user, GfxDevice* device, void* renderer) {
	(void) user, (void) renderer;
	gfxFlush(device);
}

struct GfxHost gfxOwnHost(struct GfxOwnHost* own) {
	return (struct GfxHost) { ownMake, ownDrop, ownUse, ownFrame, own };
}
