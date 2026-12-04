#version 450
// Draws the picture with the Filter setting's look: Sharp (nearest), Smooth (bilinear), or Sharp Smooth.
// Sharp Smooth is MODE 2, a sharp bilinear filter. Each pixel is a sharp square that blends with its
// neighbours over one window pixel at its edges, like scaling up by a whole number and then smoothly.
layout(constant_id = 0) const uint MODE = 0;
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(location = 0) in vec2 at;
layout(location = 0) out vec4 color;

void main() {
	vec2 uv = at;
	if (MODE == 2u) {
		vec2 size = vec2(textureSize(picture, 0));
		vec2 texel = at * size;
		vec2 scale = max(1.0 / fwidth(texel), vec2(1.0));
		vec2 fromCenter = fract(texel) - 0.5;
		vec2 inside = 0.5 - 0.5 / scale;
		uv = (floor(texel) + (fromCenter - clamp(fromCenter, -inside, inside)) * scale + 0.5) / size;
	}
	color = vec4(texture(picture, uv).rgb, 1.0);
}
