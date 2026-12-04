/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#include "migrate.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

enum { PATH_MOST = 4096, NAME_MOST = 64 };

bool arqOldName(const char* name, char* out, size_t size) {
	size_t const skip = !strncmp(name, "arq_", 4) ? 4 : !strncmp(name, "arq", 3) ? 3 : 0;
	if (!skip || !name[skip]) {
		return false;
	}
	return (size_t) snprintf(out, size, "arm%s", name + skip) < size;
}

// The names an emulator went by: its id (arq_gba) and shown name (arqGBA), new and old.
struct Names {
	char id[NAME_MOST], oldId[NAME_MOST];
	char shown[NAME_MOST], oldShown[NAME_MOST];
};

static bool namesOf(const char* id, struct Names* names) {
	if (strncmp(id, "arq_", 4) || strlen(id) >= NAME_MOST - 1 || !arqOldName(id, names->oldId, NAME_MOST)) {
		return false;
	}
	snprintf(names->id, NAME_MOST, "%s", id);
	snprintf(names->shown, NAME_MOST, "arq%s", id + 4);
	for (char* c = names->shown + 3; *c; ++c) {
		*c = (char) toupper((unsigned char) *c);
	}
	arqOldName(names->shown, names->oldShown, NAME_MOST);
	return true;
}

static bool exists(const char* path) {
	struct stat st;
	return !lstat(path, &st);
}

static bool isFolder(const char* path) {
	struct stat st;
	return !stat(path, &st) && S_ISDIR(st.st_mode);
}

static bool emptyFolder(const char* path) {
	DIR* const dir = opendir(path);
	if (!dir) {
		return false;
	}
	bool empty = true;
	for (struct dirent* entry; empty && (entry = readdir(dir));) {
		empty = !strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..");
	}
	closedir(dir);
	return empty;
}

// name with an old name at its start (the whole name, or followed by '.' or ' ': armGBA, armGBA.opt,
// "armGBA player 2 games.txt") given the new one, in out. False when it has none.
static bool renamed(const char* name, const struct Names* names, char* out, size_t size) {
	const char* const olds[] = { names->oldShown, names->oldId };
	const char* const news[] = { names->shown, names->id };
	for (int i = 0; i < 2; ++i) {
		size_t const length = strlen(olds[i]);
		if (!strncmp(name, olds[i], length) && (!name[length] || name[length] == '.' || name[length] == ' ')) {
			return (size_t) snprintf(out, size, "%s%s", news[i], name + length) < size;
		}
	}
	return false;
}

// A line of key = "value": the old id's keys (armgba_bios) given the new id (arq_gba_bios), and a
// value that is the old id ("armgba", Player 1's Save Folder's) the new one.
static void translateLine(const char* line, const struct Names* names, FILE* out) {
	const char* p = line;
	while (*p == ' ' || *p == '\t') {
		++p;
	}
	size_t const oldLength = strlen(names->oldId);
	const char* rest = p;
	if (!strncmp(p, names->oldId, oldLength) && p[oldLength] == '_') {
		fwrite(line, 1, (size_t) (p - line), out);
		fputs(names->id, out);
		rest = p + oldLength;
	} else {
		rest = line;
	}
	const char* const open = strchr(rest, '"');
	const char* const close = open ? strchr(open + 1, '"') : NULL;
	if (*p != '#' && close && (size_t) (close - open - 1) == oldLength && !strncmp(open + 1, names->oldId, oldLength)) {
		fwrite(rest, 1, (size_t) (open + 1 - rest), out);
		fputs(names->id, out);
		fputs(close, out);
	} else {
		fputs(rest, out);
	}
}

static bool endsWith(const char* name, const char* end) {
	size_t const n = strlen(name), e = strlen(end);
	return n >= e && !strcmp(name + n - e, end);
}

static bool copyFile(const char* from, const char* to, const struct Names* names) {
	FILE* const in = fopen(from, "rb");
	if (!in) {
		return false;
	}
	char partial[PATH_MOST + 8];
	snprintf(partial, sizeof(partial), "%s.part", to);
	FILE* const out = fopen(partial, "wb");
	bool ok = out != NULL;
	if (ok && names && (endsWith(from, ".opt") || endsWith(from, ".cfg"))) {
		char line[8192];
		while (fgets(line, sizeof(line), in)) {
			translateLine(line, names, out);
		}
	} else if (ok) {
		char buffer[65536];
		for (size_t n; (n = fread(buffer, 1, sizeof(buffer), in)) > 0;) {
			ok = ok && fwrite(buffer, 1, n, out) == n;
		}
	}
	ok = !ferror(in) && ok;
	fclose(in);
	if (out) {
		ok = !fclose(out) && ok;
		struct stat st;
		if (ok && !stat(from, &st)) {
			chmod(partial, st.st_mode & 0777);
		}
		ok = ok && !rename(partial, to);
		if (!ok) {
			remove(partial);
		}
	}
	return ok;
}

