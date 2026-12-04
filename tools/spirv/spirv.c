/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// arqulators-spirv, run by the build (cmake/spirv.cmake). It compiles a Vulkan GLSL shader to SPIR-V with
// glslang and writes it as a C header for a renderer to build in, along with the SPIR-V turned into GLSL
// for GL (glsl.cpp).
//
//   arqulators-spirv [-D name[=value]]... [-I folder]... [--vulkan 1.0|1.1|1.2|1.3] shader header array
//
// The shader's extension gives its stage: .vert, .frag, .comp, .geom, .tesc or .tese. The header holds
// static const uint32_t array[], the SPIR-V for the lowest Vulkan version given (1.0 and SPIR-V 1.0
// unless --vulkan says otherwise), and static const struct ArqulatorsGlsl array_glsl with the GLSL for
// GL: GLSL ES and desktop sources, and the layout GL binds by name (glsl.cpp). When the shader can't be
// GLSL because it uses a Vulkan-only feature, there are no sources, the layout says why, and the build
// still goes on. #include needs GL_GOOGLE_include_directive. "name" is looked for next to the file
// including it and then in the -I folders, and <name> only in the -I folders. Errors give the file and
// line the way a C compiler does (shader:12: error: ...), and leave no header.

#include <glslang/Include/glslang_c_interface.h>
#include <glslang/Public/resource_limits_c.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FOLDERS_MAX = 16, PATH_SIZE = 4096 };

// Defined in glsl.cpp.
int spirvToGlsl(const uint32_t* words, size_t count, char** es, char** desktop, char** layout, char* error, size_t errorSize);

// Writes text as a C string, one literal per line, or NULL for NULL.
static void writeString(FILE* out, const char* text) {
	if (!text) {
		fputs("NULL", out);
		return;
	}
	fputc('"', out);
	for (const char* c = text; *c; c++) {
		if (*c == '\n') {
			fputs(c[1] ? "\\n\"\n\t\"" : "\\n", out);
		} else if (*c == '"' || *c == '\\') {
			fprintf(out, "\\%c", *c);
		} else if (*c == '\t') {
			fputs("\\t", out);
		} else {
			fputc(*c, out);
		}
	}
	fputc('"', out);
}

static const char* shaderPath;
static const char* folders[FOLDERS_MAX];
static int folderCount;

static const struct {
	const char* extension;
	glslang_stage_t stage;
} stages[] = {
	{ ".vert", GLSLANG_STAGE_VERTEX },
	{ ".frag", GLSLANG_STAGE_FRAGMENT },
	{ ".comp", GLSLANG_STAGE_COMPUTE },
	{ ".geom", GLSLANG_STAGE_GEOMETRY },
	{ ".tesc", GLSLANG_STAGE_TESSCONTROL },
	{ ".tese", GLSLANG_STAGE_TESSEVALUATION },
};

static const struct {
	const char* name;
	glslang_target_client_version_t client;
	glslang_target_language_version_t spirv;
} vulkans[] = {
	{ "1.0", GLSLANG_TARGET_VULKAN_1_0, GLSLANG_TARGET_SPV_1_0 },
	{ "1.1", GLSLANG_TARGET_VULKAN_1_1, GLSLANG_TARGET_SPV_1_3 },
	{ "1.2", GLSLANG_TARGET_VULKAN_1_2, GLSLANG_TARGET_SPV_1_5 },
	{ "1.3", GLSLANG_TARGET_VULKAN_1_3, GLSLANG_TARGET_SPV_1_6 },
};

static int usage(void) {
	fprintf(stderr, "usage: arqulators-spirv [-D name[=value]]... [-I folder]... [--vulkan 1.0|1.1|1.2|1.3] "
		"shader header array\n");
	return 2;
}

