#version 450
// Writes where each pixel is, from gl_FragCoord, with row 0 at the top whichever way GL shows the target.
// Red is the column and green the row, 16 per pixel. Blue is how far down the triangle the pixel is
// (screen.vert's y).
layout(location = 0) in vec2 position;
layout(location = 0) out vec4 color;

void main() {
	color = vec4(floor(gl_FragCoord.xy) * 16.0 / 255.0, position.y, 1.0);
}
