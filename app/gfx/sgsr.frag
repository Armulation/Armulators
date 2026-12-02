#version 450
#ifdef HALF
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#endif
// Copyright (c) 2025, Qualcomm Innovation Center, Inc. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause (LICENSES/BSD-3-Clause-SGSR.txt)
// Adapted from Snapdragon Game Super Resolution 1 (github.com/SnapdragonGameStudios/snapdragon-gsr,
// sgsr/v1/include/glsl/sgsr1_shader_mobile.frag). This is its RGBA mode with the suggested threshold and
// sharpness, turned into a Vulkan GLSL shader for gfx. It takes the picture's size from the texture and
// has no uniforms.
//
// SGSR scales the picture up and sharpens its edges in one pass. It starts from a bilinear sample. Where
// green changes across the surrounding 2x2 texels, a 12-tap Lanczos-like filter on green gives the edge's
// value, weighting each texel by distance and by how far it is from the mean. That value is clamped to
// the range of the nearest four texels, and the difference (at most 23/255) is added to all three
// channels. It needs texture gathers (GLSL ES 3.10, GL 4.0), so it gets a program of its own.
//
// It is built a second time with HALF (half_sgsr.frag.h, for Vulkan when the GPU has 16-bit arithmetic).
// That version keeps colours and weights in fp16, which is what SGSR's mediump intends (Turnip leaves
// mediump at 32 bits), and keeps coordinates in fp32. It needs half the registers and fits twice the
// threads in a wave, so it runs much faster on Turnip. A small share of pixels come out 1/255 off, and
// a few more differ where the edge test goes the other way.
#ifdef HALF
#define H float16_t
#define H2 f16vec2
#define H3 f16vec3
#define H4 f16vec4
#else
#define H float
#define H2 vec2
#define H3 vec3
#define H4 vec4
#endif
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 color;

const H EDGE_THRESHOLD = H(8.0 / 255.0);
const H EDGE_SHARPNESS = H(2.0);

H fastLanczos2(H x) {
	H wA = x - H(4.0);
	H wB = x * wA - wA;
	wA *= wA;
	return wB * wA;
}

H2 weightY(H dx, H dy, H c, H std) {
	H x = (dx * dx + dy * dy) * H(0.55) + clamp(abs(c) * std, H(0.0), H(1.0));
	H w = fastLanczos2(x);
	return H2(w, w * c);
}

void main() {
	vec2 size = vec2(textureSize(picture, 0)), texel = 1.0 / size;
	H4 c = H4(H3(textureLod(picture, at, 0.0).rgb), H(0.0));
	vec2 imgCoord = at * size + vec2(-0.5, 0.5);
	vec2 imgCoordPixel = floor(imgCoord);
	vec2 coord = imgCoordPixel * texel;
	H2 pl = H2(imgCoord - imgCoordPixel);
	H4 left = H4(textureGather(picture, coord, 1));
	H edgeVote = abs(left.z - left.y) + abs(c.g - left.y) + abs(c.g - left.z);
	if (edgeVote > EDGE_THRESHOLD) {
		coord.x += texel.x;
		H4 right = H4(textureGather(picture, coord + vec2(texel.x, 0.0), 1));
		H4 upDown;
		upDown.xy = H2(textureGather(picture, coord + vec2(0.0, -texel.y), 1).wz);
		upDown.zw = H2(textureGather(picture, coord + vec2(0.0, texel.y), 1).yx);

		H mean = (left.y + left.z + right.x + right.w) * H(0.25);
		left -= H4(mean);
		right -= H4(mean);
		upDown -= H4(mean);
		c.w = c.g - mean;

		H sum = abs(left.x) + abs(left.y) + abs(left.z) + abs(left.w) + abs(right.x) + abs(right.y) + abs(right.z) + abs(right.w) +
		            abs(upDown.x) + abs(upDown.y) + abs(upDown.z) + abs(upDown.w);
		H std = H(2.181818) / sum;

		const H one = H(1.0), two = H(2.0);
		H2 aWY = weightY(pl.x, pl.y + one, upDown.x, std);
		aWY += weightY(pl.x - one, pl.y + one, upDown.y, std);
		aWY += weightY(pl.x - one, pl.y - two, upDown.z, std);
		aWY += weightY(pl.x, pl.y - two, upDown.w, std);
		aWY += weightY(pl.x + one, pl.y - one, left.x, std);
		aWY += weightY(pl.x, pl.y - one, left.y, std);
		aWY += weightY(pl.x, pl.y, left.z, std);
		aWY += weightY(pl.x + one, pl.y, left.w, std);
		aWY += weightY(pl.x - one, pl.y - one, right.x, std);
		aWY += weightY(pl.x - two, pl.y - one, right.y, std);
		aWY += weightY(pl.x - two, pl.y, right.z, std);
		aWY += weightY(pl.x - one, pl.y, right.w, std);

		H finalY = aWY.y / aWY.x;
		H maxY = max(max(left.y, left.z), max(right.x, right.w));
		H minY = min(min(left.y, left.z), min(right.x, right.w));
		finalY = clamp(EDGE_SHARPNESS * finalY, minY, maxY);
		// Limiting the change smooths high-contrast input.
		H deltaY = clamp(finalY - c.w, H(-23.0 / 255.0), H(23.0 / 255.0));
		c.rgb = clamp(c.rgb + H3(deltaY), H(0.0), H(1.0));
	}
	color = vec4(vec3(c.rgb), 1.0);
}
