/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The menus: each one's rows, built again each frame from what they show, and what choosing or
// changing a row does. ui.c draws them and moves through them.

#include "frontend.h"
#include "app-hooks.h"
#include "ui.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <jni.h>
#include <limits.h>
#define ANDROID_STORAGE "/storage"
#endif

char browserPath[PATH_SIZE];
// Recent games, read as the menu opens.
static char recentGames[RECENT_MAX][PATH_SIZE];
static int recentCount;

static void resume(int argument, int delta) {
	(void) argument;
	if (!delta) {
		uiCloseMenu();
	}
}

// A game is loaded whose core saves no states: their rows, rewind's, run-ahead's and netplay's go.
static bool noStates(void) {
	return app.loaded && !app.states;
}

// State Slot: left and right, or choosing it, change the slot Save State and Load State use.
static void stateSlot(int argument, int delta) {
	(void) argument;
	app.slot = wrap(app.slot, delta ? delta : 1, SLOTS);
}

static void stateItem(int load, int delta) {
	if (!delta && stateCommand(load)) {
		uiCloseMenu();
	}
}

static void undoLoad(int argument, int delta) {
	(void) argument;
	if (!delta && undoLoadState()) {
		osd("Back to before the state loaded");
		uiCloseMenu();
	}
}

// Not during netplay, where every device runs the same game from the same start.
static void restart(int argument, int delta) {
	(void) argument;
	if (!delta && !netRunning()) {
		resetGame();
		netGameStarted();
		cheevosReset();
		uiCloseMenu();
	}
}

// The files the game list shows: games, and archives that may hold one.
// While files to load together are chosen, the extensions the one wanted may have ("sfc|smc"), besides
// archives.
static const char* pickExtensions;

static bool listedExtension(const char* list, const char* extension) {
	size_t const length = strlen(extension);
	for (const char* at = list; *at; at += strcspn(at, "|"), at += *at == '|') {
		if (strcspn(at, "|") == length && !strncasecmp(at, extension, length)) {
			return true;
		}
	}
	return false;
}

static bool gameFile(const char* name) {
	static const char* const extensions[] = { APP_EXTENSIONS };
	const char* dot = strrchr(name, '.');
	for (size_t i = 0; dot && i < sizeof(extensions) / sizeof(*extensions); ++i) {
		if (!strcasecmp(dot, extensions[i])) {
			return !pickExtensions || !*pickExtensions || listedExtension(pickExtensions, dot + 1) ||
			       !strcasecmp(dot, ".zip") || !strcasecmp(dot, ".7z");
		}
	}
	return false;
}

static bool cheatFile(const char* name) {
	const char* dot = strrchr(name, '.');
	return dot && !strcasecmp(dot, ".cht");
}

// The files the core's discs can be, by the app's list of extensions, or any.
static bool discFile(const char* name) {
	const char* dot = strrchr(name, '.');
	if (!appHooks.discFiles) {
		return name[0] != '.';
	}
	for (const char* const* e = appHooks.discFiles; dot && *e; ++e) {
		if (!strcasecmp(dot, *e)) {
			return true;
		}
	}
	return false;
}

// What the list lists: games, RetroArch cheat files to add to the game's, or files to add to the
// core's discs; the game list's folder is kept while it lists the others.
enum { BROWSE_GAMES, BROWSE_CHEATS, BROWSE_DISCS };
static int browserFor;
static char browserGamesPath[PATH_SIZE];
// A folder's name to select once the list shows it: the one just left by "..".
static char browserReselect[NAME_SIZE];

// The game list: the folders, then the games, in browserPath, read once as the folder is entered.
struct BrowserEntry {
	char name[NAME_SIZE];
	bool directory;
};
static struct BrowserEntry* browserEntries;
static int browserCount, browserCapacity;
// The folder browserEntries lists; emptied to read it again.
char browserListed[PATH_SIZE];

// Folders first, then by name, case ignored.
static int compareEntries(const void* a, const void* b) {
	const struct BrowserEntry* const x = a;
	const struct BrowserEntry* const y = b;
	if (x->directory != y->directory) {
		return x->directory ? -1 : 1;
	}
	return strcasecmp(x->name, y->name);
}

// Room for count entries.
static bool ensureEntries(int count) {
	if (count <= browserCapacity) {
		return true;
	}
	int const capacity = browserCapacity ? browserCapacity * 2 : 256;
	struct BrowserEntry* const grown = realloc(browserEntries, (size_t) capacity * sizeof(*grown));
	if (!grown) {
		return false;
	}
	browserEntries = grown;
	browserCapacity = capacity;
	return true;
}

// Reads browserPath's folders and games (or cheat files), sorted, unless it's the folder read last.
// File systems that don't say what an entry is, and symbolic links, are asked with stat.
static void readBrowser(void) {
	if (!strcmp(browserListed, browserPath)) {
		return;
	}
	snprintf(browserListed, sizeof(browserListed), "%s", browserPath);
	browserCount = 0;
	DIR* dir = opendir(browserPath);
#ifdef __ANDROID__
	// Android's top is its storage: the shared storage, emulated/0, and each card's partition.
	if (!strcmp(browserPath, ANDROID_STORAGE)) {
		ensureEntries(1);
		snprintf(browserEntries[browserCount].name, NAME_SIZE, "emulated/0");
		browserEntries[browserCount++].directory = true;
	}
#endif
	if (!dir) {
		return;
	}
	struct dirent* e;
	while ((e = readdir(dir))) {
		if (e->d_name[0] == '.') {
			continue;
		}
#ifdef __ANDROID__
		if (!strcmp(browserPath, ANDROID_STORAGE) && (!strcmp(e->d_name, "emulated") || !strcmp(e->d_name, "self"))) {
			continue;
		}
#endif
		bool directory = e->d_type == DT_DIR;
		if (e->d_type == DT_UNKNOWN || e->d_type == DT_LNK) {
			char path[FILE_SIZE];
			snprintf(path, sizeof(path), "%s/%s", browserPath, e->d_name);
			struct stat st;
			if (stat(path, &st)) {
				continue;
			}
			directory = S_ISDIR(st.st_mode);
		}
		// Only folders and the files the list is for.
		if (!directory && !((browserFor == BROWSE_CHEATS ? cheatFile(e->d_name) : browserFor == BROWSE_DISCS ? discFile(e->d_name) : gameFile(e->d_name)))) {
			continue;
		}
		if (!ensureEntries(browserCount + 1)) {
			break;
		}
		snprintf(browserEntries[browserCount].name, NAME_SIZE, "%s", e->d_name);
		browserEntries[browserCount++].directory = directory;
	}
	closedir(dir);
	qsort(browserEntries, (size_t) browserCount, sizeof(*browserEntries), compareEntries);
}

static void browse(int index, int delta);
static void browseTo(int which, int delta);

// A folder's name without the folders it's in.
static const char* folderName(const char* path) {
	const char* const slash = strrchr(path, '/');
	return slash && slash[1] ? slash + 1 : path;
}


// "3,753" for 3753.
static void grouped(char* out, size_t size, int n) {
	if (n >= 1000) {
		snprintf(out, size, "%d,%03d", n / 1000, n % 1000);
	} else {
		snprintf(out, size, "%d", n);
	}
}

// A folder's path as shown: on Android, the shared storage as Internal and a card as Card.
static void shownPath(char* out, size_t size, const char* path) {
#ifdef __ANDROID__
	static const char shared[] = "/storage/emulated/0";
	size_t const sharedLength = sizeof(shared) - 1;
	if (!strncmp(path, shared, sharedLength) && (!path[sharedLength] || path[sharedLength] == '/')) {
		snprintf(out, size, "Internal%s", path + sharedLength);
		return;
	}
	if (!strncmp(path, "/storage/", 9) && path[9] && strncmp(path + 9, "emulated", 8) && strncmp(path + 9, "self", 4)) {
		const char* const rest = strchr(path + 9, '/');
		snprintf(out, size, "Card%s", rest ? rest : "");
		return;
	}
#endif
	snprintf(out, size, "%s", path);
}

// Set while the game list chooses a game for uiPickGame, with the game it's looking for.
static bool (*gamePicked)(const char* path);
static char gameWanted[NAME_SIZE];

// Files loaded together: the core's subsystem chosen, then each of its files in turn from the game
// list, where one it can do without can be left out.
static const struct retro_subsystem_info* together;
static unsigned togetherAt;
static char togetherPaths[TOGETHER][PATH_SIZE];

static unsigned togetherCount(void) {
	return together->num_roms < TOGETHER ? together->num_roms : TOGETHER;
}

static void togetherWanted(void) {
	const struct retro_subsystem_rom_info* const rom = &together->roms[togetherAt];
	snprintf(gameWanted, sizeof(gameWanted), "%s, %u of %u", rom->desc, togetherAt + 1, togetherCount());
	pickExtensions = rom->valid_extensions;
	browserListed[0] = '\0';
}

// The next file wanted, or with all of them the load: whether it's done. If they didn't load, the core
// says why, and they're asked for again.
static bool togetherNext(void) {
	if (++togetherAt < togetherCount()) {
		togetherWanted();
		return false;
	}
	pickExtensions = NULL;
	if (loadTogether(together, togetherPaths)) {
		return true;
	}
	togetherAt = 0;
	memset(togetherPaths, 0, sizeof(togetherPaths));
	togetherWanted();
	return false;
}

static bool togetherPicked(const char* path) {
	snprintf(togetherPaths[togetherAt], PATH_SIZE, "%s", path);
	return togetherNext();
}

static void togetherLeaveOut(int argument, int delta) {
	(void) argument;
	if (!delta) {
		togetherPaths[togetherAt][0] = '\0';
		if (togetherNext()) {
			gamePicked = NULL;
			uiCloseMenu();
		}
	}
}

