#version 450
// Reads and writes two 32-bit integers per pixel (GFX_FORMAT_RG32UI). Each pixel gets the pair at its
// place in the 2x2 texture, plus its own column and row.
layout(set = 0, binding = 0) uniform usampler2D pairs;
layout(location = 0) out uvec2 pair;

void main() {
	ivec2 at = ivec2(gl_FragCoord.xy);
	pair = texelFetch(pairs, at & 1, 0).rg + uvec2(at);
}
