#version 450
// Doesn't compile, for the test that arqulators-spirv reports where. Line 6 uses a name that isn't declared.
layout(location = 0) out vec4 color;

void main() {
	color = undeclared;
}