// The game list: the folder's path and counts, "..", then each folder and game.
void browserMenu(void) {
	readBrowser();
	if (gamePicked) {
		addInfo("Looking For", gameWanted);
	}
	if (gamePicked == togetherPicked && !together->roms[togetherAt].required) {
		static char without[NAME_SIZE];
		snprintf(without, sizeof(without), "Without %s", together->roms[togetherAt].desc);
		addItem(without, togetherLeaveOut, 0);
		helpFor("Loads them with this one left out.");
	}
	// The folder's name, and how many games and folders it holds.
	int folders = 0;
	for (int i = 0; i < browserCount; ++i) {
		folders += browserEntries[i].directory;
	}
	char games[16], folderCount[32] = "", counts[80];
	grouped(games, sizeof(games), browserCount - folders);
	if (folders) {
		snprintf(folderCount, sizeof(folderCount), ", %d %s", folders, folders == 1 ? "folder" : "folders");
	}
	snprintf(counts, sizeof(counts), "%s %s%s", games, browserFor == BROWSE_CHEATS ? "cheat files" : browserFor == BROWSE_DISCS ? (browserCount - folders == 1 ? "file" : "files") : browserCount - folders == 1 ? "game" : "games", folderCount);
	char where[PATH_SIZE];
	shownPath(where, sizeof(where), browserPath);
	// Only the end of a path too long for the row.
	size_t const length = strlen(where);
	addInfo(length > NAME_SIZE ? where + length - NAME_SIZE : where, counts);
	items[itemCount - 1].path = true;
	// Shortcuts, under their own header: in the Games folder, its consoles' folders and the last
	// game's; outside it, the way back to it. Then this folder's own.
	bool const home = !strcmp(browserPath, gamesDirectory);
	bool listed = !strcmp(settings.directory, browserPath);
	int shortcuts = 0;
	for (int i = 0; i < CONSOLES; ++i) {
		listed |= !strcmp(settings.directory, consoleDirectories[i]);
		shortcuts += home && consoleDirectories[i][0];
	}
	bool const last = home && settings.directory[0] && !listed && !access(settings.directory, R_OK);
	// Inside the Games folder, ".." leads back to it.
	size_t const gamesLength = strlen(gamesDirectory);
	bool const inside = gamesLength && !strncmp(browserPath, gamesDirectory, gamesLength) && browserPath[gamesLength] == '/';
	bool const away = !home && !inside && gamesDirectory[0];
	shortcuts += last + away;
	if (browserFor == BROWSE_GAMES && shortcuts) {
		addHeader("Shortcuts");
		for (int i = 0; home && i < CONSOLES; ++i) {
			if (consoleDirectories[i][0]) {
				addChoice(consoleNames[i], folderName(consoleDirectories[i]), browseTo, i);
				helpFor(consoleDirectories[i]);
			}
		}
		if (last) {
			addChoice("Last Game's Folder", folderName(settings.directory), browseTo, CONSOLES);
			helpFor(settings.directory);
		}
		if (away) {
			addChoice("Games Folder", folderName(gamesDirectory), browseTo, CONSOLES + 1);
			helpFor(gamesDirectory);
		}
		addHeader("This Folder");
	}
	addItem("..", browse, -1);
	helpFor(browserPath);
	// Outside the Games folder, a folder opens on "..", as before the shortcuts.
	if (!home && stack[depth - 1].selected < 0) {
		stack[depth - 1].selected = itemCount - 1;
	}
	if (!browserCount && access(browserPath, R_OK)) {
		addInfo("Can't open this folder", "");
		return;
	}
	for (int i = 0; i < browserCount; ++i) {
		if (browserEntries[i].directory) {
			char label[NAME_SIZE + 2];
			snprintf(label, sizeof(label), "%s/", browserEntries[i].name);
			addItem(label, browse, i);
			if (browserReselect[0] && !strcmp(browserReselect, browserEntries[i].name)) {
				stack[depth - 1].selected = itemCount - 1;
				browserReselect[0] = '\0';
			}
		} else {
			addItem(browserEntries[i].name, browse, i);
		}
	}
	browserReselect[0] = '\0';
}

// A name's first letter, upper case, with digits and the rest as '#'.
static char initialOf(const char* name) {
	char const c = (char) toupper((unsigned char) name[0]);
	return c >= 'A' && c <= 'Z' ? c : '#';
}

// Selects the row of the game list's entry index.
static void selectEntry(int index) {
	for (int i = 0; i < itemCount; ++i) {
		if (items[i].function == browse && items[i].argument == index) {
			stack[depth - 1].selected = i;
			return;
		}
	}
}

// Folders, then games, by first letter.
static int groupOf(int index) {
	return browserEntries[index].directory * 256 + initialOf(browserEntries[index].name);
}

// Moves to the first game or folder of the next letter, or back to the start of this one or the one
// before.
void browserJump(int delta) {
	struct Menu* m = &stack[depth - 1];
	if (!browserCount) {
		return;
	}
	int at = selectable(m->selected) && items[m->selected].function == browse ? items[m->selected].argument : -1;
	// With nothing selected: the first entry, or the last going back.
	if (at < 0) {
		selectEntry(delta > 0 ? 0 : browserCount - 1);
		return;
	}
	int const group = groupOf(at);
	if (delta > 0) {
		while (at < browserCount && groupOf(at) == group) {
			++at;
		}
		selectEntry(at < browserCount ? at : 0);
		return;
	}
	// Going back: to this letter's first entry, or the letter before's if already there.
	int start = at;
	while (start > 0 && groupOf(start - 1) == group) {
		--start;
	}
	if (start == at) {
		start = at > 0 ? at - 1 : browserCount - 1;
		int const before = groupOf(start);
		while (start > 0 && groupOf(start - 1) == before) {
			--start;
		}
	}
	selectEntry(start);
}

// Typing a name's start selects the first game or folder that begins so; a pause starts it again.
void browserFind(char c) {
	static char typed[32];
	static Uint32 typedAt;
	Uint32 const now = SDL_GetTicks();
	size_t length = now - typedAt > 1000 ? 0 : strlen(typed);
	typedAt = now;
	if (length + 1 < sizeof(typed)) {
		typed[length++] = c;
		typed[length] = '\0';
	}
	for (int i = 0; i < browserCount; ++i) {
		if (!strncasecmp(browserEntries[i].name, typed, length)) {
			selectEntry(i);
			return;
		}
	}
}

// A game list row: ".." (index -1) goes up, selecting the folder left; a folder opens; a game loads,
// or goes to uiPickGame's picked; a cheat file's cheats are added to the game's.
static void browse(int index, int delta) {
	if (delta) {
		return;
	}
	if (index < 0) {
#ifdef __ANDROID__
		// Above the shared storage or a card is the list of them; Android lets apps read nothing higher.
		// /sdcard's paths are named by where they lead.
		char real[PATH_MAX];
		if (strncmp(browserPath, ANDROID_STORAGE, strlen(ANDROID_STORAGE)) && realpath(browserPath, real) && strlen(real) < sizeof(browserPath)) {
			snprintf(browserPath, sizeof(browserPath), "%s", real);
		}
		if (!strcmp(browserPath, ANDROID_STORAGE)) {
			return;
		}
		size_t const top = strlen(ANDROID_STORAGE "/");
		char* const after = strncmp(browserPath, ANDROID_STORAGE "/", top) ? NULL : browserPath + top;
		char* const inside = after ? strchr(!strncmp(after, "emulated/", 9) ? after + 9 : after, '/') : NULL;
		if (!inside) {
			snprintf(browserReselect, sizeof(browserReselect), "%s", after ? after : "emulated/0");
			snprintf(browserPath, sizeof(browserPath), "%s", ANDROID_STORAGE);
			stack[depth - 1].selected = -1;
			return;
		}
#endif
		char* slash = strrchr(browserPath, '/');
		snprintf(browserReselect, sizeof(browserReselect), "%s", slash ? slash + 1 : "");
		if (slash && slash != browserPath) {
			*slash = '\0';
		} else {
			snprintf(browserPath, sizeof(browserPath), "/");
		}
		stack[depth - 1].selected = -1;
		return;
	}
	char path[FILE_SIZE];
	snprintf(path, sizeof(path), "%s%s%s", browserPath, strcmp(browserPath, "/") ? "/" : "", browserEntries[index].name);
	if (browserEntries[index].directory) {
		size_t const length = strlen(path);
		if (length >= sizeof(browserPath)) {
			osd("That folder's path is too long");
			return;
		}
		memcpy(browserPath, path, length + 1);
		stack[depth - 1].selected = -1;
	} else if (browserFor == BROWSE_DISCS) {
		if (discAdd(path)) {
			popMenu();
		}
	} else if (browserFor == BROWSE_CHEATS) {
		int const added = cheatListImport(path);
		if (added < 0) {
			osd("Can't read %s", browserEntries[index].name);
		} else {
			cheatListApply();
			cheatListSave();
			osd(added == 1 ? "Added 1 cheat" : "Added %d cheats", added);
			popMenu();
		}
	} else if (gamePicked) {
		if (gamePicked(path)) {
			gamePicked = NULL;
			uiCloseMenu();
		}
	} else if (loadGame(path)) {
		uiCloseMenu();
	}
}

// The game list for choosing a game another way than playing it, netplay's copy of the host's: a
// file chosen goes to picked, which says whether it's the one; the list stays open until it is.
void uiPickGame(const char* title, const char* wanted, bool (*picked)(const char* path)) {
	gamePicked = picked;
	pickExtensions = NULL;
	if (!picked) {
		return;
	}
	snprintf(gameWanted, sizeof(gameWanted), "%s", wanted);
	uiOpenMenu();
	browserFor = BROWSE_GAMES;
	snprintf(browserPath, sizeof(browserPath), "%s", gamesDirectory[0] ? gamesDirectory : settings.directory);
	browserListed[0] = '\0';
	pushMenu(browserMenu, title);
}

bool uiPickingGame(void) {
	return gamePicked && app.menuOpen && depth && stack[depth - 1].build == browserMenu;
}

// A game list shortcut: a console's folder, the last game's, or the Games folder.
static void browseTo(int which, int delta) {
	if (!delta) {
		const char* const path = which < CONSOLES ? consoleDirectories[which] : which == CONSOLES ? settings.directory : gamesDirectory;
		snprintf(browserPath, sizeof(browserPath), "%s", path);
		stack[depth - 1].selected = -1;
	}
}

// The game list, for games: back in the games folder if it was showing cheat files.
static void openBrowser(int argument, int delta) {
	(void) argument;
	if (!delta) {
		gamePicked = NULL;
		pickExtensions = NULL;
		if (browserFor != BROWSE_GAMES) {
			browserFor = BROWSE_GAMES;
			snprintf(browserPath, sizeof(browserPath), "%s", browserGamesPath);
		}
		browserListed[0] = '\0';
		pushMenu(browserMenu, "Load Game");
	}
}

// A subsystem chosen: its first file from the game list.
static void togetherStart(int index, int delta) {
	if (delta) {
		return;
	}
	together = &coreSubsystems()[index];
	togetherAt = 0;
	memset(togetherPaths, 0, sizeof(togetherPaths));
	togetherWanted();
	gamePicked = togetherPicked;
	if (browserFor != BROWSE_GAMES) {
		browserFor = BROWSE_GAMES;
		snprintf(browserPath, sizeof(browserPath), "%s", browserGamesPath);
	}
	browserListed[0] = '\0';
	pushMenu(browserMenu, together->desc);
}

static void togetherMenu(void) {
	const struct retro_subsystem_info* const subsystems = coreSubsystems();
	for (int i = 0; subsystems && subsystems[i].desc; ++i) {
		addItem(subsystems[i].desc, togetherStart, i);
		helpFor("Chooses each of its files in turn.");
	}
}

static void openTogether(int argument, int delta) {
	(void) argument;
	if (!delta) {
		pushMenu(togetherMenu, "Load Files Together");
	}
}

// Load Files Together, when the core has files that go together; its help names them.
static void addTogether(void) {
	const struct retro_subsystem_info* const subsystems = coreSubsystems();
	if (!subsystems) {
		return;
	}
	static char help[NAME_SIZE];
	size_t length = (size_t) snprintf(help, sizeof(help), "Files that go together:");
	for (int i = 0; subsystems[i].desc && length < sizeof(help); ++i) {
		length += (size_t) snprintf(help + length, sizeof(help) - length, "%s %s", i ? "," : "", subsystems[i].desc);
	}
	addItem("Load Files Together...", openTogether, 0);
	helpFor(help);
}

// Then General, with the recent games.
void uiCloseGame(void) {
	unloadGame();
	SDL_SetWindowTitle(app.window, APP_NAME);
	uiOpenMenu();
	recentCount = recentList(recentGames, RECENT_MAX);
	showTab(TAB_GENERAL, 0);
}

static void closeGame(int argument, int delta) {
	(void) argument;
	if (!delta) {
		uiCloseGame();
	}
}

// Cheats.

