/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// gfx.h's calls, each passed on to the device's backend (gfx-backend.h).

#include "gfx-backend.h"

#include <stdio.h>

#define GFX_R(ret, name, params, args) \
	ret gfx##name params {             \
		return d->backend->name args;  \
	}
#define GFX_V(name, params, args) \
	void gfx##name params {       \
		d->backend->name args;    \
	}
GFX_CALLS(GFX_R, GFX_V)
#undef GFX_R
#undef GFX_V

void gfxDestroy(GfxDevice* d) {
	if (d) {
		d->backend->Destroy(d);
	}
}

const struct GfxCaps* gfxCaps(GfxDevice* d) {
	return &d->caps;
}

const char* gfxError(GfxDevice* d) {
	return d->error;
}

static void put(GfxDevice* d, const char* message) {
	if (d->log) {
		d->log(d->user, message);
	} else {
		fprintf(stderr, "gfx: %s\n", message);
	}
}

void gfxLog(GfxDevice* d, const char* format, ...) {
	char message[512];
	va_list args;
	va_start(args, format);
	vsnprintf(message, sizeof message, format, args);
	va_end(args);
	put(d, message);
}

void gfxFail(GfxDevice* d, const char* format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(d->error, sizeof d->error, format, args);
	va_end(args);
	put(d, d->error);
}

int gfxFormatBytes(enum GfxFormat format) {
	static const int bytes[GFX_FORMATS] = {
		[GFX_FORMAT_RGBA8] = 4, [GFX_FORMAT_BGRA8] = 4, [GFX_FORMAT_RGB565] = 2, [GFX_FORMAT_R8] = 1, [GFX_FORMAT_R16UI] = 2,
		[GFX_FORMAT_R32UI] = 4, [GFX_FORMAT_RG32UI] = 8, [GFX_FORMAT_R32F] = 4, [GFX_FORMAT_RGBA16F] = 8,
	};
	return format > GFX_FORMAT_NONE && format < GFX_FORMATS ? bytes[format] : 0;
}

bool gfxFormatIsDepth(enum GfxFormat format) {
	return format == GFX_FORMAT_DEPTH || format == GFX_FORMAT_DEPTH_STENCIL;
}
