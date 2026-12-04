// Returns where to sample a picture of size pixels so that, scaled up, each pixel stays a sharp square and
// blends with its neighbours only across one screen pixel at its edges (sharp bilinear).
vec2 sharpBilinear(vec2 uv, vec2 size) {
	vec2 texel = uv * size;
	vec2 scale = max(1.0 / fwidth(texel), vec2(1.0));
	vec2 fromCenter = fract(texel) - 0.5;
	vec2 inside = 0.5 - 0.5 / scale;
	vec2 blend = (fromCenter - clamp(fromCenter, -inside, inside)) * scale + 0.5;
	return (floor(texel) + blend) / size;
}
