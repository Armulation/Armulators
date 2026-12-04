/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#ifndef ARQULATORS_SHA256_H
#define ARQULATORS_SHA256_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// SHA-256 (FIPS 180-4), for knowing a dump by the hash a game database gives it.

static inline uint32_t arqSha256Rotr(uint32_t x, int n) {
	return x >> n | x << (32 - n);
}

static inline void arqSha256Block(uint32_t h[8], const uint8_t* p) {
	static const uint32_t k[64] = {
		0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
		0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
		0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
		0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
		0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
		0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
	};
	uint32_t w[64], s[8];
	for (int i = 0; i < 16; ++i) {
		w[i] = (uint32_t) p[i * 4] << 24 | (uint32_t) p[i * 4 + 1] << 16 | (uint32_t) p[i * 4 + 2] << 8 | p[i * 4 + 3];
	}
	for (int i = 16; i < 64; ++i) {
		uint32_t s0 = arqSha256Rotr(w[i - 15], 7) ^ arqSha256Rotr(w[i - 15], 18) ^ w[i - 15] >> 3;
		uint32_t s1 = arqSha256Rotr(w[i - 2], 17) ^ arqSha256Rotr(w[i - 2], 19) ^ w[i - 2] >> 10;
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	memcpy(s, h, sizeof(s));
	for (int i = 0; i < 64; ++i) {
		uint32_t t1 = s[7] + (arqSha256Rotr(s[4], 6) ^ arqSha256Rotr(s[4], 11) ^ arqSha256Rotr(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w[i];
		uint32_t t2 = (arqSha256Rotr(s[0], 2) ^ arqSha256Rotr(s[0], 13) ^ arqSha256Rotr(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
		memmove(s + 1, s, 7 * sizeof(*s));
		s[4] += t1;
		s[0] = t1 + t2;
	}
	for (int i = 0; i < 8; ++i) {
		h[i] += s[i];
	}
}

static inline void arqSha256(const void* data, size_t size, uint8_t digest[32]) {
	uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
	const uint8_t* p = (const uint8_t*) data;
	size_t left = size;
	for (; left >= 64; p += 64, left -= 64) {
		arqSha256Block(h, p);
	}
	uint8_t last[128] = { 0 };
	memcpy(last, p, left);
	last[left] = 0x80;
	size_t const total = left < 56 ? 64 : 128;
	uint64_t const bits = (uint64_t) size * 8;
	for (int i = 0; i < 8; ++i) {
		last[total - 1 - (size_t) i] = (uint8_t) (bits >> (8 * i));
	}
	arqSha256Block(h, last);
	if (total == 128) {
		arqSha256Block(h, last + 64);
	}
	for (int i = 0; i < 8; ++i) {
		digest[i * 4] = (uint8_t) (h[i] >> 24), digest[i * 4 + 1] = (uint8_t) (h[i] >> 16), digest[i * 4 + 2] = (uint8_t) (h[i] >> 8), digest[i * 4 + 3] = (uint8_t) h[i];
	}
}

// The same as 64 lowercase hex digits and a NUL.
static inline void arqSha256Hex(const void* data, size_t size, char out[65]) {
	uint8_t digest[32];
	arqSha256(data, size, digest);
	for (int i = 0; i < 32; ++i) {
		snprintf(out + i * 2, 3, "%02x", digest[i]);
	}
}

#endif
