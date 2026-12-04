#version 450
#extension GL_GOOGLE_include_directive : require
// Draws the picture sharp or smooth, as chosen when the pipeline is made (constant 0).
#include "common.glsl"

layout(constant_id = 0) const bool SHARP = false;
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(location = 0) in vec2 position;
layout(location = 0) out vec4 color;

void main() {
	vec2 size = vec2(textureSize(picture, 0));
	color = texture(picture, SHARP ? sharpBilinear(position, size) : position);
}
