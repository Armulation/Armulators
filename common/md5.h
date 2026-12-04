/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#ifndef ARQULATORS_MD5_H
#define ARQULATORS_MD5_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// MD5 (RFC 1321), for looking games up in tables keyed by it: all at once (arqMd5), or in pieces
// (arqMd5Start, arqMd5Update as many times as needed, arqMd5Finish).

struct ArqMd5 {
	uint32_t s[4];
	uint64_t length;
	uint8_t buffer[64];
};

static inline uint32_t arqMd5Rotl(uint32_t x, int n) {
	return x << n | x >> (32 - n);
}

static inline void arqMd5Block(uint32_t s[4], const uint8_t* p) {
	static const uint32_t k[64] = {
		0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
		0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
		0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
		0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
		0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
		0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
		0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
		0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
	};
	static const int shifts[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };
	uint32_t w[16];
	for (int i = 0; i < 16; i++) {
		w[i] = p[i * 4] | (uint32_t) p[i * 4 + 1] << 8 | (uint32_t) p[i * 4 + 2] << 16 | (uint32_t) p[i * 4 + 3] << 24;
	}
	uint32_t a = s[0], b = s[1], c = s[2], d = s[3];
	for (int i = 0; i < 64; i++) {
		uint32_t f;
		int g;
		if (i < 16) {
			f = (b & c) | (~b & d);
			g = i;
		} else if (i < 32) {
			f = (d & b) | (~d & c);
			g = (5 * i + 1) & 15;
		} else if (i < 48) {
			f = b ^ c ^ d;
			g = (3 * i + 5) & 15;
		} else {
			f = c ^ (b | ~d);
			g = (7 * i) & 15;
		}
		uint32_t t = d;
		d = c;
		c = b;
		b += arqMd5Rotl(a + f + k[i] + w[g], shifts[(i >> 4) * 4 + (i & 3)]);
		a = t;
	}
	s[0] += a;
	s[1] += b;
	s[2] += c;
	s[3] += d;
}

static inline void arqMd5Start(struct ArqMd5* m) {
	m->s[0] = 0x67452301;
	m->s[1] = 0xefcdab89;
	m->s[2] = 0x98badcfe;
	m->s[3] = 0x10325476;
	m->length = 0;
}

static inline void arqMd5Update(struct ArqMd5* m, const void* data, size_t size) {
	const uint8_t* p = (const uint8_t*) data;
	while (size) {
		size_t at = (size_t) (m->length & 63), take = size < 64 - at ? size : 64 - at;
		memcpy(m->buffer + at, p, take);
		m->length += take;
		p += take;
		size -= take;
		if (!(m->length & 63)) {
			arqMd5Block(m->s, m->buffer);
		}
	}
}

// The digest of what was given so far (m is left as it was).
static inline void arqMd5Finish(const struct ArqMd5* m, uint8_t digest[16]) {
	struct ArqMd5 last = *m;
	uint64_t const bits = m->length * 8;
	static const uint8_t pad[64] = { 0x80 };
	arqMd5Update(&last, pad, (size_t) (((last.length & 63) < 56 ? 56 : 120) - (last.length & 63)));
	uint8_t length[8];
	for (int i = 0; i < 8; i++) {
		length[i] = (uint8_t) (bits >> (i * 8));
	}
	arqMd5Update(&last, length, 8);
	for (int i = 0; i < 16; i++) {
		digest[i] = (uint8_t) (last.s[i / 4] >> (i % 4 * 8));
	}
}

static inline void arqMd5(const void* data, size_t size, uint8_t digest[16]) {
	struct ArqMd5 m;
	arqMd5Start(&m);
	arqMd5Update(&m, data, size);
	arqMd5Finish(&m, digest);
}

#endif
