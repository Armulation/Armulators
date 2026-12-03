#version 450
// Writes each point's value. With FETCH it moves the pixel's value up four bits and puts its own below,
// so the pixel ends up showing every point that reached it, in order.
#ifdef FETCH
layout(input_attachment_index = 0, set = 0, binding = 0) uniform usubpassInput target;
#endif
layout(location = 0) flat in uint value;
layout(location = 0) out uint o;

void main() {
#ifdef FETCH
	o = (subpassLoad(target).r << 4) | value;
#else
	o = value;
#endif
}
