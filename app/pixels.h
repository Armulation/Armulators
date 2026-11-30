/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

// GPU downloads have byte-ordered RGBA/BGRA pixels. Read each packed pixel once;
// separate byte loads are especially costly on mapped GPU memory on handhelds.
static inline void gpuPixelsToXrgb(uint32_t* out, const uint32_t* in, size_t count, bool bgra) {
	size_t x = 0;
#if defined(__ARM_NEON)
	for (; x + 4 <= count; x += 4) {
		uint32x4_t pixel = vld1q_u32(in + x);
#if SDL_BYTEORDER == SDL_BIG_ENDIAN
		pixel = vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(pixel)));
#endif
		if (!bgra) {
			pixel = vorrq_u32(vandq_u32(pixel, vdupq_n_u32(0xFF00)),
				vorrq_u32(vandq_u32(vshlq_n_u32(pixel, 16), vdupq_n_u32(0xFF0000)),
					vandq_u32(vshrq_n_u32(pixel, 16), vdupq_n_u32(0xFF))));
		}
		vst1q_u32(out + x, vorrq_u32(pixel, vdupq_n_u32(0xFF000000u)));
	}
#endif
	for (; x < count; x++) {
		uint32_t pixel = SDL_SwapLE32(in[x]);
		out[x] = 0xFF000000u | (bgra ? pixel & 0xFFFFFFu :
			((pixel & 0xFFu) << 16) | (pixel & 0xFF00u) | ((pixel >> 16) & 0xFFu));
	}
}
