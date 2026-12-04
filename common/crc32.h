/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#ifndef ARQULATORS_CRC32_H
#define ARQULATORS_CRC32_H

#include <stddef.h>
#include <stdint.h>

// The CRC-32 that zip, PNG and the game databases use (polynomial 0xEDB88320, reflected, starting and
// ending inverted), a bit at a time: for headers and small tables, not for whole discs.
static inline uint32_t arqCrc32(const void* data, size_t size) {
	const uint8_t* p = (const uint8_t*) data;
	uint32_t crc = ~0u;
	for (size_t i = 0; i < size; ++i) {
		crc ^= p[i];
		for (int bit = 0; bit < 8; ++bit) {
			crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
		}
	}
	return ~crc;
}

#endif
