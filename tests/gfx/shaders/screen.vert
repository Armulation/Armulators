#version 450
// Draws a triangle over the whole target from three vertices with no buffer, and passes on where each
// pixel is in it (0 to 1 across, row 0 at the top).
layout(location = 0) out vec2 position;

void main() {
	position = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
	gl_Position = vec4(position * 2.0 - 1.0, 0.0, 1.0);
}
