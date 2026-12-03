/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// An EGL context for gfx's GL backend (gfx-gl.h). EGL is loaded at run time with dlopen, so nothing
// links against libEGL, and a machine without it simply has no context. There are two kinds. One is a
// context of its own with no window, for a headless runner; it tries Mesa's surfaceless platform first,
// then the default display. The other shares objects with the EGL context current on the thread (a
// libretro frontend's), for a renderer that draws on a thread of its own. Taken from armPSX's and
// armN64's gles.c.

#pragma once

#include "gfx-gl.h"

#include <stdbool.h>
#include <stddef.h>

struct GfxEgl;

// Creates a context of its own, GLES 3.0 or later, and leaves it current on this thread. With debug it
// asks for a debug context where EGL can make one, for the driver's debug output (GfxGlOptions.debug),
// because some drivers report more in one. Returns NULL with the reason in error if there's no context.
struct GfxEgl* gfxEglCreate(bool debug, char* error, size_t errorSize);
// With an EGL context current on this thread (the frontend's), creates a context on the same display
// and API (GLES 3.0, or GL 3.3 core) that shares its objects. The new context isn't current anywhere
// yet. Its GL functions come from getProc (the frontend's). Returns NULL with the reason in error if the
// current context isn't EGL's or EGL won't share it.
struct GfxEgl* gfxEglCreateShared(void* (*getProc)(const char* name), char* error, size_t errorSize);
// Makes the context current on this thread, if it isn't already.
void gfxEglUse(struct GfxEgl*);
// Leaves no context current on this thread, so the context can be made current on another.
void gfxEglRelease(struct GfxEgl*);
// If the context is current on this thread, it's released first.
void gfxEglDestroy(struct GfxEgl*);
void* gfxEglProc(struct GfxEgl*, const char* name);
// Creates gfx's GL device on the context, making it current here first. options are as for gfxGlCreate,
// except that the context's own functions are used and getProcAddress is ignored.
GfxDevice* gfxEglDevice(struct GfxEgl*, const struct GfxGlOptions* options, char* error, size_t errorSize);
