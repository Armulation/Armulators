#version 450
// Vertices for a depth-only pass. Like color.vert, it puts the position at the depth given in the push
// constants, but it passes nothing on for a fragment stage to read.
layout(location = 0) in vec2 position;
layout(push_constant) uniform Constants {
	float depth;
} constants;

void main() {
	gl_Position = vec4(position, constants.depth, 1.0);
}
