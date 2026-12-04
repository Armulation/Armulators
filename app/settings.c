/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The frontend's settings, in ~/.config/arq_gba/frontend.cfg, and the core's options, in
// ~/.config/arq_gba/arq_gba.cfg: lines of key = "value".

#include "frontend.h"
#include "app-hooks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct Settings settings;
struct Option options[OPTIONS_MAX];
int optionCount;
struct Category categories[32];
int categoryCount;
bool optionsChanged;

const char* actionNames[ACTIONS] = {
	"Menu", "Fast-Forward", "Rewind", "Pause", "Save State", "Load State", "Previous Slot", "Next Slot",
	"Screenshot", "Record", "Full Screen", "Restart", "Quit", "Show Frame Rate", "Typing",
};

const char* const buttonNames[KEYS] = { APP_BUTTON_NAMES };

// The names app.cmake's APP_PAD and APP_PAD_ALT give bindings: the face buttons by place, the stick
// directions by stick and way.
enum {
	PADB_NONE = PAD_NONE,
	PADB_SOUTH = SDL_CONTROLLER_BUTTON_A,
	PADB_EAST = SDL_CONTROLLER_BUTTON_B,
	PADB_WEST = SDL_CONTROLLER_BUTTON_X,
	PADB_NORTH = SDL_CONTROLLER_BUTTON_Y,
	PADB_SELECT = SDL_CONTROLLER_BUTTON_BACK,
	PADB_HOME = SDL_CONTROLLER_BUTTON_GUIDE,
	PADB_START = SDL_CONTROLLER_BUTTON_START,
	PADB_L3 = SDL_CONTROLLER_BUTTON_LEFTSTICK,
	PADB_R3 = SDL_CONTROLLER_BUTTON_RIGHTSTICK,
	PADB_L1 = SDL_CONTROLLER_BUTTON_LEFTSHOULDER,
	PADB_R1 = SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
	PADB_UP = SDL_CONTROLLER_BUTTON_DPAD_UP,
	PADB_DOWN = SDL_CONTROLLER_BUTTON_DPAD_DOWN,
	PADB_LEFT = SDL_CONTROLLER_BUTTON_DPAD_LEFT,
	PADB_RIGHT = SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
	PADB_L2 = PAD_LEFT_TRIGGER,
	PADB_R2 = PAD_RIGHT_TRIGGER,
	PADB_LS_UP = PAD_STICK + 2,
	PADB_LS_DOWN = PAD_STICK + 3,
	PADB_LS_LEFT = PAD_STICK,
	PADB_LS_RIGHT = PAD_STICK + 1,
	PADB_RS_UP = PAD_STICK + 6,
	PADB_RS_DOWN = PAD_STICK + 7,
	PADB_RS_LEFT = PAD_STICK + 4,
	PADB_RS_RIGHT = PAD_STICK + 5,
};

// The layout of frontend.cfg's controller bindings: 2 since stick rows are bound to stick directions
// and have alternates; before, a stick row held only a button, now taken as its alternate.
static int padLayout;

// Values read from the files before the core names its options.
static char* savedKeys[OPTIONS_MAX];
static char* savedValues[OPTIONS_MAX];
static int savedCount;