// from copied to to, a folder's entries with old names given new ones. Nothing already at to is
// written over.
static bool copyTree(const char* from, const char* to, const struct Names* names) {
	if (!isFolder(from)) {
		return !exists(to) && copyFile(from, to, names);
	}
	if (!isFolder(to) && (exists(to) || mkdir(to, 0755))) {
		return false;
	}
	DIR* const dir = opendir(from);
	if (!dir) {
		return false;
	}
	bool ok = true;
	for (struct dirent* entry; (entry = readdir(dir));) {
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
			continue;
		}
		char name[256], source[PATH_MOST], target[PATH_MOST];
		if (!names || !renamed(entry->d_name, names, name, sizeof(name))) {
			snprintf(name, sizeof(name), "%s", entry->d_name);
		}
		if ((size_t) snprintf(source, sizeof(source), "%s/%s", from, entry->d_name) >= sizeof(source) ||
		    (size_t) snprintf(target, sizeof(target), "%s/%s", to, name) >= sizeof(target)) {
			ok = false;
			continue;
		}
		if (!exists(target) || isFolder(target)) {
			ok = copyTree(source, target, names) && ok;
		}
	}
	closedir(dir);
	return ok;
}

static bool copyIfNew(const char* from, const char* to, const struct Names* names) {
	if (!exists(from) || (exists(to) && !(isFolder(to) && emptyFolder(to)))) {
		return false;
	}
	bool const ok = copyTree(from, to, names);
	fprintf(stderr, "%s: %s copied from %s%s\n", names ? names->shown : "Arqulators", to, from, ok ? "" : ", not all of it");
	return true;
}

bool arqMigrateCopy(const char* from, const char* to, const char* id) {
	struct Names names;
	return copyIfNew(from, to, id && namesOf(id, &names) ? &names : NULL);
}

static void migrateFolder(const char* folder, const struct Names* names) {
	DIR* const dir = folder && *folder ? opendir(folder) : NULL;
	if (!dir) {
		return;
	}
	// The names first, as copying adds entries to the folder being read.
	char (*found)[256] = NULL;
	size_t count = 0;
	for (struct dirent* entry; (entry = readdir(dir));) {
		char name[256];
		if (renamed(entry->d_name, names, name, sizeof(name)) && strlen(entry->d_name) < sizeof(name)) {
			void* const more = realloc(found, (count + 1) * sizeof(*found));
			if (!more) {
				break;
			}
			found = more;
			snprintf(found[count++], sizeof(*found), "%s", entry->d_name);
		}
	}
	closedir(dir);
	for (size_t i = 0; i < count; ++i) {
		char name[256], from[PATH_MOST], to[PATH_MOST];
		renamed(found[i], names, name, sizeof(name));
		if ((size_t) snprintf(from, sizeof(from), "%s/%s", folder, found[i]) < sizeof(from) &&
		    (size_t) snprintf(to, sizeof(to), "%s/%s", folder, name) < sizeof(to)) {
			copyIfNew(from, to, names);
		}
	}
	free(found);
}

void arqMigrateFolder(const char* folder, const char* id) {
	// Each folder looked in once a run, so a core can call this whenever it makes a path.
	static char done[8][PATH_MOST];
	static int doneCount, next;
	struct Names names;
	if (!folder || !*folder || !namesOf(id, &names)) {
		return;
	}
	for (int i = 0; i < doneCount; ++i) {
		if (!strcmp(done[i], folder)) {
			return;
		}
	}
	snprintf(done[next], PATH_MOST, "%s", folder);
	next = (next + 1) % 8;
	doneCount += doneCount < 8;
	migrateFolder(folder, &names);
}

