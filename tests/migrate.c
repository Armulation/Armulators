/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
// migrate.c in a made-up home folder: what armGBA left, in the app's folders and RetroArch's, copied
// to arqGBA's names, the old files left, and nothing already there written over.
#define _DEFAULT_SOURCE
#include "migrate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char home[4096];
static int failures;

static void put(const char* path, const char* text) {
	char full[8192], folder[8192];
	snprintf(full, sizeof(full), "%s/%s", home, path);
	snprintf(folder, sizeof(folder), "%s", full);
	for (char* p = folder + strlen(home) + 1; *p; ++p) {
		if (*p == '/') {
			*p = 0;
			mkdir(folder, 0755);
			*p = '/';
		}
	}
	FILE* f = fopen(full, "w");
	fputs(text, f);
	fclose(f);
}

static void expect(const char* path, const char* text) {
	char full[8192], got[4096] = "";
	snprintf(full, sizeof(full), "%s/%s", home, path);
	FILE* f = fopen(full, "r");
	size_t n = f ? fread(got, 1, sizeof(got) - 1, f) : 0;
	got[n] = 0;
	if (f) {
		fclose(f);
	}
	if (!f || (text && strcmp(got, text))) {
		fprintf(stderr, "%s: %s\n  expected %s\n", path, f ? got : "missing", text ? text : "(any)");
		++failures;
	}
}

static void expectMissing(const char* path) {
	char full[8192];
	snprintf(full, sizeof(full), "%s/%s", home, path);
	if (!access(full, F_OK)) {
		fprintf(stderr, "%s: there, but shouldn't be\n", path);
		++failures;
	}
}

static const char* systemFolder;
static const char* saveFolder;

static bool environment(unsigned command, void* data) {
	if (command == RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY) {
		*(const char**) data = systemFolder;
		return true;
	}
	if (command == RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY) {
		*(const char**) data = saveFolder;
		return true;
	}
	return false;
}

int main(void) {
	char name[64];
	if (!arqOldName("arq_gba", name, sizeof(name)) || strcmp(name, "armgba") || !arqOldName("arqGBA", name, sizeof(name)) ||
	    strcmp(name, "armGBA") || arqOldName("game", name, sizeof(name))) {
		fprintf(stderr, "arqOldName\n");
		++failures;
	}

	snprintf(home, sizeof(home), "%s/arqulators-migrate-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	if (!mkdtemp(home)) {
		perror("mkdtemp");
		return 1;
	}
	setenv("HOME", home, 1);
	unsetenv("XDG_CONFIG_HOME");
	unsetenv("XDG_DATA_HOME");

	// The app's.
	put(".config/armgba/armgba.cfg", "# armGBA's options\narmgba_bios = \"nintendo\"\narmgba_player1_saves = \"armgba\"\nother = \"armgba-x\"\n");
	put(".config/armgba/frontend.cfg", "saves = \"armgba\"\nscale = 3\n");
	put(".config/armgba/system/armGBA/sticks.txt", "s");
	put(".local/share/armgba/saves/Game.srm", "save");
	put(".local/share/armgba/saves/armGBA/Player 2/Game.srm", "two");
	arqMigrateApp("arq_gba");
	expect(".config/arq_gba/arq_gba.cfg", "# armGBA's options\narq_gba_bios = \"nintendo\"\narq_gba_player1_saves = \"arq_gba\"\nother = \"armgba-x\"\n");
	expect(".config/arq_gba/frontend.cfg", "saves = \"arq_gba\"\nscale = 3\n");
	expect(".config/arq_gba/system/arqGBA/sticks.txt", "s");
	expect(".local/share/arq_gba/saves/Game.srm", "save");
	expect(".local/share/arq_gba/saves/arqGBA/Player 2/Game.srm", "two");
	expect(".config/armgba/armgba.cfg", NULL);
	expectMissing(".config/arq_gba/armgba.cfg");
	// A second time, with the new settings changed, changes nothing.
	put(".config/arq_gba/frontend.cfg", "scale = 4\n");
	arqMigrateApp("arq_gba");
	expect(".config/arq_gba/frontend.cfg", "scale = 4\n");

	// RetroArch's, with saves and states sorted by core.
	put(".config/retroarch/retroarch.cfg", "savefile_directory = \"~/ra/saves\"\nsavestate_directory = \":/states\"\n"
	                                       "rgui_config_directory = \"default\"\n");
	put(".config/retroarch/config/armGBA/armGBA.opt", "armgba_skip_bios = \"enabled\"\n");
	put(".config/retroarch/config/armGBA/Some Game.opt", "armgba_bios = \"open-source\"\n");
	put(".config/retroarch/config/remaps/armGBA/armGBA.rmp", "input_player1_btn_a = \"1\"\n");
	put(".config/retroarch/config/armGBA Arcade/armGBA Arcade.opt", "armgba_x = \"1\"\n");
	put("ra/saves/armGBA/Game.srm", "ra save");
	put("ra/saves/armGBA/armGBA/Player 2/Game.srm", "ra two");
	put("ra/saves/armGBA player 2 games.txt", "list");
	put(".config/retroarch/states/armGBA/Game.state", "state");
	put("system/armN64/TransferPak1/Pokemon.gb", "rom");
	put("system/arqPSX/sticks.txt", "new");
	put("system/armPSX/sticks.txt", "old");
	put("system/armgba_libretro.so", "not ours");
	put("system/armGBAx", "not ours");
	char systemPath[4200], saves[4200];
	snprintf(systemPath, sizeof(systemPath), "%s/system", home);
	snprintf(saves, sizeof(saves), "%s/ra/saves/arqGBA", home);
	systemFolder = systemPath;
	saveFolder = saves;
	arqMigrateCore(environment, "arq_gba");
	expect(".config/retroarch/config/arqGBA/arqGBA.opt", "arq_gba_skip_bios = \"enabled\"\n");
	expect(".config/retroarch/config/arqGBA/Some Game.opt", "arq_gba_bios = \"open-source\"\n");
	expect(".config/retroarch/config/arqGBA Arcade/arqGBA Arcade.opt", "arq_gba_x = \"1\"\n");
	expect(".config/retroarch/config/remaps/arqGBA/arqGBA.rmp", "input_player1_btn_a = \"1\"\n");
	expect("ra/saves/arqGBA/Game.srm", "ra save");
	expect("ra/saves/arqGBA/arqGBA/Player 2/Game.srm", "ra two");
	expect("ra/saves/arqGBA player 2 games.txt", "list");
	expect(".config/retroarch/states/arqGBA/Game.state", "state");
	expectMissing("system/arqN64");  // Another emulator's.
	arqMigrateCore(environment, "arq_n64");  // Once a run: a core's library is one emulator.
	expectMissing("system/arqN64");
	arqMigrateFolder(systemPath, "arq_n64");
	expect("system/arqN64/TransferPak1/Pokemon.gb", "rom");
	arqMigrateFolder(systemPath, "arq_psx");
	expect("system/arqPSX/sticks.txt", "new");
	expectMissing("system/arq_gba_libretro.so");
	expectMissing("system/arqGBAx");

	char command[8300];
	snprintf(command, sizeof(command), "rm -rf '%s'", home);
	if (system(command)) {
		fprintf(stderr, "couldn't remove %s\n", home);
	}
	if (failures) {
		fprintf(stderr, "%d failures\n", failures);
		return 1;
	}
	printf("migrate: all copied\n");
	return 0;
}
