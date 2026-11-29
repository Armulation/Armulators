#version 450
// An effect's pass. It draws a square over the viewport from four vertices with no vertex buffer. `at`
// runs 0 to 1 across it from the top left, so a picture's row 0 is at the top. The push constants belong
// to the fragment shader.
layout(location = 0) out vec2 at;

void main() {
	vec2 corner = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
	at = corner;
	gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
}
