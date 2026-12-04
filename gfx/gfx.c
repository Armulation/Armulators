/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// gfx.h's calls, each passed on to the device's backend (gfx-backend.h).

#include "gfx-backend.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

// Each call's index and name, for gfxCallTimes.
#define GFX_R(ret, name, params, args) CALL_##name,
#define GFX_V(name, params, args) CALL_##name,
enum { GFX_CALLS(GFX_R, GFX_V) CALLS };
#undef GFX_R
#undef GFX_V
#define GFX_R(ret, name, params, args) #name,
#define GFX_V(name, params, args) #name,
static const char* const callNames[CALLS] = { GFX_CALLS(GFX_R, GFX_V) };
#undef GFX_R
#undef GFX_V

struct GfxCallTimes {
	uint64_t count[CALLS], ns[CALLS];
};

static uint64_t now(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t) t.tv_sec * 1000000000u + (uint64_t) t.tv_nsec;
}

// Each call goes to the backend, and is timed while gfxCallTimes is on.
#define GFX_R(ret, name, params, args)                                              \
	ret gfx##name params {                                                          \
		if (!d->callTimes) {                                                        \
			return d->backend->name args;                                           \
		}                                                                           \
		uint64_t const t0 = now();                                                  \
		ret r = d->backend->name args;                                              \
		d->callTimes->ns[CALL_##name] += now() - t0, ++d->callTimes->count[CALL_##name]; \
		return r;                                                                   \
	}
#define GFX_V(name, params, args)                                                   \
	void gfx##name params {                                                         \
		if (!d->callTimes) {                                                        \
			d->backend->name args;                                                  \
			return;                                                                 \
		}                                                                           \
		uint64_t const t0 = now();                                                  \
		d->backend->name args;                                                      \
		d->callTimes->ns[CALL_##name] += now() - t0, ++d->callTimes->count[CALL_##name]; \
	}
GFX_CALLS(GFX_R, GFX_V)
#undef GFX_R
#undef GFX_V

void gfxCallTimes(GfxDevice* d, bool on) {
	if (on && !d->callTimes) {
		d->callTimes = calloc(1, sizeof *d->callTimes);
	} else if (!on) {
		free(d->callTimes);
		d->callTimes = NULL;
	}
}

void gfxCallReport(GfxDevice* d) {
	struct GfxCallTimes const* t = d->callTimes;
	if (!t) {
		return;
	}
	uint64_t total = 0;
	int order[CALLS];
	for (int i = 0; i < CALLS; ++i) {
		total += t->ns[i];
		order[i] = i;
	}
	// Sort by time, most first.
	for (int i = 1; i < CALLS; ++i) {
		for (int j = i; j > 0 && t->ns[order[j]] > t->ns[order[j - 1]]; --j) {
			int const k = order[j];
			order[j] = order[j - 1], order[j - 1] = k;
		}
	}
	gfxLog(d, "calls: %.1f ms in all", (double) total / 1e6);
	for (int i = 0; i < CALLS && i < 16 && t->ns[order[i]]; ++i) {
		int const c = order[i];
		gfxLog(d, "  %-16s %9llu calls %9.1f ms %7.2f us a call", callNames[c], (unsigned long long) t->count[c], (double) t->ns[c] / 1e6,
		       (double) t->ns[c] / 1e3 / (double) t->count[c]);
	}
}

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
