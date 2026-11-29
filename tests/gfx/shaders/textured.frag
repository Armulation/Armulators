#version 450
// Draws the texture at binding 0 tinted by the uniform at binding 1. With MODE 1 it draws magenta instead.
layout(constant_id = 0) const uint MODE = 0;
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(set = 0, binding = 1) uniform Tint {
	vec4 tint;
};
layout(location = 0) in vec2 position;
layout(location = 0) out vec4 color;

void main() {
	color = MODE == 1u ? vec4(1.0, 0.0, 1.0, 1.0) : texture(picture, position) * tint;
}