static int cheatShown;

static void cheatMenu(void);

static void askCheatFill(bool thenOn);

// Turning on a cheat whose code has XX or ?? in it, with nothing for them yet, asks for that first.
static void cheatToggle(int index, int delta) {
	(void) delta;
	if (index >= cheatCount) {
		return;
	}
	if (!cheats[index].enabled && cheatFillDigits(cheats[index].code) && !cheats[index].fill[0]) {
		cheatShown = index;
		askCheatFill(true);
		return;
	}
	cheats[index].enabled = !cheats[index].enabled;
	cheatListApply();
	cheatListSave();
}

// A cheat's Value: hex digits, as many as its code's XX or ?? take, or fewer (zeros go before them).
static bool fillThenOn;

static void cheatFillDone(const char* text) {
	if (cheatShown >= cheatCount) {
		return;
	}
	struct Cheat* const c = &cheats[cheatShown];
	int const digits = cheatFillDigits(c->code);
	size_t const length = strlen(text);
	bool hex = length > 0 && (int) length <= digits && length < sizeof(c->fill);
	for (size_t i = 0; hex && i < length; ++i) {
		hex = isxdigit((unsigned char) text[i]);
	}
	if (!hex) {
		osd(digits == 1 ? "Value: 1 hex digit (0-9, A-F)" : "Value: up to %d hex digits (0-9, A-F)", digits);
		return;
	}
	for (size_t i = 0; i <= length; ++i) {
		c->fill[i] = (char) toupper((unsigned char) text[i]);
	}
	c->enabled = c->enabled || fillThenOn;
	cheatListApply();
	cheatListSave();
}

static void askCheatFill(bool thenOn) {
	static char hint[96];
	int const digits = cheatFillDigits(cheats[cheatShown].code);
	// The code's own mark, such as XX, YY or ??
	char mark[8] = "XX";
	for (const char* p = cheats[cheatShown].code; *p; ++p) {
		if (strchr("XxYyZz?", *p)) {
			int n = 0;
			while (n + 1 < (int) sizeof(mark) && p[n] == *p) {
				mark[n] = p[n];
				++n;
			}
			mark[n] = '\0';
			break;
		}
	}
	snprintf(hint, sizeof(hint), "What goes in its %s: %d hex digit%s (0-9, A-F).", mark, digits, digits == 1 ? "" : "s");
	fillThenOn = thenOn;
	openEntry("Cheat Value", hint, cheats[cheatShown].fill, false, cheatFillDone);
}

static void cheatCodeDone(const char* text) {
	if (cheatShown < cheatCount) {
		snprintf(cheats[cheatShown].code, sizeof(cheats[cheatShown].code), "%s", text);
		cheatListApply();
		cheatListSave();
	}
}

static void cheatNameDone(const char* text) {
	if (cheatShown < cheatCount) {
		snprintf(cheats[cheatShown].description, sizeof(cheats[cheatShown].description), "%s", text);
		cheatListSave();
	}
}

// A cheat's Code (0), Name (1) and Delete (2).
static void cheatEdit(int which, int delta) {
	if (delta || cheatShown >= cheatCount) {
		return;
	}
	if (which == 0) {
		openEntry("Cheat Code", "Action Replay, GameShark, CodeBreaker or Game Genie.", cheats[cheatShown].code, false, cheatCodeDone);
	} else if (which == 1) {
		openEntry("Cheat Name", NULL, cheats[cheatShown].description, false, cheatNameDone);
	} else if (which == 3) {
		askCheatFill(false);
	} else {
		cheatListRemove(cheatShown);
		cheatListApply();
		cheatListSave();
		popMenu();
	}
}

static void cheatMenu(void) {
	if (cheatShown >= cheatCount) {
		addInfo("This cheat was deleted", "");
		return;
	}
	struct Cheat* c = &cheats[cheatShown];
	addValue("Enabled", onOff(c->enabled), cheatToggle, cheatShown);
	helpFor("Whether the cheat is on while you play.");
	addChoice("Code", c->code, cheatEdit, 0);
	helpFor("The cheat's code; choose it to change it.");
	if (cheatFillDigits(c->code)) {
		addChoice("Value", c->fill[0] ? c->fill : "Not Set", cheatEdit, 3);
		helpFor("What goes in place of the XX, YY or ?? in its code, in hex, such as a level or an amount. Until it's set, the cheat does nothing.");
	}
	addChoice("Name", c->description, cheatEdit, 1);
	helpFor("What the cheat list calls it; choose it to change it.");
	addItem("Delete", cheatEdit, 2);
	helpFor("Takes the cheat off this game's list.");
}

// A cheat's row: left and right turn it on or off; choosing it opens its menu.
static void cheatOpen(int index, int delta) {
	if (delta) {
		cheatToggle(index, delta);
		return;
	}
	cheatShown = index;
	pushMenu(cheatMenu, cheats[index].description);
}

// Adding a cheat asks for its name, then its code.
static char newCheatName[128];

static void newCheatCode(const char* text) {
	cheatListAdd(newCheatName, text);
	cheatListApply();
	cheatListSave();
}

static void newCheatNamed(const char* text) {
	snprintf(newCheatName, sizeof(newCheatName), "%s", *text ? text : "Cheat");
	openEntry("Cheat Code", "Action Replay, GameShark, CodeBreaker or Game Genie; join several lines with +.", "", false, newCheatCode);
}

static void cheatNew(int argument, int delta) {
	(void) argument;
	if (!delta) {
		openEntry("Cheat Name", "What the cheat list calls it.", "", false, newCheatNamed);
	}
}

// The game list, for RetroArch cheat files; where it was in the games is kept for when it goes back.
static void openCheatFiles(int argument, int delta) {
	(void) argument;
	if (!delta) {
		if (browserFor == BROWSE_GAMES) {
			snprintf(browserGamesPath, sizeof(browserGamesPath), "%s", browserPath);
		}
		browserFor = BROWSE_CHEATS;
		browserListed[0] = '\0';
		pushMenu(browserMenu, "Load Cheat File");
	}
}

// Discs: the core's discs or cards, which is in, taking it out, and adding a file as a new one.

static const char* discNoun(void) {
	return appHooks.disc ? appHooks.disc : "Disc";
}

// Left and right put the disc before or after in; choosing it puts the same one in again.
static void discPick(int argument, int delta) {
	(void) argument;
	unsigned const count = discs.get_num_images();
	if (count) {
		discInsert(delta ? (unsigned) wrap((int) discs.get_image_index(), delta, (int) count) : discs.get_image_index());
	}
}

static void discEject(int argument, int delta) {
	(void) argument;
	if (!delta) {
		discs.set_eject_state(!discs.get_eject_state());
	}
}

// The file list, for a file to add; it starts in the game's folder.
static void openDiscFiles(int argument, int delta) {
	(void) argument;
	if (!delta) {
		if (browserFor == BROWSE_GAMES) {
			snprintf(browserGamesPath, sizeof(browserGamesPath), "%s", browserPath);
		}
		browserFor = BROWSE_DISCS;
		snprintf(browserPath, sizeof(browserPath), "%s", app.gamePath);
		char* const slash = strrchr(browserPath, '/');
		if (slash && slash != browserPath) {
			*slash = '\0';
		}
		browserListed[0] = '\0';
		static char title[NAME_SIZE];
		snprintf(title, sizeof(title), "Load New %s", discNoun());
		pushMenu(browserMenu, title);
	}
}

static void discsMenu(void) {
	if (netRunning()) {
		addInfo("Not during netplay", "");
		return;
	}
	unsigned const count = discs.get_num_images();
	unsigned const index = discs.get_image_index();
	bool const out = discs.get_eject_state();
	char value[NAME_SIZE];
	if (out || index >= count) {
		snprintf(value, sizeof(value), "None");
	} else if (!discs.get_image_label || !discs.get_image_label(index, value, sizeof(value)) || !value[0]) {
		snprintf(value, sizeof(value), "%u of %u", index + 1, count);
	}
	if (count) {
		addValue(discNoun(), value, discPick, 0);
		helpFor("Left and right change it; choosing it puts it in again.");
		addItem(out ? "Insert" : "Eject", discEject, 0);
	} else {
		addInfo(discNoun(), value);
	}
	if (discs.add_image_index && discs.replace_image_index) {
		snprintf(value, sizeof(value), "Load New %s...", discNoun());
		addItem(value, openDiscFiles, 0);
		helpFor("Adds a file as a new one and puts it in.");
	}
}

static void openDiscs(int argument, int delta) {
	(void) argument;
	if (!delta) {
		pushMenu(discsMenu, appHooks.discMenu ? appHooks.discMenu : "Discs");
	}
}

// Delete All Cheats: this game's list emptied, and its cheat file gone with it.
static void cheatDeleteAll(int argument, int delta) {
	(void) argument;
	if (delta || !cheatCount) {
		return;
	}
	int const deleted = cheatCount;
	while (cheatCount) {
		cheatListRemove(cheatCount - 1);
	}
	cheatListApply();
	cheatListSave();
	osd(deleted == 1 ? "Deleted 1 cheat" : "Deleted %d cheats", deleted);
}

static void cheatsMenu(void) {
	static char fileHelp[PATH_SIZE + 128];
	if (cheevosHardcore()) {
		addInfo("Hardcore mode: cheats are off", "");
		return;
	}
	addItem("Add Cheat...", cheatNew, 0);
	helpFor("Name a cheat, then type its code: Action Replay, GameShark, CodeBreaker or Game Genie.");
	addItem("Load Cheat File...", openCheatFiles, 0);
	snprintf(fileHelp, sizeof(fileHelp), "Adds the cheats in a RetroArch .cht file. This game's cheats are kept in %s.", cheatDirectory);
	helpFor(fileHelp);
	if (appHooks.cheatRows) {
		appHooks.cheatRows();
	}
	if (!cheatCount) {
		addInfo("No cheats for this game yet", "");
	} else {
		addItem("Delete All Cheats", cheatDeleteAll, 0);
		helpFor("Takes every cheat off this game's list. One cheat's own page deletes just that one.");
		items[itemCount - 1].confirm = true;
		addHeader("Cheats");
	}
	for (int i = 0; i < cheatCount; ++i) {
		if (cheatFillDigits(cheats[i].code)) {
			char value[48];
			snprintf(value, sizeof(value), "%s (%s)", onOff(cheats[i].enabled), cheats[i].fill[0] ? cheats[i].fill : "Value Not Set");
			addValue(cheats[i].description, value, cheatOpen, i);
			helpFor("Left and right turn it on or off (asking for its value first); choose it to change its value, or delete it.");
		} else {
			addValue(cheats[i].description, onOff(cheats[i].enabled), cheatOpen, i);
			helpFor("Left and right turn it on or off; choose it to change or delete it.");
		}
	}
}

static void openSimple(void (*build)(void), const char* title) {
	pushMenu(build, title);
}

static void openCheats(int argument, int delta) {
	(void) argument;
	if (!delta) {
		openSimple(cheatsMenu, "Cheats");
	}
}

// Core options.

static int categoryShown;

// A core option's row: left and right step through its values; choosing it steps forward.
// A core option's values as a list to pick from, the one in use marked, as a tap or A opens it for an
// option of more than two values.
static int pickerOption;

static void pickValue(int value, int delta) {
	if (delta) {
		return;
	}
	struct Option* o = &options[pickerOption];
	optionSet(o, o->values[value]);
	optionsWrite();
	refreshShownOptions();
	popMenu();
}