// The settings before the file is read, and what Reset Controls goes back to.
void settingsDefaults(void) {
	memset(&settings, 0, sizeof(settings));
	settings.scale = 3;
	// Full screen unless on a desktop, which names itself; a handheld's session doesn't.
	settings.fullscreen = !getenv("XDG_CURRENT_DESKTOP");
	settings.vsync = true;
	settings.filter = FILTER_SHARP;
	settings.videoDriver = VIDEO_VULKAN;
	settings.showMessages = true;
	settings.touchControls = true;
	settings.quitTwice = true;
	settings.quitHold = 1;
	for (int i = 0; i < PORTS; ++i) {
		settings.portDevices[i] = RETRO_DEVICE_JOYPAD;
	}
	settings.volume = 100;
	settings.latency = 3;
	settings.rewindMegabytes = 64;
	settings.netPort = 55437;
	settings.inputDelay = 1;
	settings.menuSize = 120;
	settings.dim = 1;
	settings.accent = accentDefault();
	snprintf(settings.nickname, sizeof(settings.nickname), "Player");
	static const SDL_Scancode keys[KEYS] = { APP_KEYS };
	// Libretro's A is the right face button and B the bottom one, as on a Game Boy; SDL names them
	// by an Xbox pad's labels.
	static const int pad[BUTTONS] = {
		SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_BACK, SDL_CONTROLLER_BUTTON_START,
		SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_DOWN, SDL_CONTROLLER_BUTTON_DPAD_LEFT,
		SDL_CONTROLLER_BUTTON_DPAD_RIGHT, SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_Y,
		SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, PAD_LEFT_TRIGGER, PAD_RIGHT_TRIGGER,
		SDL_CONTROLLER_BUTTON_LEFTSTICK, SDL_CONTROLLER_BUTTON_RIGHTSTICK,
	};
	static const SDL_Scancode hotkeys[ACTIONS] = {
		SDL_SCANCODE_ESCAPE, SDL_SCANCODE_TAB, SDL_SCANCODE_R, SDL_SCANCODE_P, SDL_SCANCODE_F5, SDL_SCANCODE_F7,
		SDL_SCANCODE_F6, SDL_SCANCODE_F8, SDL_SCANCODE_F12, SDL_SCANCODE_F9, SDL_SCANCODE_F11, SDL_SCANCODE_F2,
		SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_F3, SDL_SCANCODE_INSERT,
	};
	memcpy(settings.keys, keys, sizeof(keys));
	// The stick rows on the sticks themselves, each way on its own direction.
	static const int sticks[STICK_KEYS] = { PADB_LS_UP, PADB_LS_DOWN, PADB_LS_LEFT, PADB_LS_RIGHT, PADB_RS_UP, PADB_RS_DOWN, PADB_RS_LEFT, PADB_RS_RIGHT };
	memcpy(settings.pad, pad, sizeof(pad));
	memcpy(settings.pad + BUTTONS, sticks, sizeof(sticks));
#ifdef APP_PAD_DEFAULTS
	static const int padDefaults[] = { APP_PAD_DEFAULTS };
	memcpy(settings.pad, padDefaults, sizeof(padDefaults) < sizeof(settings.pad) ? sizeof(padDefaults) : sizeof(settings.pad));
#endif
	for (int i = 0; i < KEYS; ++i) {
		settings.padAlt[i] = PAD_NONE;
	}
#ifdef APP_PAD_ALT_DEFAULTS
	static const int altDefaults[] = { APP_PAD_ALT_DEFAULTS };
	memcpy(settings.padAlt, altDefaults, sizeof(altDefaults) < sizeof(settings.padAlt) ? sizeof(altDefaults) : sizeof(settings.padAlt));
#endif
	memcpy(settings.hotkeys, hotkeys, sizeof(hotkeys));
	// ROCKNIX's hotkeys: with the Hotkey, X for the menu, A to pause, Start to quit, R and L to save and
	// load a state, R2 to fast-forward, L2 to rewind and Y for the frame rate; B for a screenshot, as many
	// RetroArch setups have it.
	settings.padHotkey = PAD_AUTO;
	for (int i = 0; i < ACTIONS; ++i) {
		settings.padHotkeys[i] = PAD_NONE;
	}
	settings.padHotkeys[ACT_MENU] = SDL_CONTROLLER_BUTTON_Y;
	settings.padHotkeys[ACT_PAUSE] = SDL_CONTROLLER_BUTTON_B;
	settings.padHotkeys[ACT_QUIT] = SDL_CONTROLLER_BUTTON_START;
	settings.padHotkeys[ACT_SAVE_STATE] = SDL_CONTROLLER_BUTTON_RIGHTSHOULDER;
	settings.padHotkeys[ACT_LOAD_STATE] = SDL_CONTROLLER_BUTTON_LEFTSHOULDER;
	settings.padHotkeys[ACT_FAST_FORWARD] = PAD_RIGHT_TRIGGER;
	settings.padHotkeys[ACT_REWIND] = PAD_LEFT_TRIGGER;
	settings.padHotkeys[ACT_FPS] = SDL_CONTROLLER_BUTTON_X;
	settings.padHotkeys[ACT_SCREENSHOT] = SDL_CONTROLLER_BUTTON_A;
	const char* home = getenv("HOME");
	snprintf(settings.directory, sizeof(settings.directory), "%s", home ? home : "/");
}

// Reads key = "value" lines; # starts a comment. Calls take(key, value) for each.
static void readLines(const char* path, void (*take)(const char* key, const char* value)) {
	FILE* f = fopen(path, "r");
	if (!f) {
		return;
	}
	char line[PATH_SIZE + 256];
	while (fgets(line, sizeof(line), f)) {
		char* key = line + strspn(line, " \t");
		char* equals = strchr(key, '=');
		if (*key == '#' || !equals) {
			continue;
		}
		char* end = equals;
		while (end > key && (end[-1] == ' ' || end[-1] == '\t')) {
			--end;
		}
		*end = '\0';
		char* value = equals + 1 + strspn(equals + 1, " \t");
		if (*value == '"') {
			++value;
			char* close = strrchr(value, '"');
			if (close) {
				*close = '\0';
			}
		} else {
			value[strcspn(value, "\r\n")] = '\0';
		}
		take(key, value);
	}
	fclose(f);
}

