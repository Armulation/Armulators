/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// Turns a shader's SPIR-V into GLSL for gfx's GL backend with SPIRV-Cross (deps/SPIRV-Cross). The output
// is GLSL ES 3.00 and desktop 3.30 core, or 3.10 and 4.30 for a shader that needs storage buffers,
// images or compute.
//
// GL only reads binding numbers in the source from GLSL ES 3.10 and 4.20 on, so the SPIR-V's set 0
// bindings get names instead, and the backend binds by name. A sampler at binding N is gfx_tN, a uniform
// block is gfx_uN, and the push constants are the block gfx_push. Storage buffers and images keep their
// binding in the source, since the versions that have them support it. Between stages, GLSL ES 3.00
// matches by name what Vulkan matches by location, so each one is named gfx_io plus its location.
// Clip-space depth runs from -1 to 1 as GL has it, and rows are ordered as on Vulkan, with row 0 the
// picture's first. A framebuffer GL shows bottom row first (the window's, or a libretro frontend's) is
// drawn into upside down, so the picture comes out the right way up. The backend sets the uniform
// gfx_flip for each pass to (0, 1) for a target of gfx's own and to (height, -1) for one shown bottom
// row first. A vertex shader's y is multiplied by gfx_flip.y. A fragment shader that reads gl_FragCoord
// reads gfx_FragCoord instead, whose y counts from the picture's first row either way. A subpassInput
// (gfx's GFX_BIND_TARGET) reads the color output at its input_attachment_index's location through
// EXT_shader_framebuffer_fetch, which the source then needs.
//
// layout lists what the backend binds, separated by ';': tN, uN, sN and iN (a texture, uniform block,
// storage buffer or storage image at binding N), p (push constants), and cN followed by u, i, b or f (a
// specialization constant's id and type: uint, int, bool or float), which the backend #defines as
// SPIRV_CROSS_CONSTANT_ID_N.

#include "spirv_glsl.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

using namespace spirv_cross;

