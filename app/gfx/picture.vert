#version 450
// Draws the picture's rectangle (in clip space) showing the uv part of its image, from four vertices
// with no vertex buffer.
layout(location = 0) out vec2 at;
layout(push_constant) uniform Constants {
	vec4 rect, uv;
} constants;

void main() {
	vec2 corner = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
	at = mix(constants.uv.xy, constants.uv.zw, corner);
	gl_Position = vec4(mix(constants.rect.xy, constants.rect.zw, corner), 0.0, 1.0);
}