// A text setting, cut to fit.
// The system whose folder setting key is, or -1.
static int consoleFolderKey(const char* key) {
	for (int i = 0; i < CONSOLES; ++i) {
		size_t const n = strlen(consoleKeys[i]);
		if (!strncmp(key, consoleKeys[i], n) && !strcmp(key + n, "_folder")) {
			return i;
		}
	}
	return -1;
}

static void copyText(char* out, size_t size, const char* value) {
	snprintf(out, size, "%s", value);
}

// One line of frontend.cfg. Numbers out of range take the nearest allowed, or the default; keys it
// doesn't know are passed over.
static void takeSetting(const char* key, const char* value) {
	int const n = atoi(value);
	bool const yes = !strcmp(value, "true");
	if (appHooks.settingRead && appHooks.settingRead(key, value, n, yes)) {
		return;
	}
	if (!strcmp(key, "scale")) {
		settings.scale = n < 1 ? 1 : n > 8 ? 8 : n;
	} else if (!strcmp(key, "fullscreen")) {
		settings.fullscreen = yes;
	} else if (!strcmp(key, "integer_scale")) {
		settings.integerScale = yes;
	} else if (!strcmp(key, "stretch")) {
		settings.stretch = yes;
	} else if (!strcmp(key, "vsync")) {
		settings.vsync = yes;
	} else if (!strcmp(key, "video_driver")) {
		settings.videoDriver = n >= 0 && n < VIDEO_DRIVERS ? n : VIDEO_VULKAN;
	} else if (!strcmp(key, "filter")) {
		settings.filter = n >= 0 && n < FILTERS ? n : FILTER_SHARP;
	} else if (!strcmp(key, "show_fps")) {
		settings.showFps = yes;
	} else if (!strcmp(key, "volume")) {
		settings.volume = n < 0 ? 0 : n > 100 ? 100 : n;
	} else if (!strcmp(key, "latency")) {
		settings.latency = n < 1 ? 1 : n > 8 ? 8 : n;
	} else if (!strcmp(key, "runahead")) {
		settings.runahead = n < 0 ? 0 : n > 4 ? 4 : n;
	} else if (!strcmp(key, "rewind")) {
		settings.rewind = yes;
	} else if (!strcmp(key, "rewind_megabytes")) {
		settings.rewindMegabytes = n < 16 ? 16 : n > 1024 ? 1024 : n;
	} else if (!strcmp(key, "auto_state")) {
		settings.autoState = yes;
	} else if (!strcmp(key, "nickname")) {
		copyText(settings.nickname, sizeof(settings.nickname), value);
	} else if (!strcmp(key, "netplay_host")) {
		copyText(settings.host, sizeof(settings.host), value);
	} else if (!strcmp(key, "netplay_port")) {
		settings.netPort = n > 0 && n < 65536 ? n : 55437;
	} else if (!strcmp(key, "input_delay")) {
		settings.inputDelay = n < 0 ? 0 : n > 8 ? 8 : n;
	} else if (!strcmp(key, "cheevos_user")) {
		copyText(settings.cheevosUser, sizeof(settings.cheevosUser), value);
	} else if (!strcmp(key, "cheevos_token")) {
		copyText(settings.cheevosToken, sizeof(settings.cheevosToken), value);
	} else if (!strcmp(key, "hardcore")) {
		settings.hardcore = yes;
	} else if (!strcmp(key, "ui_accent")) {
		settings.accent = n >= 0 && n < ACCENTS ? n : accentDefault();
	} else if (!strcmp(key, "ui_menu_size")) {
		settings.menuSize = n < 100 ? 100 : n > 160 ? 160 : n;
	} else if (!strcmp(key, "ui_size")) {
		// Before the sizes moved up a step: the same name's size now.
		settings.menuSize = n < 100 ? 100 : n < 120 ? 120 : n < 140 ? 140 : 160;
	} else if (!strcmp(key, "ui_dim")) {
		settings.dim = n >= 0 && n <= 2 ? n : 1;
	} else if (!strcmp(key, "directory")) {
		copyText(settings.directory, sizeof(settings.directory), value);
	} else if (!strcmp(key, "games_folder")) {
		copyText(settings.gamesFolder, sizeof(settings.gamesFolder), strcmp(value, "auto") ? value : "");
	} else if (consoleFolderKey(key) >= 0) {
		int const console = consoleFolderKey(key);
		copyText(settings.consoleFolders[console], sizeof(settings.consoleFolders[console]), strcmp(value, "auto") ? value : "");
	} else if (!strcmp(key, "bios_folder")) {
		// RetroArch's folders, which the app no longer uses, are Auto.
		copyText(settings.biosFolder, sizeof(settings.biosFolder), strcmp(value, "auto") && strcmp(value, "retroarch") ? value : "");
	} else if (!strcmp(key, "save_folder")) {
		copyText(settings.saveFolder, sizeof(settings.saveFolder), strcmp(value, "auto") && strcmp(value, "retroarch") ? value : "");
	} else if (!strcmp(key, "state_folder")) {
		copyText(settings.stateFolder, sizeof(settings.stateFolder), strcmp(value, "auto") && strcmp(value, "retroarch") ? value : "");
	} else if (!strcmp(key, "screenshot_folder")) {
		copyText(settings.shotFolder, sizeof(settings.shotFolder), strcmp(value, "auto") && strcmp(value, "retroarch") ? value : "");
	} else if (!strcmp(key, "fast_forward")) {
		settings.fastForward = n >= 2 && n <= 12 ? n : 0;
	} else if (!strcmp(key, "show_messages")) {
		settings.showMessages = yes;
	} else if (!strcmp(key, "swap_face_buttons")) {
		settings.swapFaceButtons = yes;
	} else if (!strcmp(key, "quit_twice")) {
		settings.quitTwice = yes;
	} else if (!strcmp(key, "quit_hold")) {
		settings.quitHold = n < 0 ? 0 : n > 5 ? 5 : n;
	} else if (!strncmp(key, "player_pad_", 11) && atoi(key + 11) >= 1 && atoi(key + 11) <= PORTS) {
		copyText(settings.playerPads[atoi(key + 11) - 1], sizeof(settings.playerPads[0]), value);
	} else if (!strncmp(key, "port_device_", 12) && atoi(key + 12) >= 1 && atoi(key + 12) <= PORTS) {
		settings.portDevices[atoi(key + 12) - 1] = (unsigned) n;
	} else if (!strcmp(key, "touch_controls")) {
		settings.touchControls = yes;
	} else if (!strcmp(key, "hotkeypad")) {
		settings.padHotkey = n;
	} else if (!strcmp(key, "pad_layout")) {
		padLayout = n;
	} else if (!strncmp(key, "key_", 4) || !strncmp(key, "pad_", 4) || !strncmp(key, "padalt_", 7) || !strncmp(key, "hotkey_", 7) ||
	           !strncmp(key, "hotkeypad_", 10)) {
		int const index = atoi(strrchr(key, '_') + 1);
		// A controller's bindings for the buttons the app lists; the others keep their defaults.
		bool const listed = index >= 0 && index < (APP_STICK_KEYS ? KEYS : BUTTONS) && buttonNames[index];
		if (!strncmp(key, "key_", 4) && index >= 0 && index < (APP_STICK_KEYS ? KEYS : BUTTONS)) {
			settings.keys[index] = (SDL_Scancode) n;
		} else if (!strncmp(key, "pad_", 4) && listed && index >= BUTTONS && padLayout < 2) {
			// From before stick directions: the button is the alternate, the stick's direction stays.
			settings.padAlt[index] = n;
		} else if (!strncmp(key, "pad_", 4) && listed) {
			settings.pad[index] = n;
		} else if (!strncmp(key, "padalt_", 7) && listed) {
			settings.padAlt[index] = n;
		} else if (!strncmp(key, "hotkey_", 7) && index >= 0 && index < ACTIONS) {
			settings.hotkeys[index] = (SDL_Scancode) n;
		} else if (!strncmp(key, "hotkeypad_", 10) && index >= 0 && index < ACTIONS) {
			settings.padHotkeys[index] = n;
		}
	}
}

