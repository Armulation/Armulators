#version 450
// The menus' vertices come in the window's pixels, and scale and offset turn them into clip space.
layout(location = 0) in vec2 position;
layout(location = 1) in vec4 color;
layout(location = 2) in vec2 uv;
layout(location = 0) out vec4 shade;
layout(location = 1) out vec2 at;
layout(push_constant) uniform Constants {
	vec2 scale, offset;
} constants;

void main() {
	shade = color;
	at = uv;
	gl_Position = vec4(position * constants.scale + constants.offset, 0.0, 1.0);
}
