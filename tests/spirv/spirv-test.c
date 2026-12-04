/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// Test for arqulators_spirv() (see tests/CMakeLists.txt). It looks through the SPIR-V that arqulators-spirv
// made when this test was built, and checks that it has what each shader and its build asked for.

#include "blit.frag.h"
#include "blit.vert.h"
#include "fill.comp.h"
#include "wide_fill.comp.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

// The SPIR-V numbers the test looks for.
enum {
	MAGIC = 0x07230203,
	SPIRV_1_0 = 0x00010000,
	SPIRV_1_3 = 0x00010300,
	OP_ENTRY_POINT = 15,
	OP_EXECUTION_MODE = 16,
	OP_DECORATE = 71,
	MODEL_VERTEX = 0,
	MODEL_FRAGMENT = 4,
	MODEL_COMPUTE = 5,
	MODE_LOCAL_SIZE = 17,
	DECORATION_SPEC_ID = 1,
};

struct Shader {
	const char* name;
	const uint32_t* code;
	size_t words;
	uint32_t version;
	uint32_t model;
	// A compute shader's workgroup size.
	uint32_t localSize[3];
	int specIds;
};

static int failures;

static void fail(const struct Shader* shader, const char* what) {
	fprintf(stderr, "%s: %s\n", shader->name, what);
	failures++;
}

static void check(const struct Shader* shader) {
	const uint32_t* code = shader->code;
	if (shader->words < 5 || code[0] != MAGIC) {
		fail(shader, "no SPIR-V header");
		return;
	}
	if (code[1] != shader->version) {
		fail(shader, "not the SPIR-V version asked for");
	}
	bool entry = false, localSize = false;
	int specIds = 0;
	// Each instruction starts with its word count and opcode, followed by its operands.
	for (size_t i = 5; i < shader->words;) {
		uint32_t count = code[i] >> 16, opcode = code[i] & 0xffff;
		if (!count || i + count > shader->words) {
			fail(shader, "an instruction runs past the end");
			return;
		}
		const uint32_t* operands = code + i + 1;
		if (opcode == OP_ENTRY_POINT && count >= 5) {
			// The operands are the execution model, the function, then the name "main", packed four bytes
			// to a word with the first byte lowest.
			entry = operands[0] == shader->model && !memcmp(operands + 2, "main", 5);
		} else if (opcode == OP_EXECUTION_MODE && count == 6 && operands[1] == MODE_LOCAL_SIZE) {
			localSize = !memcmp(operands + 2, shader->localSize, sizeof shader->localSize);
		} else if (opcode == OP_DECORATE && count == 4 && operands[1] == DECORATION_SPEC_ID) {
			specIds++;
		}
		i += count;
	}
	if (!entry) {
		fail(shader, "no main for its stage");
	}
	if (shader->model == MODEL_COMPUTE && !localSize) {
		fail(shader, "not the workgroup size its -D's gave");
	}
	if (specIds != shader->specIds) {
		fail(shader, "not the specialization constants it has");
	}
}

int main(void) {
	const struct Shader shaders[] = {
		{ "blit.vert", blit_vert, sizeof blit_vert / 4, SPIRV_1_0, MODEL_VERTEX, { 0 }, 0 },
		{ "blit.frag", blit_frag, sizeof blit_frag / 4, SPIRV_1_0, MODEL_FRAGMENT, { 0 }, 1 },
		{ "fill.comp", fill_comp, sizeof fill_comp / 4, SPIRV_1_0, MODEL_COMPUTE, { 8, 4, 1 }, 0 },
		{ "wide_fill.comp", wide_fill_comp, sizeof wide_fill_comp / 4, SPIRV_1_3, MODEL_COMPUTE, { 64, 1, 1 }, 0 },
	};
	int count = (int) (sizeof shaders / sizeof *shaders);
	for (int i = 0; i < count; i++) {
		check(&shaders[i]);
	}
	if (!failures) {
		printf("%d shaders' SPIR-V as asked for\n", count);
	}
	return failures ? 1 : 0;
}
