/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// A console renderer's host gives the renderer its gfx device and takes it back, so the renderer never
// creates a context or device itself. It works the same for every emulator's renderer. A headless
// runner's host creates a device of its own (gfxOwnHost, on an EGL GL context or on Vulkan). A libretro
// core's host uses the frontend's device or one sharing its objects. The app's host goes through the core.
//
// make returns the device on the thread the renderer draws on, current there (for a GL device, its
// context). drop takes it back on that thread. use, if set, makes the device current again on that
// thread before the renderer draws, for a GL context that takes turns with other contexts on the thread.
// It's NULL when nothing else is made current there. frame, if set, is called after each picture with
// the renderer (as its own type). A host that doesn't show the pictures flushes the device itself.

#pragma once

#include "gfx.h"

struct GfxHost {
	GfxDevice* (*make)(void* user, char* error, size_t errorSize);
	void (*drop)(void* user, GfxDevice* device);
	void (*use)(void* user, GfxDevice* device);
	void (*frame)(void* user, GfxDevice* device, void* renderer);
	void* user;
};

// A headless runner's host, for tests and benchmarks. It creates a device of its own, either on GL
// through an EGL context with no window (gfx-egl.h) or on Vulkan (with Khronos' validation layer when
// validation is set and the layer is installed), and flushes each picture. Its drop prints the number of
// GL or validation errors to stderr. The caller owns the struct and keeps it while the host is in use;
// egl belongs to the host.
struct GfxOwnHost {
	// validation turns on Khronos' layer on Vulkan, or the driver's debug output on GL.
	bool vulkan, validation;
	// The Vulkan application name, and the folder where programs and pipelines are kept (NULL for none).
	const char* application;
	const char* cacheDirectory;
	// Receives gfx's messages, with user. NULL sends them to stderr.
	void (*log)(void* user, const char* message);
	void* user;
	struct GfxEgl* egl;
};
struct GfxHost gfxOwnHost(struct GfxOwnHost* own);