static void pickerMenu(void) {
	struct Option* o = &options[pickerOption];
	for (int v = 0; v < o->valueCount; ++v) {
		bool const now = !strcmp(o->values[v], o->value);
		addChoice(o->labels[v] ? o->labels[v] : o->values[v], now ? "In Use" : "", pickValue, v);
		helpFor(o->info);
		if (now && stack[depth - 1].selected < 0) {
			stack[depth - 1].selected = itemCount - 1;
		}
	}
}

// The options that act once chosen, then go back to Off: chosen only from their list, so a press
// left or right doesn't load or send a save.
static bool actsOnce(const struct Option* o) {
	static const char* const keys[] = { APP_ID "_back_up_save", APP_ID "_load_save", APP_ID "_send_save" };
	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
		if (!strcmp(o->key, keys[i])) {
			return true;
		}
	}
	return false;
}

static void optionChange(int index, int delta) {
	struct Option* o = &options[index];
	if (delta && actsOnce(o)) {
		return;
	}
	if (!delta && (o->valueCount > 2 || actsOnce(o))) {
		pickerOption = index;
		pushMenu(pickerMenu, o->description ? o->description : o->key);
		return;
	}
	int at = 0;
	for (int v = 0; v < o->valueCount; ++v) {
		if (!strcmp(o->values[v], o->value)) {
			at = v;
		}
	}
	optionSet(o, o->values[wrap(at, delta ? delta : 1, o->valueCount)]);
	optionsWrite();
	refreshShownOptions();
}

// A core option's row, if it shows.
static void addOption(int i) {
	struct Option* o = &options[i];
	if (!(appHooks.optionShown ? appHooks.optionShown(o, o->visible) : o->visible)) {
		return;
	}
	const char* label = o->value;
	for (int v = 0; v < o->valueCount; ++v) {
		if (!strcmp(o->values[v], o->value)) {
			label = o->labels[v];
		}
	}
	if (actsOnce(o)) {
		addChoice(o->description ? o->description : o->key, label, optionChange, i);
	} else {
		addValue(o->description ? o->description : o->key, label, optionChange, i);
	}
	helpFor(o->info);
	if (appHooks.optionRows) {
		appHooks.optionRows(o);
	}
}

// The visible core options in category, or those in none when category is NULL.
static void addOptions(const char* category) {
	for (int i = 0; i < optionCount; ++i) {
		struct Option* o = &options[i];
		if (category ? o->category && !strcmp(o->category, category) : !o->category) {
			addOption(i);
		}
	}
}

// Whether category is one of parent's own groups, "link_players" of "link", shown on its page.
static bool isGroupOf(const char* category, const char* parent) {
	size_t const length = strlen(parent);
	return category && !strncmp(category, parent, length) && category[length] == '_';
}

// Whether any of the category's options shows.
static bool anyShown(const char* category) {
	for (int i = 0; i < optionCount; ++i) {
		if (options[i].visible && options[i].category && !strcmp(options[i].category, category)) {
			return true;
		}
	}
	return false;
}

// A category's options, then each of its groups' under a header: the group's name after its
// category's ("Link: Players" shows as Players), and any rows of the app's own for the group.
static void categoryMenu(void) {
	const char* const key = categories[categoryShown].key;
	addOptions(key);
	for (int c = 0; c < categoryCount; ++c) {
		if (isGroupOf(categories[c].key, key) && anyShown(categories[c].key)) {
			const char* const name = categories[c].description ? categories[c].description : categories[c].key;
			const char* const colon = strstr(name, ": ");
			addHeader(colon ? colon + 2 : name);
			if (appHooks.groupRows) {
				appHooks.groupRows(categories[c].key);
			}
			addOptions(categories[c].key);
		}
	}
}

static void openCategory(int index, int delta) {
	if (!delta) {
		categoryShown = index;
		pushMenu(categoryMenu, categories[index].description ? categories[index].description : categories[index].key);
	}
}

// A row for each category with options to show, then the options in none.
static void coreOptionsMenu(void) {
	if (!optionCount) {
		addInfo("The core's options appear once it has started", "");
		return;
	}
	if (gameSettingsOwn()) {
		addInfo("This game's own options", "");
		helpFor("Changes here are for this game alone. The Game tab's Use Shared Settings Again ends that.");
	}
	for (int c = 0; c < categoryCount; ++c) {
		// Groups are on their category's page.
		if (strchr(categories[c].key, '_')) {
			continue;
		}
		bool any = anyShown(categories[c].key);
		for (int g = 0; g < categoryCount; ++g) {
			any |= isGroupOf(categories[g].key, categories[c].key) && anyShown(categories[g].key);
		}
		if (any) {
			char label[160];
			snprintf(label, sizeof(label), "%s...", categories[c].description ? categories[c].description : categories[c].key);
			addItem(label, openCategory, c);
			helpFor(categories[c].info);
		}
	}
	addOptions(NULL);
}

// Settings.

enum {
	SET_SCALE,
	SET_FULLSCREEN,
	SET_INTEGER,
	SET_STRETCH,
	SET_FILTER,
	SET_VSYNC,
	SET_VIDEO_DRIVER,
	SET_FPS,
	SET_VOLUME,
	SET_LATENCY,
	SET_REWIND,
	SET_REWIND_SIZE,
	SET_RUNAHEAD,
	SET_AUTO_STATE,
	SET_FAST_FORWARD,
	SET_MESSAGES,
	SET_INPUT_DELAY,
	SET_HARDCORE,
	SET_ACCENT,
	SET_MENU_SIZE,
	SET_DIM,
	SET_TOUCH,
	SET_SWAP_FACE_BUTTONS,
	SET_QUIT_TWICE,
	SET_QUIT_HOLD,
};

// A setting's row (SET_*): left and right step a value or turn it over, as choosing it does. The
// settings file is written each time.
static void changeSetting(int which, int delta) {
	int const d = delta ? delta : 1;
	switch (which) {
	case SET_SCALE:
		settings.scale = wrap(settings.scale - 1, d, 8) + 1;
		applyWindowSize();
		break;
	case SET_FULLSCREEN:
		settings.fullscreen = !settings.fullscreen;
		applyWindowSize();
		break;
	case SET_INTEGER:
		settings.integerScale = !settings.integerScale;
		break;
	case SET_STRETCH:
		settings.stretch = !settings.stretch;
		break;
	case SET_FILTER:
		settings.filter = wrap(settings.filter, d, FILTERS);
		break;
	case SET_VSYNC:
		settings.vsync = !settings.vsync;
		recreateRenderer();
		break;
	case SET_VIDEO_DRIVER:
		// The menu lists them as Vulkan, OpenGL, then SDL's renderer.
		{
			static const int order[VIDEO_DRIVERS] = { VIDEO_VULKAN, VIDEO_GL, VIDEO_SDL };
			int at = 0;
			for (int i = 0; i < VIDEO_DRIVERS; ++i) {
				at = order[i] == settings.videoDriver ? i : at;
			}
			settings.videoDriver = order[wrap(at, d, VIDEO_DRIVERS)];
		}
		osd("Video Driver: as " APP_NAME " starts again");
		break;
	case SET_FPS:
		settings.showFps = !settings.showFps;
		break;
	case SET_VOLUME:
		settings.volume = SDL_max(0, SDL_min(100, settings.volume + d * 10));
		break;
	case SET_LATENCY:
		settings.latency = wrap(settings.latency - 1, d, 8) + 1;
		break;
	case SET_REWIND:
		settings.rewind = !settings.rewind;
		rewindReset();
		break;
	// 16 to 512 MB, doubling.
	case SET_REWIND_SIZE: {
		static const int sizes[] = { 16, 32, 64, 128, 256, 512 };
		int at = 0;
		for (int i = 0; i < 6; ++i) {
			at = sizes[i] == settings.rewindMegabytes ? i : at;
		}
		settings.rewindMegabytes = sizes[wrap(at, d, 6)];
		rewindReset();
		break;
	}
	case SET_RUNAHEAD:
		settings.runahead = wrap(settings.runahead, d, 5);
		break;
	case SET_AUTO_STATE:
		settings.autoState = !settings.autoState;
		break;
	// As fast as it goes, then 2x to 8x.
	case SET_FAST_FORWARD: {
		static const int speeds[] = { 0, 2, 3, 4, 6, 8 };
		int at = 0;
		for (int i = 0; i < 6; ++i) {
			at = speeds[i] == settings.fastForward ? i : at;
		}
		settings.fastForward = speeds[wrap(at, d, 6)];
		break;
	}
	case SET_SWAP_FACE_BUTTONS:
		settings.swapFaceButtons = !settings.swapFaceButtons;
		break;
	case SET_QUIT_TWICE:
		settings.quitTwice = !settings.quitTwice;
		break;
	case SET_QUIT_HOLD:
		settings.quitHold = wrap(settings.quitHold, d, 6);
		break;
	case SET_TOUCH:
		settings.touchControls = !settings.touchControls;
		setPadForPort();
		break;
	case SET_MESSAGES:
		settings.showMessages = !settings.showMessages;
		break;
	case SET_INPUT_DELAY:
		settings.inputDelay = wrap(settings.inputDelay, d, 9);
		break;
	case SET_HARDCORE:
		settings.hardcore = !settings.hardcore;
		cheevosSetHardcore(settings.hardcore);
		break;
	case SET_ACCENT:
		settings.accent = wrap(settings.accent, d, ACCENTS);
		break;
	case SET_MENU_SIZE: {
		int const count = MENU_SIZES;
		int at = 1;
		for (int i = 0; i < count; ++i) {
			at = menuSizes[i].percent == settings.menuSize ? i : at;
		}
		settings.menuSize = menuSizes[wrap(at, d, count)].percent;
		break;
	}
	case SET_DIM:
		settings.dim = wrap(settings.dim, d, 3);
		break;
	}
	settingsWrite();
}

// General > Video: the window, how the picture is scaled and shown, and what's drawn over it. The
// emulator's own picture options are in Core > Video.
static void videoMenu(void) {
	char text[32];
	addHeader("Display");
	if (!settings.fullscreen) {
		snprintf(text, sizeof(text), "%dx", settings.scale);
		addValue("Window Size", text, changeSetting, SET_SCALE);
		helpFor("The window's size, in times the console's screen.");
	}
	addValue("Full Screen", onOff(settings.fullscreen), changeSetting, SET_FULLSCREEN);
	helpFor("Fills the display. On a handheld it's on from the start.");
	addValue("VSync", onOff(settings.vsync), changeSetting, SET_VSYNC);
	helpFor("Shows each frame as the display refreshes, so the picture doesn't tear.");
#ifdef APP_GFX
	static const char* const drivers[VIDEO_DRIVERS] = { [VIDEO_VULKAN] = "Vulkan", [VIDEO_GL] = "OpenGL", [VIDEO_SDL] = "SDL Renderer" };
	addValue("Video Driver", drivers[settings.videoDriver], changeSetting, SET_VIDEO_DRIVER);
	helpFor("What draws the picture and the menus: Vulkan, OpenGL, or SDL's renderer, the simplest. As the app starts again.");
#endif
	addHeader("Picture");
	addValue("Integer Scaling", onOff(settings.integerScale), changeSetting, SET_INTEGER);
	helpFor("Scales by whole numbers only, so every pixel is the same size; leaves a border.");
	addValue("Aspect Ratio", settings.stretch ? "Fill the Window" : "The Console's", changeSetting, SET_STRETCH);
	helpFor("The Console's keeps the screen's shape; Fill the Window stretches it.");
	static const char* const filters[FILTERS] = { "Sharp", "Smooth", "Sharp Smooth", "SGSR" };
	addValue("Filter", filters[settings.filter], changeSetting, SET_FILTER);
	helpFor("Sharp keeps pixels square; Smooth blends them; Sharp Smooth keeps them square and blends only their edges; "
	        "SGSR blends them and sharpens edges, for 3D games drawn smaller than the screen.");
	addHeader("On-Screen Display");
	addValue("Show Frame Rate", onOff(settings.showFps), changeSetting, SET_FPS);
	helpFor("Frames a second, at the top right.");
	addValue("Show Messages", onOff(settings.showMessages), changeSetting, SET_MESSAGES);
	helpFor("The notes at the bottom left, such as a state saved or a controller connected.");
}

