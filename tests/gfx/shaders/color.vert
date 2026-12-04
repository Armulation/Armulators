#version 450
// Passes each vertex's color on, and puts the vertex at the depth given in the push constants.
layout(location = 0) in vec2 position;
layout(location = 1) in vec4 color;
layout(location = 0) out vec4 shade;
layout(push_constant) uniform Constants {
	float depth;
} constants;

void main() {
	shade = color;
	gl_Position = vec4(position, constants.depth, 1.0);
}
