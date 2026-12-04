#version 450
// A point one pixel big at the pixel its first word names (x, and y in the high half) in a 64x64 target,
// carrying its second word. One marked 0xFFFF for y is put outside the target.
layout(location = 0) in uvec2 point;
layout(location = 0) flat out uint value;

void main() {
	uint x = point.x & 0xFFFFu, y = point.x >> 16;
	value = point.y;
	gl_PointSize = 1.0;
	gl_Position = y == 0xFFFFu ? vec4(-2.0, -2.0, 0.0, 1.0) : vec4((float(x) + 0.5) / 32.0 - 1.0, (float(y) + 0.5) / 32.0 - 1.0, 0.0, 1.0);
}