static void audioMenu(void) {
	char text[32];
	snprintf(text, sizeof(text), "%d%%", settings.volume);
	addValue("Volume", text, changeSetting, SET_VOLUME);
	helpFor("How loud the game is.");
	snprintf(text, sizeof(text), "%d %s (%d ms)", settings.latency, frames(settings.latency), (int) (settings.latency * 1000 / FRAME_RATE));
	addValue("Latency", text, changeSetting, SET_LATENCY);
	helpFor("How much sound waits to play. Less answers sooner but may crackle on a slow device.");
}

// Fast-Forward and Rewind, as RetroArch's Frame Throttle, then Run-Ahead, as its Latency.
static void gameplayMenu(void) {
	char text[32];
	addHeader("Fast-Forward");
	snprintf(text, sizeof(text), settings.fastForward ? "%dx" : "Max", settings.fastForward);
	addValue("Fast-Forward Speed", text, changeSetting, SET_FAST_FORWARD);
	helpFor("How fast the Fast-Forward hotkey runs the game; Max is up to 12x.");
	if (noStates()) {
		return;
	}
	addHeader("Rewind");
	addValue("Rewind", onOff(settings.rewind), changeSetting, SET_REWIND);
	helpFor("Goes back in time while the Rewind hotkey is held.");
	snprintf(text, sizeof(text), "%d MB", settings.rewindMegabytes);
	addValue("Rewind Buffer", text, changeSetting, SET_REWIND_SIZE);
	helpFor("Memory kept for rewinding: more goes further back.");
	addHeader("Latency");
	snprintf(text, sizeof(text), settings.runahead ? "%d %s" : "Off", settings.runahead, frames(settings.runahead));
	addValue("Run-Ahead", text, changeSetting, SET_RUNAHEAD);
	helpFor("Runs frames ahead, so the game answers sooner. Costs speed.");
}

// which: the button's or hotkey's index, plus 1000 for a controller's, 2000 for a hotkey, 3000 for a
// controller's hotkey and 4000 for a controller's alternate. Left or right clears a controller's.
static void bind(int which, int delta) {
	int const kind = which / 1000, index = which % 1000;
	if (delta) {
		if (kind == 1 || kind == 4) {
			(kind == 4 ? settings.padAlt : settings.pad)[index] = PAD_NONE;
			settingsWrite();
		}
		return;
	}
	uiCaptureBinding(index, kind == 1 || kind == 3 || kind == 4, kind == 2 || kind == 3, kind == 4);
}

// The default keys, buttons and hotkeys; the other settings are kept.
static void resetControls(int argument, int delta) {
	(void) argument;
	if (!delta) {
		struct Settings kept = settings;
		settingsDefaults();
		memcpy(kept.keys, settings.keys, sizeof(kept.keys));
		memcpy(kept.pad, settings.pad, sizeof(kept.pad));
		memcpy(kept.hotkeys, settings.hotkeys, sizeof(kept.hotkeys));
		memcpy(kept.padHotkeys, settings.padHotkeys, sizeof(kept.padHotkeys));
		kept.padHotkey = settings.padHotkey;
		settings = kept;
		settingsWrite();
		osd("Controls reset");
	}
}

// The buttons as listed (app.cmake).
static const int buttonOrder[BUTTONS] = { APP_BUTTON_ORDER };

// Fast-Forward and Rewind work while held.
static const char* hotkeyHelp(int action, bool controller) {
	switch (action) {
	case ACT_MENU:
		return "Opens and closes this menu.";
	case ACT_FAST_FORWARD:
		return controller ? "Turns fast-forward on, and off again." : "Runs the game faster while held.";
	case ACT_REWIND:
		return "Goes back in time while held.";
	case ACT_QUIT:
		return "Quits " APP_NAME ", writing the game's save first. Quit Twice and Quit Hold on the Controls page set how.";
	case ACT_FPS:
		return "Shows or hides the frame rate.";
	case ACT_KEYBOARD:
		return "For a game with a keyboard of its own (a computer's): the keyboard types on it, or plays the buttons. Typing turns on with such a game.";
	default:
		return NULL;
	}
}

// A row of the game's buttons or sticks: its binding and alternate (alt false), or the alternate alone.
static void padRow(int i, bool alt) {
	char value[96];
	if (alt) {
		snprintf(value, sizeof(value), "%s", padName(settings.padAlt[i]));
	} else if (settings.padAlt[i] != PAD_NONE && settings.pad[i] != PAD_NONE) {
		snprintf(value, sizeof(value), "%s or %s", padName(settings.pad[i]), padName(settings.padAlt[i]));
	} else {
		snprintf(value, sizeof(value), "%s", padName(settings.pad[i] != PAD_NONE ? settings.pad[i] : settings.padAlt[i]));
	}
	addChoice(buttonNames[i], value, bind, (alt ? 4000 : 1000) + i);
	// Left or right clears it.
	items[itemCount - 1].adjustable = true;
	helpFor(i >= BUTTONS ? "Pushes the game's stick this way: as far as a stick direction is pushed, or all the way with a button. Select to bind, left or right to clear."
	                     : "Select, then press a button or push a stick to bind it; left or right clears it.");
}

// The game's buttons and sticks on a controller: their bindings, or (alt) their alternates.
static void padRows(bool alt) {
	addHeader("Buttons");
	for (int k = 0; k < BUTTONS; ++k) {
		if (buttonNames[buttonOrder[k]]) {
			padRow(buttonOrder[k], alt);
		}
	}
	if (APP_STICK_KEYS) {
		addHeader("Sticks");
		for (int i = BUTTONS; i < KEYS; ++i) {
			padRow(i, alt);
		}
	}
}

static void padAltMenu(void) {
	padRows(true);
}

static void openAlternates(int argument, int delta) {
	(void) argument;
	if (!delta) {
		pushMenu(padAltMenu, "Alternates");
	}
}

static void padControlsMenu(void) {
	if (gameSettingsOwn()) {
		addInfo("This game's own controls", "");
		helpFor("Changes here are for this game alone. The Game tab's Use Shared Settings Again ends that.");
	}
	padRows(false);
	addItem("Alternates...", openAlternates, 0);
	helpFor("A second button or stick direction for each, both working at once.");
	addHeader("Hotkeys");
	addChoice("Hotkey", padHotkeyName(), bind, 3000 + ACTIONS);
	helpFor("Held with each hotkey's button below. Auto is Home, or Select without one.");
	for (int i = 0; i < ACTIONS; ++i) {
		char value[64];
		snprintf(value, sizeof(value), "Hotkey + %s", padName(settings.padHotkeys[i]));
		addChoice(actionNames[i], settings.padHotkeys[i] == PAD_NONE ? "None" : value, bind, 3000 + i);
		helpFor(hotkeyHelp(i, true));
	}
}

static void keyControlsMenu(void) {
	addHeader("Buttons");
	for (int k = 0; k < BUTTONS; ++k) {
		int const i = buttonOrder[k];
		if (buttonNames[i]) {
			addChoice(buttonNames[i], scancodeName(settings.keys[i]), bind, i);
		}
	}
	if (APP_STICK_KEYS) {
		addHeader("Sticks");
		for (int i = BUTTONS; i < KEYS; ++i) {
			addChoice(buttonNames[i], scancodeName(settings.keys[i]), bind, i);
		}
	}
	addHeader("Hotkeys");
	for (int i = 0; i < ACTIONS; ++i) {
		addChoice(actionNames[i], scancodeName(settings.hotkeys[i]), bind, 2000 + i);
		helpFor(hotkeyHelp(i, false));
	}
}

// Players: a player's row gives it the next connected controller, or none, in the order they
// connected; the player that had it takes this one's, so each controller plays one player.
static void choosePlayer(int port, int delta) {
	SDL_GameController* order[PORTS + 1];
	int count = 0;
	bool empty = false;
	for (int p = 0; p < PORTS; ++p) {
		if (!app.pads[p]) {
			empty = true;
			continue;
		}
		SDL_JoystickID const id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(app.pads[p]));
		int at = count++;
		while (at > 0 && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(order[at - 1])) > id) {
			order[at] = order[at - 1];
			--at;
		}
		order[at] = app.pads[p];
	}
	if (empty) {
		order[count++] = NULL;
	}
	int at = 0;
	for (int i = 0; i < count; ++i) {
		at = order[i] == app.pads[port] ? i : at;
	}
	SDL_GameController* const next = count > 1 ? order[wrap(at, delta ? delta : 1, count)] : app.pads[port];
	for (int p = 0; p < PORTS; ++p) {
		if (p != port && app.pads[p] == next) {
			swapPlayers(port, p);
			return;
		}
	}
}

// A player's port's device: the next the core takes there, given to it at once while a game runs.
static void choosePortDevice(int port, int delta) {
	unsigned count;
	const struct retro_controller_description* const types = corePortDevices((unsigned) port, &count);
	int at = 0;
	for (unsigned i = 0; i < count; ++i) {
		at = types[i].id == settings.portDevices[port] ? (int) i : at;
	}
	settings.portDevices[port] = types[wrap(at, delta ? delta : 1, (int) count)].id;
	settingsWrite();
	if (app.loaded) {
		portDevicesGive();
	}
}

static void playersMenu(void) {
#ifdef __ANDROID__
	const char* const firstAlone = settings.touchControls ? "On-Screen Controls" : "None";
#else
	const char* const firstAlone = "Keyboard";
#endif
	for (int p = 0; p < PORTS; ++p) {
		char label[16];
		snprintf(label, sizeof(label), "Player %d", p + 1);
		addValue(label, app.pads[p] ? playerPadName(p) : p ? "None" : firstAlone, choosePlayer, p);
		helpFor("This player's controller; left and right swap in another. Remembered.");
	}
	bool header = false;
	for (int p = 0; p < PORTS; ++p) {
		unsigned count;
		const struct retro_controller_description* const types = corePortDevices((unsigned) p, &count);
		if (count < 2) {
			continue;
		}
		if (!header) {
			addHeader("Devices");
			header = true;
		}
		const char* name = types[0].desc;
		for (unsigned i = 0; i < count; ++i) {
			name = types[i].id == settings.portDevices[p] ? types[i].desc : name;
		}
		char label[24];
		snprintf(label, sizeof(label), "Player %d Device", p + 1);
		addValue(label, name, choosePortDevice, p);
		helpFor("What this player plays the game with: a controller, a mouse, a light gun or another the core has. Remembered.");
	}
}

