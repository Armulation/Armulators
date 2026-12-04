// empty.frag as SPIR-V for Vulkan 1.0, made by arqulators-spirv as the build runs.
#pragma once

#include <stdint.h>

static const uint32_t empty_frag[45] = {
	0x07230203, 0x00010000, 0x0008000b, 0x00000006, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
	0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
	0x0005000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000, 0x00030010, 0x00000004, 0x00000007,
	0x00030003, 0x00000002, 0x000001c2, 0x00040005, 0x00000004, 0x6e69616d, 0x00000000, 0x00020013,
	0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00050036, 0x00000002, 0x00000004, 0x00000000,
	0x00000003, 0x000200f8, 0x00000005, 0x000100fd, 0x00010038,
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

static const struct ArqulatorsGlsl empty_frag_glsl = {
	"#version 300 es\n"
	"precision highp float;\n"
	"precision highp int;\n"
	"\n"
	"void main()\n"
	"{\n"
	"}\n"
	"\n",
	"#version 330\n"
	"\n"
	"void main()\n"
	"{\n"
	"}\n"
	"\n",
	"",
};