#ifdef __ANDROID__
// Android's shared storage, where frontend.cfg is, is open to other apps, so the RetroAchievements
// login is kept in the app's own storage instead.
static void cheevosPath(char path[FILE_SIZE]) {
	const char* const own = SDL_AndroidGetInternalStoragePath();
	snprintf(path, FILE_SIZE, "%s/cheevos.cfg", own ? own : ".");
}
#endif

// This game's settings: its own core options and controls, in games/<game>.cfg, while a game that has
// them runs. The shared ones are kept here meanwhile, and frontend.cfg and the options' file keep them.
static bool gameOwn;
static char gameFile[FILE_SIZE];
static int sharedOptionCount;
static char* sharedOptions[OPTIONS_MAX];
static SDL_Scancode sharedKeys[KEYS];
static int sharedPad[KEYS], sharedPadAlt[KEYS];
static unsigned sharedDevices[PORTS];

static void gameFileWrite(void);

// frontend.cfg, over the defaults.
void settingsRead(void) {
	padLayout = 0;
	char path[FILE_SIZE];
	snprintf(path, sizeof(path), "%s/frontend.cfg", configDirectory);
	readLines(path, takeSetting);
#ifdef __ANDROID__
	cheevosPath(path);
	readLines(path, takeSetting);
#endif
}