namespace {

char* copy(const std::string& s) {
	char* c = static_cast<char*>(std::malloc(s.size() + 1));
	if (c) {
		std::memcpy(c, s.c_str(), s.size() + 1);
	}
	return c;
}

// Replaces every from in source with to.
void replaceAll(std::string& source, const std::string& from, const std::string& to) {
	for (size_t at = source.find(from); at != std::string::npos; at = source.find(from, at + to.size())) {
		source.replace(at, from.size(), to);
	}
}

// Inserts declarations after the source's leading lines that start with '#' (its version and extensions).
void declare(std::string& source, const std::string& declarations) {
	size_t at = 0;
	while (at < source.size() && source[at] == '#') {
		size_t const end = source.find('\n', at);
		at = end == std::string::npos ? source.size() : end + 1;
	}
	source.insert(at, declarations);
}

// Applies gfx_flip for a framebuffer GL shows bottom row first. In a vertex shader it turns y over where
// SPIRV-Cross's flip_vert_y wrote it, and in a fragment shader it makes gl_FragCoord's y count from the
// picture's first row. gfx_flip is highp in both stages because a uniform both use must be declared the
// same way in each.
void flip(std::string& source, spv::ExecutionModel stage) {
	if (stage == spv::ExecutionModelVertex) {
		replaceAll(source, "gl_Position.y = -gl_Position.y;", "gl_Position.y *= gfx_flip.y;");
		declare(source, "uniform highp vec2 gfx_flip;\n");
	} else if (stage == spv::ExecutionModelFragment && source.find("gl_FragCoord") != std::string::npos) {
		replaceAll(source, "gl_FragCoord", "gfx_FragCoord");
		std::string const main = "void main()\n{\n";
		size_t const at = source.find(main);
		if (at == std::string::npos) {
			throw std::runtime_error("no main() to set gfx_FragCoord in");
		}
		source.insert(at + main.size(), "    gfx_FragCoord = vec4(gl_FragCoord.x, gfx_flip.x + gfx_flip.y * gl_FragCoord.y, gl_FragCoord.zw);\n");
		declare(source, "uniform highp vec2 gfx_flip;\nhighp vec4 gfx_FragCoord;\n");
	}
}

// Returns the source for one dialect, and fills in layout when it's given.
std::string translate(const uint32_t* words, size_t count, bool es, bool newer, std::string* layout) {
	CompilerGLSL glsl(words, count);
	ShaderResources const resources = glsl.get_shader_resources();
	spv::ExecutionModel const stage = glsl.get_execution_model();
	std::string items;
	auto add = [&items](const std::string& item) {
		items += (items.empty() ? "" : ";") + item;
	};
	for (const Resource& r : resources.sampled_images) {
		uint32_t const binding = glsl.get_decoration(r.id, spv::DecorationBinding);
		glsl.set_name(r.id, "gfx_t" + std::to_string(binding));
		glsl.unset_decoration(r.id, spv::DecorationBinding);
		add("t" + std::to_string(binding));
	}
	for (const Resource& r : resources.uniform_buffers) {
		uint32_t const binding = glsl.get_decoration(r.id, spv::DecorationBinding);
		glsl.set_name(r.base_type_id, "gfx_u" + std::to_string(binding));
		glsl.unset_decoration(r.id, spv::DecorationBinding);
		add("u" + std::to_string(binding));
	}
	for (const Resource& r : resources.storage_buffers) {
		add("s" + std::to_string(glsl.get_decoration(r.id, spv::DecorationBinding)));
	}
	for (const Resource& r : resources.storage_images) {
		add("i" + std::to_string(glsl.get_decoration(r.id, spv::DecorationBinding)));
	}
	for (const Resource& r : resources.push_constant_buffers) {
		glsl.set_name(r.base_type_id, "gfx_push");
		add("p");
	}
	// A subpass input isn't bound to anything: the output is read where the fragment is. SPIRV-Cross finds
	// the color output by its location, and takes a built-in output with no location, such as gl_FragDepth,
	// for location 0. It would then read the fragment's depth as the target's color, and declare it as an
	// output of its own, which a strict compiler such as Mali's rejects. Giving the built-ins a location no
	// output has keeps them out of it, and they aren't declared.
	for (const BuiltInResource& r : resources.builtin_outputs) {
		if (!resources.subpass_inputs.empty()) {
			glsl.set_decoration(r.resource.id, spv::DecorationLocation, 0x7FFFFFFF);
		}
	}
	for (const Resource& r : resources.subpass_inputs) {
		uint32_t const index = glsl.get_decoration(r.id, spv::DecorationInputAttachmentIndex);
		glsl.remap_ext_framebuffer_fetch(index, index, true);
	}
	for (const SpecializationConstant& c : glsl.get_specialization_constants()) {
		SPIRType const& type = glsl.get_type(glsl.get_constant(c.id).constant_type);
		char const kind = type.basetype == SPIRType::Boolean ? 'b' : type.basetype == SPIRType::Int ? 'i' : type.basetype == SPIRType::Float ? 'f' : 'u';
		add("c" + std::to_string(c.constant_id) + kind);
	}
	// Stage inputs and outputs also lose their location, at either version. A program's stages are compiled
	// at the newer of their two versions, and a 3.00 stage's outputs, which have no location, wouldn't
	// match a 3.10 stage's inputs that do.
	if (stage == spv::ExecutionModelVertex) {
		for (const Resource& r : resources.stage_outputs) {
			glsl.set_name(r.id, "gfx_io" + std::to_string(glsl.get_decoration(r.id, spv::DecorationLocation)));
			glsl.unset_decoration(r.id, spv::DecorationLocation);
		}
	} else if (stage == spv::ExecutionModelFragment) {
		for (const Resource& r : resources.stage_inputs) {
			glsl.set_name(r.id, "gfx_io" + std::to_string(glsl.get_decoration(r.id, spv::DecorationLocation)));
			glsl.unset_decoration(r.id, spv::DecorationLocation);
		}
	}
	CompilerGLSL::Options options;
	options.es = es;
	options.version = es ? (newer ? 310 : 300) : (newer ? 430 : 330);
	options.enable_420pack_extension = false;
	options.emit_push_constant_as_uniform_buffer = true;
	options.vertex.fixup_clipspace = true;
	// flip() makes this use gfx_flip.
	options.vertex.flip_vert_y = true;
	options.fragment.default_float_precision = CompilerGLSL::Options::Highp;
	options.fragment.default_int_precision = CompilerGLSL::Options::Highp;
	glsl.set_common_options(options);
	std::string source = glsl.compile();
	flip(source, stage);
	if (layout) {
		*layout = items;
	}
	return source;
}

// Whether the shader needs GLSL ES 3.10 and GL 4.30, for storage buffers, images or compute.
bool needsNewer(const uint32_t* words, size_t count) {
	CompilerGLSL glsl(words, count);
	ShaderResources const resources = glsl.get_shader_resources();
	return !resources.storage_buffers.empty() || !resources.storage_images.empty() || glsl.get_execution_model() == spv::ExecutionModelGLCompute;
}

} // namespace

extern "C" int spirvToGlsl(const uint32_t* words, size_t count, char** es, char** desktop, char** layout, char* error, size_t errorSize) {
	*es = *desktop = *layout = nullptr;
	// Use the older versions unless the shader needs the newer ones, or the older ones fail on it because it
	// uses a feature they lack.
	std::string why;
	int first = 0;
	try {
		first = needsNewer(words, count);
	} catch (const std::exception& e) {
		std::snprintf(error, errorSize, "%s", e.what());
		return 0;
	}
	for (int newer = first; newer < 2; ++newer) {
		try {
			std::string items;
			std::string const esSource = translate(words, count, true, newer, &items);
			std::string const desktopSource = translate(words, count, false, newer, nullptr);
			*es = copy(esSource);
			*desktop = copy(desktopSource);
			*layout = copy(items);
			if (!*es || !*desktop || !*layout) {
				std::free(*es);
				std::free(*desktop);
				std::free(*layout);
				*es = *desktop = *layout = nullptr;
				std::snprintf(error, errorSize, "out of memory");
				return 0;
			}
			return 1;
		} catch (const std::exception& e) {
			why = e.what();
		}
	}
	std::snprintf(error, errorSize, "%s", why.c_str());
	return 0;
}
