/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#ifndef ARQULATORS_MIGRATE_H
#define ARQULATORS_MIGRATE_H

// The emulators were armGBA, armNES and so on, with options armgba_*, the app's folders armgba and
// RetroArch's armGBA. What was kept under those names is copied to the new ones the first time, for
// each emulator, that an emulator by its new name looks: the old files are left as they were, and a
// new file or folder that's already there is never written over.
//
// Names are the emulator's id, such as "arq_gba"; the old id is "armgba", its shown name now "arqGBA"
// and before "armGBA".

#include "libretro.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// The name before the rename: "arq_" or "arq" at the start became "arm" (arq_gba is armgba, arqGBA
// armGBA, arq_gba_skip_bios armgba_skip_bios). False when name isn't an arq name.
bool arqOldName(const char* name, char* out, size_t size);

// What a core's frontend kept under the old names, done once: called by optionsGive, before the
// frontend reads the options, with the core's id. RetroArch's config/armGBA (the options, the old keys
// given the new names, and the overrides) and config/remaps/armGBA; the saves and states RetroArch
// sorted into armGBA folders; and in the system folder and the frontend's save folder, the files and
// folders whose names begin with armGBA (system/armN64/TransferPak1, armGBA/Player 2).
void arqMigrateCore(retro_environment_t environment, const char* id);

// The files and folders in folder whose names begin with the old shown name, copied to the new
// one (folder/armGBA/Player 2 to folder/arqGBA/Player 2). For a core whose own files sit in a folder
// known only once a game is loaded, such as beside the game. Each folder is looked in once a run.
void arqMigrateFolder(const char* folder, const char* id);

// The app's folders, before it makes them: ~/.config/armgba as ~/.config/arq_gba, its armgba.cfg as
// arq_gba.cfg with the options' new keys, and ~/.local/share/armgba as ~/.local/share/arq_gba (or
// under XDG_CONFIG_HOME and XDG_DATA_HOME).
void arqMigrateApp(const char* id);

// Copies the file or folder from to to, if to isn't there (or is an empty folder). Files ending in
// .opt or .cfg have their lines' old keys and values made new for id when id isn't NULL. Returns
// whether it copied.
bool arqMigrateCopy(const char* from, const char* to, const char* id);

#ifdef __cplusplus
}
#endif

#endif