// Every setting to frontend.cfg, as the menu changes one.
void settingsWrite(void) {
	char path[FILE_SIZE];
	snprintf(path, sizeof(path), "%s/frontend.cfg", configDirectory);
	FILE* f = fopen(path, "w");
	if (!f) {
		return;
	}
	// It holds the RetroAchievements token: for this user's eyes only.
	fchmod(fileno(f), 0600);
	const char* const no[2] = { "false", "true" };
	fprintf(f, "# " APP_ID "'s own settings; the menu changes them. Keys and buttons are SDL's numbers.\n");
	fprintf(f, "scale = %d\nfullscreen = %s\ninteger_scale = %s\nstretch = %s\nvsync = %s\nfilter = %d\nshow_fps = %s\n", settings.scale,
	        no[settings.fullscreen], no[settings.integerScale], no[settings.stretch], no[settings.vsync], settings.filter, no[settings.showFps]);
	fprintf(f, "video_driver = %d\n", settings.videoDriver);
	if (appHooks.settingsWrite) {
		appHooks.settingsWrite(f);
	}
	fprintf(f, "volume = %d\nlatency = %d\nrunahead = %d\nrewind = %s\nrewind_megabytes = %d\nauto_state = %s\n", settings.volume,
	        settings.latency, settings.runahead, no[settings.rewind], settings.rewindMegabytes, no[settings.autoState]);
	fprintf(f, "nickname = \"%s\"\nnetplay_host = \"%s\"\nnetplay_port = %d\ninput_delay = %d\n", settings.nickname, settings.host,
	        settings.netPort, settings.inputDelay);
#ifdef __ANDROID__
	fprintf(f, "hardcore = %s\n", no[settings.hardcore]);
	char own[FILE_SIZE];
	cheevosPath(own);
	FILE* const login = fopen(own, "w");
	if (login) {
		fchmod(fileno(login), 0600);
		fprintf(login, "cheevos_user = \"%s\"\ncheevos_token = \"%s\"\n", settings.cheevosUser, settings.cheevosToken);
		fclose(login);
	}
#else
	fprintf(f, "cheevos_user = \"%s\"\ncheevos_token = \"%s\"\nhardcore = %s\n", settings.cheevosUser, settings.cheevosToken,
	        no[settings.hardcore]);
#endif
	fprintf(f, "ui_accent = %d\nui_menu_size = %d\nui_dim = %d\n", settings.accent, settings.menuSize, settings.dim);
	fprintf(f, "directory = \"%s\"\nbios_folder = \"%s\"\nsave_folder = \"%s\"\nstate_folder = \"%s\"\nscreenshot_folder = \"%s\"\n",
	        settings.directory, settings.biosFolder[0] ? settings.biosFolder : "auto", settings.saveFolder[0] ? settings.saveFolder : "auto",
	        settings.stateFolder[0] ? settings.stateFolder : "auto", settings.shotFolder[0] ? settings.shotFolder : "auto");
	fprintf(f, "games_folder = \"%s\"\n", settings.gamesFolder[0] ? settings.gamesFolder : "auto");
	for (int i = 0; i < CONSOLES; ++i) {
		fprintf(f, "%s_folder = \"%s\"\n", consoleKeys[i], settings.consoleFolders[i][0] ? settings.consoleFolders[i] : "auto");
	}
	fprintf(f, "fast_forward = %d\nshow_messages = %s\ntouch_controls = %s\nswap_face_buttons = %s\n", settings.fastForward,
	        no[settings.showMessages], no[settings.touchControls], no[settings.swapFaceButtons]);
	fprintf(f, "quit_twice = %s\nquit_hold = %d\n", no[settings.quitTwice], settings.quitHold);
	for (int i = 0; i < PORTS; ++i) {
		fprintf(f, "player_pad_%d = \"%s\"\nport_device_%d = %u\n", i + 1, settings.playerPads[i], i + 1,
		        gameOwn ? sharedDevices[i] : settings.portDevices[i]);
	}
	// The controls (the shared ones while a game has its own).
	const SDL_Scancode* const keys = gameOwn ? sharedKeys : settings.keys;
	const int* const pad = gameOwn ? sharedPad : settings.pad;
	const int* const padAlt = gameOwn ? sharedPadAlt : settings.padAlt;
	fprintf(f, "pad_layout = 2\n");
	for (int i = 0; i < (APP_STICK_KEYS ? KEYS : BUTTONS); ++i) {
		fprintf(f, "key_%d = %d\npad_%d = %d\npadalt_%d = %d\n", i, keys[i], i, pad[i], i, padAlt[i]);
	}
	fprintf(f, "hotkeypad = %d\n", settings.padHotkey);
	for (int i = 0; i < ACTIONS; ++i) {
		fprintf(f, "hotkey_%d = %d\nhotkeypad_%d = %d\n", i, settings.hotkeys[i], i, settings.padHotkeys[i]);
	}
	fclose(f);
	if (gameOwn) {
		gameFileWrite();
	}
}

