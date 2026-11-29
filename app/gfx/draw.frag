#version 450
// Draws the image tinted by the vertex color. Plain colors sample a white image.
layout(set = 0, binding = 0) uniform sampler2D image;
layout(location = 0) in vec4 shade;
layout(location = 1) in vec2 at;
layout(location = 0) out vec4 color;

void main() {
	color = texture(image, at) * shade;
}
