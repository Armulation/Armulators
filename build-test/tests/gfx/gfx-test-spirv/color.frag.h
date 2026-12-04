// color.frag as SPIR-V for Vulkan 1.0, made by arqulators-spirv as the build runs.
#pragma once

#include <stdint.h>

static const uint32_t color_frag[93] = {
	0x07230203, 0x00010000, 0x0008000b, 0x0000000d, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
	0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
	0x0007000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000b, 0x00030010,
	0x00000004, 0x00000007, 0x00030003, 0x00000002, 0x000001c2, 0x00040005, 0x00000004, 0x6e69616d,
	0x00000000, 0x00040005, 0x00000009, 0x6f6c6f63, 0x00000072, 0x00040005, 0x0000000b, 0x64616873,
	0x00000065, 0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00040047, 0x0000000b, 0x0000001e,
	0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006,
	0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040020, 0x00000008, 0x00000003,
	0x00000007, 0x0004003b, 0x00000008, 0x00000009, 0x00000003, 0x00040020, 0x0000000a, 0x00000001,
	0x00000007, 0x0004003b, 0x0000000a, 0x0000000b, 0x00000001, 0x00050036, 0x00000002, 0x00000004,
	0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x00000007, 0x0000000c, 0x0000000b,
	0x0003003e, 0x00000009, 0x0000000c, 0x000100fd, 0x00010038,
};

#include <stddef.h>

#ifndef ARQULATORS_GLSL_DEFINED
#define ARQULATORS_GLSL_DEFINED
// A shader's GLSL for GL (gfx's GL backend), made from its SPIR-V by SPIRV-Cross: GLSL ES, desktop GLSL,
// and what of its layout GL binds by name (tools/spirv/glsl.cpp has how); no sources, and why in
// layout, for a shader that can't be GLSL.
struct ArqulatorsGlsl {
	const char* es;
	const char* desktop;
	const char* layout;
};
#endif

static const struct ArqulatorsGlsl color_frag_glsl = {
	"#version 300 es\n"
	"precision highp float;\n"
	"precision highp int;\n"
	"\n"
	"layout(location = 0) out vec4 color;\n"
	"in vec4 gfx_io0;\n"
	"\n"
	"void main()\n"
	"{\n"
	"    color = gfx_io0;\n"
	"}\n"
	"\n",
	"#version 330\n"
	"\n"
	"layout(location = 0) out vec4 color;\n"
	"in vec4 gfx_io0;\n"
	"\n"
	"void main()\n"
	"{\n"
	"    color = gfx_io0;\n"
	"}\n"
	"\n",
	"",
};