// The core's options.

// One line of arq_gba.cfg, kept until the core names its options.
static void takeSaved(const char* key, const char* value) {
	if (savedCount < OPTIONS_MAX) {
		savedKeys[savedCount] = strdup(key);
		savedValues[savedCount] = strdup(value);
		++savedCount;
	}
}

// arq_gba.cfg's values, read before the core starts.
void optionsReadSaved(void) {
	char path[FILE_SIZE];
	snprintf(path, sizeof(path), "%s/" APP_ID ".cfg", configDirectory);
	readLines(path, takeSaved);
}

// An option's shared value kept aside: as it was before this game's own, or for one defined since, as
// the file had it, else its default.
static const char* keptValue(int i) {
	if (i < sharedOptionCount) {
		return sharedOptions[i];
	}
	for (int s = 0; s < savedCount; ++s) {
		if (!strcmp(savedKeys[s], options[i].key)) {
			return savedValues[s];
		}
	}
	return options[i].defaultValue;
}

// An option's shared value: the one kept aside while this game has its own, else its value.
static const char* sharedValue(int i) {
	return gameOwn ? keptValue(i) : options[i].value;
}

// The core's options to arq_gba.cfg, each with its name, values and default in a comment above it.
void optionsWrite(void) {
	if (!optionCount) {
		return;
	}
	char path[FILE_SIZE];
	snprintf(path, sizeof(path), "%s/" APP_ID ".cfg", configDirectory);
	FILE* f = fopen(path, "w");
	if (!f) {
		return;
	}
	fprintf(f, "# " APP_NAME "'s options: the menu's Core tab changes them, or edit each line's value, one of those\n# listed above it.\n\n");
	for (int i = 0; i < optionCount; ++i) {
		struct Option* o = &options[i];
		fprintf(f, "# %s:", o->description ? o->description : o->key);
		for (int v = 0; v < o->valueCount; ++v) {
			fprintf(f, "%s \"%s\"", v ? "," : "", o->values[v]);
		}
		fprintf(f, " (default \"%s\")\n%s = \"%s\"\n\n", o->defaultValue, o->key, sharedValue(i));
	}
	fclose(f);
	if (gameOwn) {
		gameFileWrite();
	}
}

// This game's file: every core option, then the controls.
static void gameFileWrite(void) {
	FILE* f = fopen(gameFile, "w");
	if (!f) {
		return;
	}
	fprintf(f, "# This game's own core options and controls; the Game tab's Use Shared Settings Again deletes them.\n");
	for (int i = 0; i < optionCount; ++i) {
		fprintf(f, "%s = \"%s\"\n", options[i].key, options[i].value);
	}
	fprintf(f, "pad_layout = 2\n");
	for (int i = 0; i < (APP_STICK_KEYS ? KEYS : BUTTONS); ++i) {
		fprintf(f, "key_%d = %d\npad_%d = %d\npadalt_%d = %d\n", i, settings.keys[i], i, settings.pad[i], i, settings.padAlt[i]);
	}
	for (int i = 0; i < PORTS; ++i) {
		fprintf(f, "port_device_%d = %u\n", i + 1, settings.portDevices[i]);
	}
	fclose(f);
}

// The shared options and controls kept aside, or put back.
static void keepShared(void) {
	sharedOptionCount = optionCount;
	for (int i = 0; i < optionCount; ++i) {
		sharedOptions[i] = strdup(options[i].value);
	}
	memcpy(sharedKeys, settings.keys, sizeof(sharedKeys));
	memcpy(sharedPad, settings.pad, sizeof(sharedPad));
	memcpy(sharedPadAlt, settings.padAlt, sizeof(sharedPadAlt));
	memcpy(sharedDevices, settings.portDevices, sizeof(sharedDevices));
}

static void putBackShared(void) {
	for (int i = 0; i < optionCount; ++i) {
		optionSet(&options[i], keptValue(i));
	}
	for (int i = 0; i < sharedOptionCount; ++i) {
		free(sharedOptions[i]);
	}
	sharedOptionCount = 0;
	memcpy(settings.keys, sharedKeys, sizeof(sharedKeys));
	memcpy(settings.pad, sharedPad, sizeof(sharedPad));
	memcpy(settings.padAlt, sharedPadAlt, sizeof(sharedPadAlt));
	memcpy(settings.portDevices, sharedDevices, sizeof(sharedDevices));
}