// Reads a whole file and puts a NUL after it. Returns NULL on failure.
static char* readFile(const char* path, size_t* size) {
	FILE* file = fopen(path, "rb");
	if (!file) {
		return NULL;
	}
	size_t used = 0, capacity = 4096;
	char* data = malloc(capacity);
	while (data) {
		size_t read = fread(data + used, 1, capacity - used - 1, file);
		used += read;
		if (!read) {
			break;
		}
		if (used == capacity - 1) {
			char* bigger = realloc(data, capacity * 2);
			if (!bigger) {
				free(data);
				data = NULL;
			}
			data = bigger;
			capacity *= 2;
		}
	}
	if (data && ferror(file)) {
		free(data);
		data = NULL;
	}
	fclose(file);
	if (data) {
		data[used] = 0;
		*size = used;
	}
	return data;
}

// Looks for an include next to its includer (beside is that folder, "" for the current one, or NULL to
// skip it) and then in the -I folders. Returns NULL if it isn't found.
static glsl_include_result_t* findInclude(const char* name, const char* beside) {
	char path[PATH_SIZE];
	for (int i = beside ? -1 : 0; i < folderCount; i++) {
		const char* folder = name[0] == '/' ? "" : i < 0 ? beside : folders[i];
		size_t length = strlen(folder);
		const char* slash = length && folder[length - 1] != '/' ? "/" : "";
		if (snprintf(path, sizeof path, "%s%s%s", folder, slash, name) >= (int) sizeof path) {
			continue;
		}
		size_t size;
		char* data = readFile(path, &size);
		if (data) {
			glsl_include_result_t* result = malloc(sizeof *result);
			char* found = strdup(path);
			if (!result || !found) {
				free(result);
				free(found);
				free(data);
				return NULL;
			}
			*result = (glsl_include_result_t) { found, data, size };
			return result;
		}
	}
	return NULL;
}

static glsl_include_result_t* includeLocal(void* context, const char* name, const char* includer, size_t depth) {
	(void) context;
	(void) depth;
	// glslang names the shader itself "".
	const char* from = includer && *includer ? includer : shaderPath;
	const char* slash = strrchr(from, '/');
	size_t length = slash ? (size_t) (slash - from) + 1 : 0;
	char folder[PATH_SIZE];
	if (length >= sizeof folder) {
		return NULL;
	}
	memcpy(folder, from, length);
	folder[length] = 0;
	return findInclude(name, folder);
}

static glsl_include_result_t* includeSystem(void* context, const char* name, const char* includer, size_t depth) {
	(void) context;
	(void) includer;
	(void) depth;
	return findInclude(name, NULL);
}

static int freeInclude(void* context, glsl_include_result_t* result) {
	(void) context;
	free((char*) result->header_name);
	free((char*) result->header_data);
	free(result);
	return 0;
}

// Prints glslang's log, with its "ERROR: 0:12: message" lines as "shader:12: error: message". glslang
// calls the shader 0, and an include by its own path.
static void printLog(const char* log) {
	while (log && *log) {
		const char* end = strchr(log, '\n');
		if (!end) {
			end = log + strlen(log);
		}
		const char* kind = !strncmp(log, "ERROR: ", 7) ? "error" : !strncmp(log, "WARNING: ", 9) ? "warning" : NULL;
		const char* source = kind ? log + (kind[0] == 'e' ? 7 : 9) : NULL;
		const char* colon = source ? memchr(source, ':', (size_t) (end - source)) : NULL;
		char* after = NULL;
		long line = colon ? strtol(colon + 1, &after, 10) : 0;
		if (colon && after > colon + 1 && after < end && *after == ':') {
			int sourceLength = (int) (colon - source);
			if (sourceLength == 1 && source[0] == '0') {
				source = shaderPath;
				sourceLength = (int) strlen(shaderPath);
			}
			fprintf(stderr, "%.*s:%ld: %s:%.*s\n", sourceLength, source, line, kind, (int) (end - after - 1), after + 1);
		} else if (end > log) {
			fprintf(stderr, "%.*s\n", (int) (end - log), log);
		}
		log = *end ? end + 1 : end;
	}
}

