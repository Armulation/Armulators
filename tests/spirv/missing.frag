#version 450
#extension GL_GOOGLE_include_directive : require
#include "nowhere.glsl"
// Doesn't compile, for the test that armulators-spirv reports which include it couldn't find.
layout(location = 0) out vec4 color;

void main() {
	color = vec4(1.0);
}