// A line of a game's file: a core option, or a control.
static void takeGameLine(const char* key, const char* value) {
	struct Option* const o = optionFind(key);
	if (o) {
		optionSet(o, value);
	} else if (!strncmp(key, "key_", 4) || !strncmp(key, "pad_", 4) || !strncmp(key, "padalt_", 7) || !strncmp(key, "port_device_", 12)) {
		takeSetting(key, value);
	}
}

void gameSettingsStart(const char* name) {
	gameSettingsEnd();
	snprintf(gameFile, sizeof(gameFile), "%s/games/%s.cfg", configDirectory, name);
	FILE* const f = fopen(gameFile, "r");
	if (!f) {
		return;
	}
	fclose(f);
	keepShared();
	padLayout = 0;
	readLines(gameFile, takeGameLine);
	gameOwn = true;
}

void gameSettingsEnd(void) {
	if (gameOwn) {
		gameOwn = false;
		putBackShared();
	}
	gameFile[0] = '\0';
}

bool gameSettingsOwn(void) {
	return gameOwn;
}

void gameSettingsKeep(bool keep) {
	if (keep && !gameOwn && gameFile[0]) {
		char folder[FILE_SIZE];
		snprintf(folder, sizeof(folder), "%s/games", configDirectory);
		mkdir(folder, 0755);
		keepShared();
		gameOwn = true;
		gameFileWrite();
	} else if (!keep && gameOwn) {
		remove(gameFile);
		gameOwn = false;
		putBackShared();
		settingsWrite();
		optionsWrite();
	}
}

// A copy of the core's text, which it may not keep; NULL stays NULL.
static char* copyString(const char* s) {
	return s ? strdup(s) : NULL;
}

struct Option* optionFind(const char* key) {
	for (int i = 0; i < optionCount; ++i) {
		if (!strcmp(options[i].key, key)) {
			return &options[i];
		}
	}
	return NULL;
}

// A core option's value; the core is told at its next frame.
void optionSet(struct Option* option, const char* value) {
	if (strcmp(option->value, value)) {
		free(option->value);
		option->value = strdup(value);
		optionsChanged = true;
	}
}

static void optionValues(struct Option* o, const struct retro_core_option_v2_definition* d) {
	for (int v = 0; v < o->valueCount; ++v) {
		free(o->values[v]);
		free(o->labels[v]);
	}
	free(o->values);
	free(o->labels);
	o->valueCount = 0;
	while (o->valueCount < RETRO_NUM_CORE_OPTION_VALUES_MAX && d->values[o->valueCount].value) {
		++o->valueCount;
	}
	o->values = calloc(o->valueCount, sizeof(*o->values));
	o->labels = calloc(o->valueCount, sizeof(*o->labels));
	for (int v = 0; v < o->valueCount; ++v) {
		o->values[v] = strdup(d->values[v].value);
		o->labels[v] = strdup(d->values[v].label ? d->values[v].label : d->values[v].value);
	}
}

// The core's options and their categories, as it defines them, each taking its value from arq_gba.cfg.
// An option defined again takes its new choices.
void optionsDefine(const struct retro_core_options_v2* definitions) {
	for (const struct retro_core_option_v2_category* c = definitions->categories; c && c->key && categoryCount < 32; ++c) {
		bool known = false;
		for (int i = 0; i < categoryCount; ++i) {
			known |= !strcmp(categories[i].key, c->key);
		}
		if (!known) {
			categories[categoryCount].key = strdup(c->key);
			categories[categoryCount].description = copyString(c->desc);
			categories[categoryCount].info = copyString(c->info);
			++categoryCount;
		}
	}
	for (const struct retro_core_option_v2_definition* d = definitions->definitions; d->key; ++d) {
		struct Option* o = optionFind(d->key);
		// Defined again: its choices, which the core fills in as it goes, such as Load Save's.
		if (o) {
			optionValues(o, d);
			continue;
		}
		if (optionCount >= OPTIONS_MAX) {
			break;
		}
		o = &options[optionCount++];
		o->key = strdup(d->key);
		o->description = copyString(d->desc);
		o->info = copyString(d->info);
		o->category = copyString(d->category_key);
		o->visible = true;
		optionValues(o, d);
		o->defaultValue = copyString(d->default_value ? d->default_value : d->values[0].value);
		o->value = copyString(o->defaultValue);
		for (int i = 0; i < savedCount; ++i) {
			if (!strcmp(savedKeys[i], o->key)) {
				free(o->value);
				o->value = strdup(savedValues[i]);
			}
		}
	}
}