static void openControlsPage(int which, int delta) {
	static void (*const pages[])(void) = { padControlsMenu, keyControlsMenu, playersMenu };
	static const char* const titles[] = { "Controller", "Keyboard", "Players" };
	if (!delta) {
		pushMenu(pages[which], titles[which]);
	}
}

static void controlsMenu(void) {
	addItem("Controller...", openControlsPage, 0);
	helpFor("The buttons and hotkeys on a controller, the same for each player's.");
	addItem("Keyboard...", openControlsPage, 1);
	helpFor("The keys and hotkeys on the keyboard, which plays player 1.");
	addItem("Players...", openControlsPage, 2);
	helpFor("Which controller plays each player, here and in netplay, and what each player plays the game with.");
#ifdef __ANDROID__
	addValue("On-Screen Controls", onOff(settings.touchControls), changeSetting, SET_TOUCH);
	helpFor("A controller on the screen, played by touch, there while no other controller is connected.");
#endif
	addValue("Swap A/B and X/Y", onOff(settings.swapFaceButtons), changeSetting, SET_SWAP_FACE_BUTTONS);
	helpFor(APP_HELP_SWAP);
	addValue("Quit Twice", onOff(settings.quitTwice), changeSetting, SET_QUIT_TWICE);
	helpFor("The Quit hotkey quits on a second press within three seconds; the first only asks for it.");
	char hold[16];
	snprintf(hold, sizeof(hold), settings.quitHold == 1 ? "%d Second" : "%d Seconds", settings.quitHold);
	addValue("Quit Hold", settings.quitHold ? hold : "Off", changeSetting, SET_QUIT_HOLD);
	helpFor("How long a controller's Quit hotkey is held to quit, on the second press with Quit Twice. A shorter press goes to the game.");
	addItem("Reset Controls and Hotkeys", resetControls, 0);
	helpFor("Puts every button, key and hotkey back as it first was.");
	items[itemCount - 1].confirm = true;
}

static void appearanceMenu(void) {
	addValue("Accent Color", accents[settings.accent].name, changeSetting, SET_ACCENT);
	helpFor("The color of the title, the headers and the selection.");
	const char* size = "Normal";
	for (int i = 0; i < MENU_SIZES; ++i) {
		size = menuSizes[i].percent == settings.menuSize ? menuSizes[i].name : size;
	}
	addValue("Menu Size", size, changeSetting, SET_MENU_SIZE);
	helpFor("The menus' text and rows, larger for a TV across the room or smaller for more rows.");
	addValue("Menu Background", dims[settings.dim], changeSetting, SET_DIM);
	helpFor("How dark the menus are over the game: Light shows the game most, Dark hides it.");
}

static void foldersMenu(void);

static void openSettingsPage(int which, int delta) {
	static void (*const pages[])(void) = { videoMenu, audioMenu, controlsMenu, gameplayMenu, foldersMenu, appearanceMenu };
	static const char* const titles[] = { "Video", "Audio", "Controls", "Fast-Forward and Rewind", "Saves and Folders", "Appearance" };
	if (!delta) {
		pushMenu(pages[which], titles[which]);
	}
}

static void addSettingsPages(void) {
	addItem("Video...", openSettingsPage, 0);
	helpFor("The window, VSync, scaling, the filter, and the frame rate and messages on screen.");
	addItem("Audio...", openSettingsPage, 1);
	helpFor("The volume, and how long sound waits to play.");
	addItem("Controls...", openSettingsPage, 2);
	helpFor("Buttons and hotkeys for controllers and the keyboard, and Swap A/B and X/Y.");
	addItem("Fast-Forward and Rewind...", openSettingsPage, 3);
	helpFor("Fast-forward's speed, going back in time, and Run-Ahead, which answers the buttons sooner.");
	addItem("Saves and Folders...", openSettingsPage, 4);
	helpFor("Saving a state on exit, and where games, BIOS files, saves, states and screenshots are.");
	addItem("Appearance...", openSettingsPage, 5);
	helpFor("The menus' color and size, and how dark the game is behind them.");
}

// Saves and Folders: where games, BIOS files, saves, states and screenshots are. Each folder's row
// opens its choices: Auto, arqGBA's own, for saves In Game Folder, or a folder typed in.
enum { FOLDER_GAMES, FOLDER_SYSTEMS, FOLDER_BIOS = FOLDER_SYSTEMS + CONSOLES, FOLDER_SAVES, FOLDER_STATES, FOLDER_SHOTS, FOLDERS };
static struct {
	const char* label;
	char* setting;
	// The app's own folder, or NULL; and what Auto is.
	const char* own;
	const char* autoHelp;
	const char* help;
} folders[FOLDERS] = {
	[FOLDER_GAMES] = { "Games", settings.gamesFolder, NULL, NULL, "The folder with your games (ROMs), where Load Game opens." },
	[FOLDER_BIOS] = { "BIOS", settings.biosFolder, ownSystemDirectory, "ROCKNIX's roms/bios on ROCKNIX, " APP_NAME "'s own folder elsewhere.", "Read as each game loads." },
	[FOLDER_SAVES] = { "Saves", settings.saveFolder, ownSaveDirectory, "Beside each game on ROCKNIX, " APP_NAME "'s own folder elsewhere.",
	                   "Games' saves. Applies when a game loads." },
	[FOLDER_STATES] = { "States", settings.stateFolder, ownStateDirectory, "ROCKNIX's roms/savestates on ROCKNIX, " APP_NAME "'s own folder elsewhere.",
	                    "Save states. Applies when a game loads." },
	[FOLDER_SHOTS] = { "Screenshots", settings.shotFolder, ownShotDirectory, "ROCKNIX's roms/screenshots on ROCKNIX, " APP_NAME "'s own folder elsewhere.",
	                   "Screenshots and recordings." },
};
static int folderShown;

// The rows for the Games folder's Auto and the systems' folders, from the systems (app.cmake).
static void foldersFill(void) {
	static char gamesHelp[256], systemHelp[CONSOLES][128];
	size_t at = (size_t) snprintf(gamesHelp, sizeof(gamesHelp), "ROCKNIX's roms, or a roms folder with ");
	for (int i = 0; i < CONSOLES; ++i) {
		const char* const between = i == 0 ? "" : i == CONSOLES - 1 ? " or " : ", ";
		at += (size_t) snprintf(gamesHelp + at, sizeof(gamesHelp) - at, "%s%s", between, consoleKeys[i]);
		snprintf(systemHelp[i], sizeof(systemHelp[i]), "A folder in the Games folder named %s or %s.", consoleKeys[i], consoleNames[i]);
		folders[FOLDER_SYSTEMS + i].label = consoleNames[i];
		folders[FOLDER_SYSTEMS + i].setting = settings.consoleFolders[i];
		folders[FOLDER_SYSTEMS + i].autoHelp = systemHelp[i];
		folders[FOLDER_SYSTEMS + i].help = "Listed first in Load Game.";
	}
	snprintf(gamesHelp + at, sizeof(gamesHelp) - at, " in it.");
	folders[FOLDER_GAMES].autoHelp = gamesHelp;
}

// The folder in use, for the help line; the save folder is the game's.
static const char* folderPath(int which) {
	if (which >= FOLDER_SYSTEMS && which < FOLDER_BIOS) {
		return consoleDirectories[which - FOLDER_SYSTEMS][0] ? consoleDirectories[which - FOLDER_SYSTEMS] : NULL;
	}
	switch (which) {
	case FOLDER_GAMES:
		return gamesDirectory;
	case FOLDER_BIOS:
		return systemDirectory;
	case FOLDER_SAVES:
		return app.loaded ? saveDirectory : NULL;
	case FOLDER_STATES:
		return app.loaded ? stateDirectory : NULL;
	default:
		return shotDirectory;
	}
}

static bool folderTypedIn(int which) {
	const char* const setting = folders[which].setting;
	return setting[0] && strcmp(setting, APP_ID) && strcmp(setting, "beside");
}

static void folderTyped(const char* text) {
	snprintf(folders[folderShown].setting, PATH_SIZE, "%s", text);
	chooseFolders();
	settingsWrite();
}

static void folderPick(int kind, int delta);

#ifdef __ANDROID__
// Android's folder picker (Arq_gba.java), for the folder shown; its answer is polled as the menus draw.
static bool pickerOpen;
static int pickerFolder;

static jclass activityClass(JNIEnv* env) {
	jclass const found = (*env)->FindClass(env, APP_JAVA_PATH "/" APP_JAVA_CLASS);
	if (!found && (*env)->ExceptionCheck(env)) {
		(*env)->ExceptionClear(env);
	}
	return found;
}

static void openPicker(void) {
	JNIEnv* const env = SDL_AndroidGetJNIEnv();
	jclass const activity = env ? activityClass(env) : NULL;
	jmethodID const pick = activity ? (*env)->GetStaticMethodID(env, activity, "pickFolder", "()V") : NULL;
	if (!pick) {
		folderPick(3, 0);
		return;
	}
	(*env)->CallStaticVoidMethod(env, activity, pick);
	(*env)->DeleteLocalRef(env, activity);
	pickerOpen = true;
	pickerFolder = folderShown;
}

void folderPickerPoll(void) {
	if (!pickerOpen) {
		return;
	}
	JNIEnv* const env = SDL_AndroidGetJNIEnv();
	jclass const activity = env ? activityClass(env) : NULL;
	jmethodID const take = activity ? (*env)->GetStaticMethodID(env, activity, "takeFolder", "()Ljava/lang/String;") : NULL;
	jstring const answer = take ? (jstring) (*env)->CallStaticObjectMethod(env, activity, take) : NULL;
	if (activity) {
		(*env)->DeleteLocalRef(env, activity);
	}
	if (!answer) {
		return;
	}
	pickerOpen = false;
	const char* const path = (*env)->GetStringUTFChars(env, answer, NULL);
	// No picker on this device: the folder's typed in instead.
	folderShown = pickerFolder;
	if (!strcmp(path, "?")) {
		folderPick(3, 0);
	} else if (path[0] && access(path, R_OK)) {
		osd("Can't read %s", path);
	} else if (path[0]) {
		snprintf(folders[pickerFolder].setting, PATH_SIZE, "%s", path);
		chooseFolders();
		settingsWrite();
		osd("%s Folder: %s", folders[pickerFolder].label, folderName(path));
	}
	(*env)->ReleaseStringUTFChars(env, answer, path);
	(*env)->DeleteLocalRef(env, answer);
}
#endif

// A choice on a folder's page: 0 Auto, 1 arqGBA's, 3 typed in, 4 from Android's picker, 5 in the game's
// folder (saves).
static void folderPick(int kind, int delta) {
	if (delta) {
		return;
	}
#ifdef __ANDROID__
	if (kind == 4) {
		openPicker();
		return;
	}
#endif
	if (kind == 3) {
		const char* const path = folderPath(folderShown);
		char folderTitle[64];
		snprintf(folderTitle, sizeof(folderTitle), "%s Folder", folders[folderShown].label);
		openEntry(folderTitle, "The folder's full path.", path ? path : folders[folderShown].own, false, folderTyped);
		return;
	}
	const char* const kinds[6] = { "", APP_ID, "", "", "", "beside" };
	snprintf(folders[folderShown].setting, PATH_SIZE, "%s", kinds[kind]);
	chooseFolders();
	settingsWrite();
}