// Appends the #define for a -D to the preamble.
static char* addDefine(char* preamble, const char* define) {
	const char* equals = strchr(define, '=');
	int nameLength = equals ? (int) (equals - define) : (int) strlen(define);
	const char* value = equals ? equals + 1 : "1";
	size_t used = strlen(preamble);
	size_t size = used + (size_t) nameLength + strlen(value) + 11;
	char* bigger = realloc(preamble, size);
	if (bigger) {
		snprintf(bigger + used, size - used, "#define %.*s %s\n", nameLength, define, value);
	}
	return bigger;
}

static int validName(const char* name) {
	if (!(*name == '_' || (*name >= 'A' && *name <= 'Z') || (*name >= 'a' && *name <= 'z'))) {
		return 0;
	}
	for (const char* c = name; *c; c++) {
		if (!(*c == '_' || (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9'))) {
			return 0;
		}
	}
	return 1;
}

int main(int argc, char** argv) {
	const char* positional[3];
	int count = 0;
	int vulkan = 0;
	char* preamble = calloc(1, 1);
	for (int i = 1; i < argc && preamble; i++) {
		const char* arg = argv[i];
		if (!strncmp(arg, "-D", 2) || !strncmp(arg, "-I", 2)) {
			const char* value = arg[2] ? arg + 2 : i + 1 < argc ? argv[++i] : NULL;
			if (!value || !*value) {
				return usage();
			}
			if (arg[1] == 'D') {
				preamble = addDefine(preamble, value);
			} else if (folderCount < FOLDERS_MAX) {
				folders[folderCount++] = value;
			} else {
				fprintf(stderr, "arqulators-spirv: more than %d -I folders\n", FOLDERS_MAX);
				return 2;
			}
		} else if (!strcmp(arg, "--vulkan") && i + 1 < argc) {
			const char* name = argv[++i];
			vulkan = -1;
			for (int v = 0; v < (int) (sizeof vulkans / sizeof *vulkans); v++) {
				if (!strcmp(name, vulkans[v].name)) {
					vulkan = v;
				}
			}
			if (vulkan < 0) {
				return usage();
			}
		} else if ((arg[0] == '-' && arg[1]) || count == 3) {
			return usage();
		} else {
			positional[count++] = arg;
		}
	}
	if (!preamble) {
		fprintf(stderr, "arqulators-spirv: out of memory\n");
		return 1;
	}
	if (count != 3) {
		return usage();
	}
	shaderPath = positional[0];
	const char* headerPath = positional[1];
	const char* array = positional[2];
	if (!validName(array)) {
		fprintf(stderr, "arqulators-spirv: %s isn't a C name\n", array);
		return 2;
	}

	const char* slash = strrchr(shaderPath, '/');
	const char* base = slash ? slash + 1 : shaderPath;
	const char* extension = strrchr(base, '.');
	int stage = -1;
	for (int s = 0; extension && s < (int) (sizeof stages / sizeof *stages); s++) {
		if (!strcmp(extension, stages[s].extension)) {
			stage = s;
		}
	}
	if (stage < 0) {
		fprintf(stderr, "%s: no stage: name it .vert, .frag, .comp, .geom, .tesc or .tese\n", shaderPath);
		return 2;
	}
	size_t size;
	char* source = readFile(shaderPath, &size);
	if (!source) {
		perror(shaderPath);
		return 1;
	}

	glslang_initialize_process();
	glslang_input_t input = {
		.language = GLSLANG_SOURCE_GLSL,
		.stage = stages[stage].stage,
		.client = GLSLANG_CLIENT_VULKAN,
		.client_version = vulkans[vulkan].client,
		.target_language = GLSLANG_TARGET_SPV,
		.target_language_version = vulkans[vulkan].spirv,
		.code = source,
		.default_version = 450,
		.default_profile = GLSLANG_NO_PROFILE,
		.messages = GLSLANG_MSG_SPV_RULES_BIT | GLSLANG_MSG_VULKAN_RULES_BIT,
		.resource = glslang_default_resource(),
		.callbacks = { .include_system = includeSystem, .include_local = includeLocal, .free_include_result = freeInclude },
	};
	glslang_shader_t* shader = glslang_shader_create(&input);
	glslang_shader_set_preamble(shader, preamble);
	glslang_program_t* program = glslang_program_create();
	int ok = glslang_shader_preprocess(shader, &input) && glslang_shader_parse(shader, &input);
	printLog(glslang_shader_get_info_log(shader));
	if (ok) {
		glslang_program_add_shader(program, shader);
		ok = glslang_program_link(program, input.messages);
		printLog(glslang_program_get_info_log(program));
	}
	if (ok) {
		glslang_spv_options_t options = { .disable_optimizer = true };
		glslang_program_SPIRV_generate_with_options(program, input.stage, &options);
		const char* messages = glslang_program_SPIRV_get_messages(program);
		if (messages && *messages) {
			fprintf(stderr, "%s: %s", shaderPath, messages);
		}
	}

	size_t words = ok ? glslang_program_SPIRV_get_size(program) : 0;
	const unsigned int* code = ok ? glslang_program_SPIRV_get_ptr(program) : NULL;
	if (ok && (!words || !code)) {
		fprintf(stderr, "%s: no SPIR-V made\n", shaderPath);
		ok = 0;
	}
	// Write the header to a temporary file next to it and then rename it, so a failed build leaves none.
	char temporary[PATH_SIZE];
	if (ok && snprintf(temporary, sizeof temporary, "%s.tmp", headerPath) >= (int) sizeof temporary) {
		fprintf(stderr, "%s: path too long\n", headerPath);
		ok = 0;
	}
	FILE* out = ok ? fopen(temporary, "w") : NULL;
	if (ok && !out) {
		perror(temporary);
		ok = 0;
	}
	if (out) {
		fprintf(out, "// %s as SPIR-V for Vulkan %s, made by arqulators-spirv as the build runs.\n#pragma once\n\n"
			"#include <stdint.h>\n\nstatic const uint32_t %s[%zu] = {\n", base, vulkans[vulkan].name, array, words);
		for (size_t w = 0; w < words; w++) {
			fprintf(out, "%s0x%08x,%s", w % 8 ? "" : "\t", code[w], w % 8 == 7 || w + 1 == words ? "\n" : " ");
		}
		fputs("};\n", out);
		char *es = NULL, *desktop = NULL, *layout = NULL, why[512] = "";
		if (!spirvToGlsl((const uint32_t*) code, words, &es, &desktop, &layout, why, sizeof why)) {
			// Put the reason in place of the layout as "error: ...", for gfx's GL backend to report.
			size_t const length = strlen(why) + 8;
			layout = malloc(length);
			if (layout) {
				snprintf(layout, length, "error: %s", why);
			}
		}
		fputs("\n#include <stddef.h>\n\n#ifndef ARQULATORS_GLSL_DEFINED\n#define ARQULATORS_GLSL_DEFINED\n"
			"// A shader's GLSL for GL (gfx's GL backend), made from its SPIR-V by SPIRV-Cross: GLSL ES, desktop GLSL,\n"
			"// and what of its layout GL binds by name (tools/spirv/glsl.cpp has how); no sources, and why in\n"
			"// layout, for a shader that can't be GLSL.\n"
			"struct ArqulatorsGlsl {\n\tconst char* es;\n\tconst char* desktop;\n\tconst char* layout;\n};\n#endif\n\n", out);
		fprintf(out, "static const struct ArqulatorsGlsl %s_glsl = {\n\t", array);
		writeString(out, es);
		fputs(",\n\t", out);
		writeString(out, desktop);
		fputs(",\n\t", out);
		writeString(out, layout);
		fputs(",\n};\n", out);
		free(es);
		free(desktop);
		free(layout);
		int failed = ferror(out);
		failed |= fclose(out);
		if (failed || rename(temporary, headerPath)) {
			perror(headerPath);
			remove(temporary);
			ok = 0;
		}
	}

	glslang_program_delete(program);
	glslang_shader_delete(shader);
	glslang_finalize_process();
	free(source);
	free(preamble);
	return ok ? 0 : 1;
}