// The core shows or hides an option as others change.
void optionsDisplay(const struct retro_core_option_display* display) {
	struct Option* o = display && display->key ? optionFind(display->key) : NULL;
	if (o) {
		o->visible = display->visible;
	}
}

// A key's name, or None for none.
const char* scancodeName(SDL_Scancode code) {
	const char* name = code ? SDL_GetScancodeName(code) : "";
	return *name ? name : "None";
}

// A controller button's name, the face buttons as the controller last pressed has them.
const char* padName(int binding) {
	if (binding >= SDL_CONTROLLER_BUTTON_A && binding <= SDL_CONTROLLER_BUTTON_Y) {
		return faceName(binding);
	}
	static const char* const names[SDL_CONTROLLER_BUTTON_MAX] = {
		[SDL_CONTROLLER_BUTTON_BACK] = "Select",
		[SDL_CONTROLLER_BUTTON_GUIDE] = "Home",
		[SDL_CONTROLLER_BUTTON_START] = "Start",
		[SDL_CONTROLLER_BUTTON_LEFTSTICK] = "Left Stick Press",
		[SDL_CONTROLLER_BUTTON_RIGHTSTICK] = "Right Stick Press",
		[SDL_CONTROLLER_BUTTON_LEFTSHOULDER] = "Left Shoulder",
		[SDL_CONTROLLER_BUTTON_RIGHTSHOULDER] = "Right Shoulder",
		[SDL_CONTROLLER_BUTTON_DPAD_UP] = "D-Pad Up",
		[SDL_CONTROLLER_BUTTON_DPAD_DOWN] = "D-Pad Down",
		[SDL_CONTROLLER_BUTTON_DPAD_LEFT] = "D-Pad Left",
		[SDL_CONTROLLER_BUTTON_DPAD_RIGHT] = "D-Pad Right",
	};
	if (binding == PAD_NONE) {
		return "None";
	}
	if (binding == PAD_LEFT_TRIGGER) {
		return "Left Trigger";
	}
	if (binding == PAD_RIGHT_TRIGGER) {
		return "Right Trigger";
	}
	if (binding >= PAD_STICK && binding < PAD_STICK_END) {
		static const char* const sticks[8] = { "Left Stick Left", "Left Stick Right", "Left Stick Up", "Left Stick Down",
			                                   "Right Stick Left", "Right Stick Right", "Right Stick Up", "Right Stick Down" };
		return sticks[binding - PAD_STICK];
	}
	if (binding >= 0 && binding < SDL_CONTROLLER_BUTTON_MAX && names[binding]) {
		return names[binding];
	}
	const char* name = SDL_GameControllerGetStringForButton((SDL_GameControllerButton) binding);
	return name ? name : "?";
}

// A button's bit in a hotkey: the buttons' own numbers, the triggers the top two.
uint32_t padBit(int binding) {
	if (binding == PAD_LEFT_TRIGGER || binding == PAD_RIGHT_TRIGGER) {
		return 1u << (binding == PAD_LEFT_TRIGGER ? 30 : 31);
	}
	return binding >= 0 && binding < SDL_CONTROLLER_BUTTON_MAX ? 1u << binding : 0;
}

// The Hotkey as the menu lists it.
const char* padHotkeyName(void) {
#ifdef __ANDROID__
	return settings.padHotkey == PAD_AUTO ? "Auto (Select)" : padName(settings.padHotkey);
#else
	return settings.padHotkey == PAD_AUTO ? "Auto (Home or Select)" : padName(settings.padHotkey);
#endif
}

// Recent games.

static void recentPath(char out[FILE_SIZE]) {
	snprintf(out, FILE_SIZE, "%s/recent.txt", configDirectory);
}

// The recent games, newest first, up to max.
int recentList(char (*out)[PATH_SIZE], int max) {
	char path[FILE_SIZE];
	recentPath(path);
	FILE* f = fopen(path, "r");
	if (!f) {
		return 0;
	}
	int n = 0;
	while (n < max && fgets(out[n], PATH_SIZE, f)) {
		out[n][strcspn(out[n], "\r\n")] = '\0';
		n += out[n][0] != '\0';
	}
	fclose(f);
	return n;
}

// Puts game first in the recent games, once.
void recentAdd(const char* game) {
	static char kept[RECENT_MAX][PATH_SIZE];
	int const n = recentList(kept, RECENT_MAX);
	char path[FILE_SIZE];
	recentPath(path);
	FILE* f = fopen(path, "w");
	if (!f) {
		return;
	}
	fprintf(f, "%s\n", game);
	for (int i = 0, written = 1; i < n && written < RECENT_MAX; ++i) {
		if (strcmp(kept[i], game)) {
			fprintf(f, "%s\n", kept[i]);
			++written;
		}
	}
	fclose(f);
}