static void folderMenu(void) {
	int const which = folderShown;
	const char* const setting = folders[which].setting;
	bool const typed = folderTypedIn(which);
	static char help[4][PATH_SIZE + 200];
	addChoice("Auto", !setting[0] ? "In Use" : "", folderPick, 0);
	helpFor(folders[which].autoHelp);
	if (folders[which].own) {
		addChoice(APP_NAME "'s", !strcmp(setting, APP_ID) ? "In Use" : "", folderPick, 1);
		snprintf(help[1], sizeof(help[1]), APP_NAME "'s own: %s", folders[which].own);
		helpFor(help[1]);
	}
	if (which == FOLDER_SAVES) {
		addChoice("In Game Folder", !strcmp(setting, "beside") ? "In Use" : "", folderPick, 5);
		helpFor("Each save in its game's folder.");
	}
#ifdef __ANDROID__
	addChoice("Choose a Folder...", typed ? folderName(setting) : "", folderPick, 4);
	snprintf(help[3], sizeof(help[3]), typed ? "In use: %s" : "Any folder, chosen with Android's folder picker.", setting);
#else
	addChoice("Type a Folder...", typed ? folderName(setting) : "", folderPick, 3);
	snprintf(help[3], sizeof(help[3]), typed ? "In use: %s" : "Any folder, typed in.", setting);
#endif
	helpFor(help[3]);
}

static void openFolder(int which, int delta) {
	if (!delta) {
		folderShown = which;
		char title[64];
		snprintf(title, sizeof(title), "%s Folder", folders[which].label);
		pushMenu(folderMenu, title);
	}
}

static void addFolder(int which) {
	const char* const setting = folders[which].setting;
	const char* const path = folderPath(which);
	char label[64], value[NAME_SIZE];
	snprintf(label, sizeof(label), "%s...", folders[which].label);
	if (folderTypedIn(which)) {
		snprintf(value, sizeof(value), "%s", folderName(setting));
	} else if (!strcmp(setting, APP_ID)) {
		snprintf(value, sizeof(value), APP_NAME "'s");
	} else if (!strcmp(setting, "beside")) {
		snprintf(value, sizeof(value), "In Game Folder");
	} else {
		snprintf(value, sizeof(value), path ? "Auto (%s)" : folders[which].own ? "Auto" : "Auto (None)", path ? folderName(path) : "");
	}
	addChoice(label, value, openFolder, which);
	static char help[FOLDERS][PATH_SIZE + 300];
	snprintf(help[which], sizeof(help[which]), "%s%s%s%s", path ? "Now: " : "", path ? path : "", path ? ". " : "", folders[which].help);
	helpFor(help[which]);
}

static void foldersMenu(void) {
	foldersFill();
	if (!noStates()) {
		addHeader("Saves");
		addValue("Auto Save State", onOff(settings.autoState), changeSetting, SET_AUTO_STATE);
		helpFor("Saves a state when the game closes and loads it when the game starts again.");
	}
	addHeader("Game Folders");
	for (int i = FOLDER_GAMES; i < FOLDER_BIOS; ++i) {
		addFolder(i);
	}
	addHeader("Data Folders");
	for (int i = FOLDER_BIOS; i < FOLDERS; ++i) {
		addFolder(i);
	}
}

// Reset All Settings: the settings and the core's options as they first were, but for the RetroAchievements
// login, the netplay name and host, the folders and the recent games.
static void resetConfig(int argument, int delta) {
	(void) argument;
	if (delta) {
		return;
	}
	struct Settings const kept = settings;
	settingsDefaults();
	if (appHooks.settingsDefaults) {
		appHooks.settingsDefaults();
	}
	memcpy(settings.cheevosUser, kept.cheevosUser, sizeof(settings.cheevosUser));
	memcpy(settings.cheevosToken, kept.cheevosToken, sizeof(settings.cheevosToken));
	memcpy(settings.nickname, kept.nickname, sizeof(settings.nickname));
	memcpy(settings.host, kept.host, sizeof(settings.host));
	settings.netPort = kept.netPort;
	memcpy(settings.directory, kept.directory, sizeof(settings.directory));
	memcpy(settings.gamesFolder, kept.gamesFolder, sizeof(settings.gamesFolder));
	memcpy(settings.consoleFolders, kept.consoleFolders, sizeof(settings.consoleFolders));
	memcpy(settings.biosFolder, kept.biosFolder, sizeof(settings.biosFolder));
	memcpy(settings.saveFolder, kept.saveFolder, sizeof(settings.saveFolder));
	memcpy(settings.stateFolder, kept.stateFolder, sizeof(settings.stateFolder));
	memcpy(settings.shotFolder, kept.shotFolder, sizeof(settings.shotFolder));
	for (int i = 0; i < optionCount; ++i) {
		optionSet(&options[i], options[i].defaultValue);
	}
	chooseFolders();
	cheevosSetHardcore(settings.hardcore);
	rewindReset();
	applyWindowSize();
	recreateRenderer();
	refreshShownOptions();
	settingsWrite();
	optionsWrite();
	osd("Settings and emulator options reset");
}

// Netplay.

static void nicknameDone(const char* text) {
	snprintf(settings.nickname, sizeof(settings.nickname), "%s", *text ? text : "Player");
	settingsWrite();
}

// Your Cartridge: Removed starts the core with no game for joining, for a single-pak game.
static bool joinNoCartridge;
// Scan for Local Hosts was chosen: the sessions found are listed below it.
static bool findingHosts;

// The host's address, kept for the next time.
static void joinDone(const char* text) {
	snprintf(settings.host, sizeof(settings.host), "%s", text);
	settingsWrite();
	if (netJoin(text, joinNoCartridge)) {
		uiCloseMenu();
	}
}

static void portDone(const char* text) {
	int const port = atoi(text);
	if (port < 1 || port > 65535) {
		osd("A port is a number from 1 to 65535");
		return;
	}
	settings.netPort = port;
	settingsWrite();
}

// Netplay's rows: Your Name (0), Create a Host Session (1), Join (3), Disconnect (4), Port (5),
// Your Cartridge (7), Scan for Local Hosts (8), which scans afresh when chosen again, Send My Save
// (9) and Start Save Manager (10).
static void netAction(int which, int delta) {
	if (which == 7) {
		joinNoCartridge = !joinNoCartridge;
		return;
	}
	if (which == 8) {
		if (!delta) {
			netScanStop();
			findingHosts = true;
		}
		return;
	}
	if (delta) {
		return;
	}
	switch (which) {
	case 0:
		openEntry("Your Name", "Shown to the other players.", settings.nickname, false, nicknameDone);
		break;
	case 1:
		if (!app.loaded) {
			osd("Netplay: load a game to host, or Start Save Manager");
		} else if (netHost(NULL)) {
			uiCloseMenu();
		}
		break;
	case 3:
		openEntry("Host Address", "The host's name or IP address, and :port if it isn't the usual one.", settings.host, false, joinDone);
		break;
	case 4:
		netStop();
		break;
	case 9:
		netSendSave();
		break;
	case 10:
		loadNoCartridge();
		break;
	case 5: {
		char port[16];
		snprintf(port, sizeof(port), "%d", settings.netPort);
		openEntry("Port", "A number from 1 to 65535.", port, false, portDone);
		break;
	}
	}
}

// Link Mode and Shared Controls, as Core's Link page shows them, and that page, which the host's
// session follows.
static void addNetplayLink(void) {
	struct Option* const mode = optionFind(APP_ID "_link_mode");
	if (!mode) {
		return;
	}
	addHeader("Link");
	addOption((int) (mode - options));
	struct Option* const shared = optionFind(APP_ID "_shared_controls");
	if (shared) {
		addOption((int) (shared - options));
	}
	// The Link page, when it has more than these.
	bool more = false;
	for (int i = 0; i < optionCount; ++i) {
		struct Option* const o = &options[i];
		more |= o != mode && o != shared && o->visible && o->category && (!strcmp(o->category, "link") || isGroupOf(o->category, "link"));
	}
	for (int c = 0; c < categoryCount && more; ++c) {
		if (!strcmp(categories[c].key, "link")) {
			addItem("More Link Options...", openCategory, c);
			helpFor(categories[c].info);
		}
	}
}

// The core's Saves options: backing up, loading and sending saves, and with no game Save Manager.
static void openSaves(int argument, int delta) {
	(void) argument;
	for (int c = 0; c < categoryCount && !delta; ++c) {
		if (!strcmp(categories[c].key, "saves")) {
			openCategory(c, 0);
		}
	}
}

static void addSaveManager(void) {
	addHeader("Save Manager");
	if (app.noCartridge) {
		addItem("Send and Receive Saves...", openSaves, 0);
		helpFor("Sends a save to the linked device, and says where theirs go.");
	} else {
		addItem("Start Save Manager", netAction, 10);
		items[itemCount - 1].confirm = app.loaded;
		helpFor(app.loaded ? "Closes the game, to send saves between devices."
		                   : "Starts with no game, to send saves between devices.");
	}
}

// A host the Join list found.
static void joinFound(int which, int delta) {
	const struct NetHost* hosts;
	if (delta || which >= netScan(&hosts)) {
		return;
	}
	if ((joinNoCartridge || app.noCartridge) && hosts[which].how != LINK_SEPARATE) {
		osd("Netplay: joining with your cartridge removed needs a host on Link Mode Separate");
		return;
	}
	joinDone(hosts[which].address);
}

// The hosts Scan for Local Hosts found, indented below it, each joined by choosing it.
static void addFoundHosts(void) {
	// Looking only once asked, and while this page shows.
	static Uint32 builtAt;
	findingHosts &= SDL_GetTicks() - builtAt < 1000;
	builtAt = SDL_GetTicks();
	if (!findingHosts) {
		return;
	}
	const struct NetHost* hosts;
	int const count = netScan(&hosts);
	char found[32];
	snprintf(found, sizeof(found), count ? "%d found" : "None yet", count);
	addInfo("Scanning this network...", found);
	asGame();
	for (int i = 0; i < count; ++i) {
		char label[192], value[64];
		snprintf(label, sizeof(label), "%s: %s", hosts[i].nickname, hosts[i].game);
		static const char* const shared[] = { "", ", Everyone", ", Pass Around" };
		snprintf(value, sizeof(value), "Link Mode %s%s, %d/%d", netLinkNames[hosts[i].how], hosts[i].how == LINK_OFF ? shared[hosts[i].shared] : "",
		         hosts[i].players, hosts[i].most);
		addChoice(label, value, joinFound, i);
		asGame();
		helpFor(hosts[i].how == LINK_SEPARATE ? "Joins with your own game, or with Your Cartridge: Removed for a single-pak game."
		                                      : "Joins; your copy of the host's game loads by itself.");
	}
}

// In a session: who plays, each player's name, this device's marked.
static void addPlayers(void) {
	addHeader("Players");
	for (int player = 0; player < 4; ++player) {
		const char* const name = netPlayerName(player);
		if (!name) {
			continue;
		}
		static char labels[4][16], values[4][48];
		snprintf(labels[player], sizeof(labels[player]), "Player %d", player + 1);
		snprintf(values[player], sizeof(values[player]), "%.31s%s", name, netPlayerHere(player) ? " (this device)" : "");
		addInfo(labels[player], values[player]);
	}
}