// A folder retroarch.cfg names (savefile_directory = "~/saves"), "~" the home folder and ":"
// retroarch.cfg's own. False when it isn't set or is "default".
static bool retroarchSetting(const char* cfg, const char* root, const char* key, char out[PATH_MOST]) {
	FILE* const f = fopen(cfg, "r");
	char line[PATH_MOST + 256];
	bool found = false;
	size_t const keyLength = strlen(key);
	while (f && !found && fgets(line, sizeof(line), f)) {
		const char* const open = strchr(line, '"');
		const char* const close = open ? strchr(open + 1, '"') : NULL;
		if (!close || strncmp(line, key, keyLength) || (line[keyLength] != ' ' && line[keyLength] != '=') || close == open + 1 ||
		    !strncmp(open + 1, "default", 7)) {
			continue;
		}
		const char* value = open + 1;
		int const length = (int) (close - value);
		const char* const home = getenv("HOME") ? getenv("HOME") : ".";
		if (value[0] == '~') {
			snprintf(out, PATH_MOST, "%s%.*s", home, length - 1, value + 1);
		} else if (value[0] == ':') {
			snprintf(out, PATH_MOST, "%s%.*s", root, length - 1, value + 1);
		} else {
			snprintf(out, PATH_MOST, "%.*s", length, value);
		}
		found = true;
	}
	if (f) {
		fclose(f);
	}
	return found;
}

static void inFolder(char out[PATH_MOST], const char* folder, const char* name) {
	snprintf(out, PATH_MOST, "%.3000s/%s", folder, name);
}

// RetroArch's: on Linux, its retroarch.cfg in XDG_CONFIG_HOME, ~/.config or the Flatpak's.
static void migrateRetroArch(const struct Names* names) {
	const char* const home = getenv("HOME") ? getenv("HOME") : ".";
	const char* const xdg = getenv("XDG_CONFIG_HOME");
	char roots[3][PATH_MOST];
	snprintf(roots[0], PATH_MOST, "%s/retroarch", xdg && *xdg ? xdg : "");
	snprintf(roots[1], PATH_MOST, "%s/.config/retroarch", home);
	snprintf(roots[2], PATH_MOST, "%s/.var/app/org.libretro.RetroArch/config/retroarch", home);
	for (int i = xdg && *xdg ? 0 : 1; i < 3; ++i) {
		char cfg[PATH_MOST + 16];
		snprintf(cfg, sizeof(cfg), "%s/retroarch.cfg", roots[i]);
		if (!exists(cfg)) {
			continue;
		}
		char config[PATH_MOST], remaps[PATH_MOST], folder[PATH_MOST], to[PATH_MOST];
		if (!retroarchSetting(cfg, roots[i], "rgui_config_directory", config)) {
			inFolder(config, roots[i], "config");
		}
		if (!retroarchSetting(cfg, roots[i], "input_remapping_directory", remaps)) {
			inFolder(remaps, config, "remaps");
		}
		// By the core's name: armGBA, or armNES Arcade for arqNES's other core.
		migrateFolder(config, names);
		migrateFolder(remaps, names);
		// Saves and states sorted into a folder by core, and the core's own files beside the saves.
		const char* const keys[] = { "savefile_directory", "savestate_directory" };
		for (int k = 0; k < 2; ++k) {
			if (retroarchSetting(cfg, roots[i], keys[k], folder)) {
				migrateFolder(folder, names);
				inFolder(to, folder, names->shown);
				migrateFolder(to, names);
			}
		}
		return;
	}
}

void arqMigrateCore(retro_environment_t environment, const char* id) {
	static bool done;
	struct Names names;
	if (done || !id || !namesOf(id, &names)) {
		return;
	}
	done = true;
	migrateRetroArch(&names);
	const char* folder = NULL;
	if (environment(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &folder) && folder) {
		migrateFolder(folder, &names);
	}
	folder = NULL;
	if (environment(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &folder) && folder && *folder) {
		migrateFolder(folder, &names);
	}
}

void arqMigrateApp(const char* id) {
	struct Names names;
	if (!namesOf(id, &names)) {
		return;
	}
	const char* const home = getenv("HOME") ? getenv("HOME") : ".";
	const char* const xdgs[] = { "XDG_CONFIG_HOME", "XDG_DATA_HOME" };
	const char* const fallbacks[] = { ".config", ".local/share" };
	for (int i = 0; i < 2; ++i) {
		const char* const xdg = getenv(xdgs[i]);
		char base[PATH_MOST], from[PATH_MOST], to[PATH_MOST];
		if (xdg && *xdg) {
			snprintf(base, sizeof(base), "%.3000s", xdg);
		} else {
			snprintf(base, sizeof(base), "%.3000s/%s", home, fallbacks[i]);
		}
		inFolder(from, base, names.oldId);
		inFolder(to, base, names.id);
		copyIfNew(from, to, &names);
	}
}
