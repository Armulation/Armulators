/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// gfx on GL (gfx/gl). The device runs on a GL context that the caller created and keeps current while it
// calls gfx (SDL's, EGL's or a libretro frontend's), GLES 3.0 or desktop GL 3.3 core and up. Storage
// buffers, storage textures and compute need GLES 3.1 or GL 4.3. Programs use the GLSL that
// armulators_spirv generates alongside each shader's SPIR-V (GFX_CODE).
//
// gfx textures keep Vulkan's row order on GL too: row 0 is a picture's first row, at the top of what's
// drawn. GL shows a framebuffer's row 0 at the bottom, so the window is drawn into a gfx texture
// (gfxGlScreen) and flipped the right way up as it goes to the context's framebuffer (gfxGlPresent).

#pragma once

#include "gfx.h"

struct GfxGlOptions {
	// Looks up the context's functions: SDL_GL_GetProcAddress, eglGetProcAddress or a libretro
	// frontend's get_proc_address.
	void* (*getProcAddress)(const char* name);
	// Receives messages, with user: errors, plus the driver's debug output (KHR_debug) when debug is set.
	// NULL sends them to stderr.
	void (*log)(void* user, const char* message);
	void* user;
	bool debug;
};

GfxDevice* gfxGlCreate(const struct GfxGlOptions* options, char* error, size_t errorSize);

// Returns this frame's window to draw into, width by height. It's a target of the device's own (RGBA8),
// made again when the size changes. gfxGlPresent draws it upside down into framebuffer (0 for the
// window's, or a libretro frontend's current one), the way GL lays out a framebuffer, and flushes. Then
// the caller swaps.
GfxTexture* gfxGlScreen(GfxDevice* device, int width, int height);
void gfxGlPresent(GfxDevice* device, unsigned framebuffer);

// Returns the context's version (3.1 is 31) and sets es for GLES rather than desktop GL.
int gfxGlVersion(GfxDevice* device, bool* es);
// The number of driver debug messages so far that were errors. Tests fail on any.
int gfxGlErrors(GfxDevice* device);