// Netplay, as RetroArch's: what to do first (host, join, Save Manager, or in a session its players,
// Send My Save and Disconnect), then the settings, which a session takes as it starts.
static void netplayMenu(void) {
	addInfo("Status", netStatus[0] ? netStatus : "Not connected");
	static char address[64];
	if (netMode == NET_HOSTING && netOwnAddress(address)) {
		addInfo("Your Address", address);
		helpFor("What another device types in Join a Host... to join from beyond this network's scan.");
	}
	if (netMode != NET_OFF) {
		addPlayers();
		addHeader("Session");
		if (netCanSendSave()) {
			addItem("Send My Save", netAction, 9);
			items[itemCount - 1].confirm = true;
			helpFor("Puts your save in your console, which restarts.");
		}
		addItem("Disconnect", netAction, 4);
		helpFor(netInHostsGame() ? "Leaves netplay; the host's game carries on, saved only in " APP_NAME "/Remote."
		                         : "Leaves netplay; the game carries on here.");
		if (app.noCartridge) {
			addSaveManager();
		}
		return;
	}
	addHeader("Host");
	addItem("Create a Host Session", netAction, 1);
	helpFor("Hosts the loaded game, linked as Link Mode below says.");
	addHeader("Join");
	addItem("Scan for Local Hosts", netAction, 8);
	helpFor(findingHosts ? "Scans again; the list also updates by itself while it shows."
	                     : "Scans this network for sessions, listed below as they're found.");
	addFoundHosts();
	addChoice("Join a Host...", settings.host, netAction, 3);
	helpFor("The host's name or address, with :port if it isn't the usual one.");
	if (app.noGame) {
		addSaveManager();
	}
	addNetplayLink();
	addHeader("Settings");
	addChoice("Your Name", settings.nickname, netAction, 0);
	helpFor("Shown to the other players.");
	char text[32];
	snprintf(text, sizeof(text), "%d", settings.netPort);
	addChoice("Port", text, netAction, 5);
	helpFor("The network port the host listens on; everyone uses the same one.");
	snprintf(text, sizeof(text), "%d %s", settings.inputDelay, frames(settings.inputDelay));
	addValue("Input Delay", text, changeSetting, SET_INPUT_DELAY);
	helpFor("How long buttons wait in Off and Together; more suits a slow network.");
	if (app.noGame) {
		addValue("Your Cartridge", joinNoCartridge ? "Removed" : "Inserted", netAction, 7);
		helpFor("Removed: joins with no game, for a single-pak game. Needs Link Mode Separate.");
	}
	// A joining device's own choice for when the session ends.
	for (int i = 0; i < optionCount; ++i) {
		if (!strcmp(options[i].key, APP_ID "_keep_progress")) {
			addOption(i);
		}
	}
}

static void openNetplay(int argument, int delta) {
	(void) argument;
	if (!delta) {
		pushMenu(netplayMenu, "Netplay");
	}
}

// Achievements.

static char loginUser[64];

static void passwordDone(const char* text) {
	cheevosLogin(loginUser, text);
}

// Logging in asks for the user name, then the password; cheevos.c keeps the token, not the password.
static void userDone(const char* text) {
	snprintf(loginUser, sizeof(loginUser), "%s", text);
	openEntry("RetroAchievements Password", "Sent only to retroachievements.org; only a token is kept.", "", true, passwordDone);
}

static void cheevosAction(int which, int delta) {
	if (delta) {
		return;
	}
	if (which == 0) {
		openEntry("RetroAchievements User Name", NULL, settings.cheevosUser, false, userDone);
	} else {
		cheevosLogout();
	}
}

static void cheevosMenu(void) {
	addInfo("Status", cheevosStatus());
	if (settings.cheevosToken[0]) {
		addItem("Log Out", cheevosAction, 1);
		helpFor("Forgets your RetroAchievements login on this device.");
	} else {
		addItem("Log In...", cheevosAction, 0);
		helpFor("Your RetroAchievements name and password; only a token is kept.");
	}
	addValue("Hardcore Mode", onOff(settings.hardcore), changeSetting, SET_HARDCORE);
	helpFor("Achievements as hardcore: no states, cheats, rewind or run-ahead. Restarts the game.");
	static char lines[400][160];
	int const n = cheevosList(lines, 400);
	if (n) {
		addHeader("This Game");
	}
	for (int i = 0; i < n; ++i) {
		addInfo(lines[i], "");
	}
}

static void openCheevos(int argument, int delta) {
	(void) argument;
	if (!delta) {
		pushMenu(cheevosMenu, "Achievements");
	}
}

// Screenshot (0), recording (1) and Quit (2).
static void misc(int which, int delta) {
	if (delta) {
		return;
	}
	if (which == 0) {
		takeScreenshot();
	} else if (which == 1) {
		recordToggle();
	} else {
		app.running = false;
	}
	uiCloseMenu();
}

static void recentChoose(int index, int delta) {
	if (!delta && index < recentCount && loadGame(recentGames[index])) {
		uiCloseMenu();
	}
}

// A recent game's row: its name without the extension, and the folder it's in.
static void addRecent(int index) {
	const char* path = recentGames[index];
	const char* slash = strrchr(path, '/');
	char name[NAME_SIZE], folder[NAME_SIZE] = "";
	snprintf(name, sizeof(name), "%s", slash ? slash + 1 : path);
	char* dot = strrchr(name, '.');
	if (dot && dot != name) {
		*dot = '\0';
	}
	// The folder's own name, not its path.
	if (slash && slash != path) {
		int const length = (int) (slash - path);
		const char* start = path + length;
		while (start > path && start[-1] != '/') {
			--start;
		}
		snprintf(folder, sizeof(folder), "%.*s", (int) (path + length - start), start);
	}
	addChoice(name, folder, recentChoose, index);
	asGame();
}

static void recentMenu(void) {
	for (int i = 0; i < recentCount; ++i) {
		addRecent(i);
	}
}

static void openRecent(int argument, int delta) {
	(void) argument;
	if (!delta) {
		pushMenu(recentMenu, "Recent Games");
	}
}

// The tabs.

// General: the games, then the settings. Without a game, the five most recent games first.
static void generalTab(void) {
	if (!app.loaded && recentCount) {
		addHeader("Recent Games");
		for (int i = 0; i < recentCount && i < 5; ++i) {
			addRecent(i);
		}
		if (recentCount > 5) {
			addItem("More Recent Games...", openRecent, 0);
			helpFor("Every game played lately.");
		}
	} else if (recentCount) {
		addItem("Recent Games...", openRecent, 0);
		helpFor("The games played lately, newest first.");
	}
	addItem("Load Game...", openBrowser, 0);
	helpFor("Finds a game in your folders; zip and 7z archives open too.");
	addTogether();
	addHeader("Settings");
	addSettingsPages();
	addItem("Reset All Settings", resetConfig, 0);
	items[itemCount - 1].confirm = true;
	helpFor("Puts every setting back; your login, name, folders and recent games stay.");
	addItem("Quit", misc, 2);
	items[itemCount - 1].confirm = app.loaded;
	helpFor("Closes " APP_NAME "; the game's save is written first.");
}

// Game: the game loaded, its states and cheats, and closing it.
// Keep Settings for This Game (1) and Use Shared Settings Again (0).
static void ownSettings(int keep, int delta) {
	if (!delta) {
		gameSettingsKeep(keep);
		osd(keep ? "This game keeps its own options and controls" : "Back to the shared options and controls");
	}
}

static void gameTab(void) {
	char text[32];
	if (!app.loaded) {
		addInfo("No game loaded", "");
		addItem("Load Game...", openBrowser, 0);
		helpFor("Finds a game in your folders; zip and 7z archives open too.");
		return;
	}
	addHeader(app.gameName);
	asGame();
	addItem("Resume", resume, 0);
	helpFor("Back to the game.");
	if (app.states) {
		snprintf(text, sizeof(text), stateExists(app.slot) ? "%d" : "%d \xC2\xB7 Empty", app.slot);
		addValue("State Slot", text, stateSlot, 0);
		asState();
		helpFor("The slot Save State and Load State use, 0 to 99.");
		addItem("Save State", stateItem, 0);
		asState();
		helpFor("Saves the game as it is now in the slot.");
		addItem("Load State", stateItem, 1);
		asState();
		helpFor("Goes back to the state in the slot. Undo Load State brings back what you had.");
	}
	if (canUndoLoad()) {
		addItem("Undo Load State", undoLoad, 0);
		helpFor("Goes back to the game as it was before the last state loaded.");
	}
	if (haveDiscs) {
		static char discRow[NAME_SIZE];
		snprintf(discRow, sizeof(discRow), "%s...", appHooks.discMenu ? appHooks.discMenu : "Discs");
		addItem(discRow, openDiscs, 0);
		helpFor("Which is in, taking it out, and adding a file as a new one.");
	}
	addItem("Cheats...", openCheats, 0);
	helpFor("This game's cheats: add codes, load RetroArch cheat files, turn them on or off.");
	addItem("Saves...", openSaves, 0);
	helpFor("Backs up and loads saves; with no game, Save Manager sends and receives them.");
	if (gameSettingsOwn()) {
		addItem("Use Shared Settings Again", ownSettings, 0);
		items[itemCount - 1].confirm = true;
		helpFor("This game has its own core options and controls; this deletes them, and it goes back to the ones all games share.");
	} else {
		addItem("Keep Settings for This Game", ownSettings, 1);
		helpFor("From now on this game has its own core options and controls: what you change while it runs is for it alone.");
	}
	addItem("Restart", restart, 0);
	items[itemCount - 1].confirm = true;
	helpFor("Starts the game again from the beginning; the game's own save is kept.");
	addItem("Take Screenshot", misc, 0);
	helpFor("Saves the game's picture as it is now, in the screenshots folder.");
	addItem(recording() ? "Stop Recording" : "Start Recording", misc, 1);
	helpFor("Records the game's picture and sound to a video in the screenshots folder.");
	addItem("Close Game", closeGame, 0);
	items[itemCount - 1].confirm = true;
	helpFor("Ends the game, writing its save, and goes back to General.");
}

// Extras: netplay and RetroAchievements.
static void extrasTab(void) {
	if (!noStates() && !loadedTogether()) {
		addItem("Netplay...", openNetplay, 0);
		helpFor("Playing with other devices over the network: hosting, joining, and the link.");
	}
	addItem("Achievements...", openCheevos, 0);
	helpFor("RetroAchievements: log in, hardcore mode, and this game's achievements.");
	if (appHooks.extrasRows) {
		appHooks.extrasRows();
	}
}

const char* const tabNames[TABS] = { "General", "Game", "Core", "Extras" };
void (*const tabBuilds[TABS])(void) = { generalTab, gameTab, coreOptionsMenu, extrasTab };

// Opens the menus where they were left, the game list back in the games folder.
void uiOpenMenu(void) {
	if (app.menuOpen) {
		return;
	}
	app.menuOpen = true;
	recentCount = recentList(recentGames, RECENT_MAX);
	// Where the menus were left, the first time General; a game list, left by loading a game, back to
	// its tab.
	if (!depth) {
		showTab(TAB_GENERAL, 0);
	}
	while (depth > 1 && (stack[depth - 1].build == browserMenu || stack[depth - 1].build == recentMenu)) {
		--depth;
	}
	chooseGameFolders();
	snprintf(browserPath, sizeof(browserPath), "%s", gamesDirectory);
	browserFor = BROWSE_GAMES;
}
