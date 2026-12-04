/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#include "files.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

uint8_t* arqReadFile(const char* path, size_t* size) {
	FILE* f = fopen(path, "rb");
	if (!f) {
		return NULL;
	}
	uint8_t* data = NULL;
	long length = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
	if (length > 0 && !fseek(f, 0, SEEK_SET) && (data = malloc((size_t) length + 1))) {
		if (fread(data, 1, (size_t) length, f) == (size_t) length) {
			data[length] = 0;
			*size = (size_t) length;
		} else {
			free(data);
			data = NULL;
		}
	}
	fclose(f);
	return data;
}

uint8_t* arqSystemFile(retro_environment_t environment, const char* name, size_t* size) {
	const char* folder = NULL;
	if (!environment(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &folder) || !folder) {
		return NULL;
	}
	char path[4096];
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	return arqReadFile(path, size);
}

bool arqHasExtension(const char* path, const char* extension) {
	size_t length = strlen(path), wanted = strlen(extension);
	return length > wanted && path[length - wanted - 1] == '.' && !strcasecmp(path + length - wanted, extension);
}

void arqLoadError(retro_environment_t environment, retro_log_printf_t log, const char* core, const char* format, ...) {
	char text[512];
	va_list list;
	va_start(list, format);
	vsnprintf(text, sizeof(text), format, list);
	va_end(list);
	if (log) {
		log(RETRO_LOG_ERROR, "%s: %s\n", core, text);
	}
	struct retro_message message = { text, 360 };
	environment(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
}
