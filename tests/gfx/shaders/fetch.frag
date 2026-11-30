#version 450
// Adds the shade to the pixel being drawn over and keeps its alpha, so each primitive adds to what
// the earlier ones left (framebuffer fetch).
layout(input_attachment_index = 0, set = 0, binding = 0) uniform subpassInput target;
layout(location = 0) in vec4 shade;
layout(location = 0) out vec4 color;

void main() {
	vec4 under = subpassLoad(target);
	color = vec4(under.rgb + shade.rgb, under.a);
}
