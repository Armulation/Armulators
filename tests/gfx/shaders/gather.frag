#version 450
// A texture gather (GLSL ES 3.10, GL 4.0) after screen.vert, which is 3.00. On GL the two stages link at
// the newer version, and the output and input between them are matched by name. It returns the red of the
// four texels around the middle of the 2x2 texture, whatever the position. The stage still reads the
// position, so it's declared.
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(location = 0) in vec2 position;
layout(location = 0) out vec4 color;

void main() {
	color = position.x >= 0.0 ? textureGather(picture, vec2(0.5), 0) : vec4(0.0);
}
