/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#ifndef ARQULATORS_FILES_H
#define ARQULATORS_FILES_H

// What every core does with files and the frontend when it loads a game.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "libretro.h"

#ifdef __cplusplus
extern "C" {
#endif

// The whole file, with a zero after it (so a text file reads as a string), in memory the caller
// frees; NULL when it can't be read whole or is empty.
uint8_t* arqReadFile(const char* path, size_t* size);
// A file in the frontend's system folder (BIOS and firmware), read as arqReadFile reads.
uint8_t* arqSystemFile(retro_environment_t environment, const char* name, size_t* size);
// Whether path ends in "." and extension, in any case.
bool arqHasExtension(const char* path, const char* extension);
// Why a game didn't load: in the log as "core: text", and on screen for six seconds.
void arqLoadError(retro_environment_t environment, retro_log_printf_t log, const char* core, const char* format, ...)
#ifdef __GNUC__
	__attribute__((format(printf, 4, 5)))
#endif
	;

#ifdef __cplusplus
}
#endif

#endif
