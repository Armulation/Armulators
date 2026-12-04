/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// arq_gba: the libretro core linked into an SDL2 program, with a window, sound, the keyboard, game
// controllers and the mouse. A game is named on the command line, dropped on the window or picked
// from the menu.

#include "frontend.h"

#include "draw.h"
#include "app-hooks.h"
#include "migrate.h"
#include "patch.h"

#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <file/archive_file.h>
#include <file/file_path.h>
#include <lists/string_list.h>

struct App app = { .format = RETRO_PIXEL_FORMAT_0RGB1555, .avEnable = RETRO_AV_ENABLE_VIDEO | RETRO_AV_ENABLE_AUDIO, .slot = 0, .frameRate = FRAME_RATE, .soundRate = AUDIO_RATE };
static enum retro_pixel_format softwareFormat = RETRO_PIXEL_FORMAT_0RGB1555;

static void pictureFormat(enum retro_pixel_format format) {
	if (app.format == format) return;
	app.format = format;
	app.gameWidth = 0;
}

static void setSoftwareFormat(enum retro_pixel_format format) {
	softwareFormat = format;
	pictureFormat(format);
}

char configDirectory[PATH_SIZE];
char systemDirectory[PATH_SIZE];
char gamesDirectory[PATH_SIZE];
char consoleDirectories[CONSOLES][PATH_SIZE];
const char* const consoleNames[CONSOLES] = { APP_SYSTEM_NAMES };
const char* const consoleKeys[CONSOLES] = { APP_SYSTEM_KEYS };
char ownSystemDirectory[PATH_SIZE];
char saveDirectory[PATH_SIZE];
char ownSaveDirectory[PATH_SIZE];
char stateDirectory[PATH_SIZE];
char ownStateDirectory[PATH_SIZE];
char shotDirectory[PATH_SIZE];
char ownShotDirectory[PATH_SIZE];
char cheatDirectory[PATH_SIZE];

static SDL_AudioDeviceID audio;
static int audioRate = AUDIO_RATE;
static unsigned bytesPerFrame;
// The resampler's place: how far into the next frame's sound its next sample falls (from -1, the
// last frame's last sample), and that sample.
static double soundPhase;
// How much faster than its own rate the game runs while its frames are locked to the screen's
// refreshes (60 Hz for a 59.73 Hz game: 1.0046), which its sound is resampled for; 1 otherwise.
static double gameSpeed = 1;
static int16_t soundLast[2];

// The sound device, at rate: stereo, the system converting to its own rate if it has to. Without
// one the game runs silent.
static void openAudio(int rate) {
	if (audio) {
		SDL_CloseAudioDevice(audio);
	}
	SDL_AudioSpec want = { .freq = rate, .format = AUDIO_S16SYS, .channels = 2, .samples = 512 }, have;
	audio = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
	audioRate = rate;
	soundPhase = 0;
	memset(soundLast, 0, sizeof(soundLast));
	if (audio) {
		SDL_PauseAudioDevice(audio, 0);
	} else {
		fprintf(stderr, APP_ID ": no sound: %s\n", SDL_GetError());
	}
}

// The core's frame and sound rates, and the sound a frame queues. The device runs at the core's
// rate, so the sound is only stretched to follow the screen.
static void takeTiming(const struct retro_system_timing* timing) {
	app.frameRate = timing->fps > 0 ? timing->fps : FRAME_RATE;
	app.soundRate = timing->sample_rate > 0 ? timing->sample_rate : AUDIO_RATE;
	int const rate = (int) lround(app.soundRate);
	if (audio && rate != audioRate) {
		openAudio(rate);
	}
	bytesPerFrame = (unsigned) (audioRate / app.frameRate) * 4;
}

static bool takeAvInfo(const struct retro_system_av_info* info) {
	if (!info || !hwResize(&info->geometry)) return false;
	app.geometry = info->geometry;
	takeTiming(&info->timing);
	return true;
}
// A frame's sound, gathered as the core gives it, then sent on at the frame's end.
static int16_t frameSound[2 * 4096];
static size_t frameSoundCount;
static uint16_t rumbleStrength[PORTS][2];
static bool coreFastForward;
// A save's memory as last written, to write it only when it changes: the game's save and its clock's,
// or each memory of the files loaded together.
enum { SAVES = 8 };
static uint8_t* writtenSave[SAVES];
static size_t writtenSize[SAVES];
// The devices the core takes in each port (libretro's controller info), NULL when it names none.
static const struct retro_controller_info* controllerInfo;
// The files loaded together (a subsystem of the core's), each one's name for its saves and its data;
// loadedWith is NULL for a game on its own.
static const struct retro_subsystem_info* subsystems;
static const struct retro_subsystem_info* loadedWith;
static char loadedNames[TOGETHER][NAME_SIZE];
static void* loadedData[TOGETHER];

// path and each folder above it, as mkdir -p makes them.
static void makeDirectories(const char* path) {
	char partial[PATH_SIZE];
	snprintf(partial, sizeof(partial), "%s", path);
	for (char* p = partial + 1; *p; ++p) {
		if (*p == '/') {
			*p = '\0';
			mkdir(partial, 0755);
			*p = '/';
		}
	}
	mkdir(partial, 0755);
}

// arq_gba's folder under the XDG base directory xdg names, or under fallback in the home folder.
static void dataDirectory(char* out, const char* xdg, const char* fallback, const char* leaf) {
	const char* base = getenv(xdg);
	if (base && *base) {
		snprintf(out, PATH_SIZE, "%s/" APP_ID "%s", base, leaf);
	} else {
		snprintf(out, PATH_SIZE, "%s/%s/" APP_ID "%s", getenv("HOME") ? getenv("HOME") : ".", fallback, leaf);
	}
	makeDirectories(out);
}

static bool isFolder(const char* path) {
	struct stat st;
	return path[0] && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

// Whether this is ROCKNIX, whose standalone emulators keep BIOS files in roms/bios, saves beside the
// games, states in roms/savestates by console and screenshots in roms/screenshots.
static bool onRocknix(void) {
	return isFolder("/storage/roms");
}

// One of the Folders: Auto (setting ""), ROCKNIX's on ROCKNIX and the app's own elsewhere; the app's
// own (APP_ID); or the folder typed in. Made if it's written to and isn't there.
static void chooseFolder(char out[PATH_SIZE], const char* setting, const char* own, const char* rocknix, bool written) {
	bool const automatic = !setting[0];
	snprintf(out, PATH_SIZE, "%s", automatic && rocknix && onRocknix() ? rocknix : automatic || !strcmp(setting, APP_ID) ? own : setting);
	if (written) {
		makeDirectories(out);
	}
}

// A folder in parent named one of names, any case, the first name found first.
static bool findFolder(char out[PATH_SIZE], const char* parent, const char* const* names) {
	DIR* const dir = opendir(parent);
	bool found = false;
	for (const char* const* name = names; dir && *name && !found; ++name) {
		struct dirent* e;
		rewinddir(dir);
		while (!found && (e = readdir(dir))) {
			if (!strcasecmp(e->d_name, *name)) {
				snprintf(out, PATH_SIZE, "%s/%s", parent, e->d_name);
				found = isFolder(out);
			}
		}
	}
	if (dir) {
		closedir(dir);
	}
	return found;
}

// Each system's folder names: its key and the names app.cmake gives, up to six.
static const char* const consoleFolderNames[CONSOLES][8] = { APP_SYSTEM_FOLDERS };

static bool holdsConsoles(const char* folder) {
	char found[PATH_SIZE];
	for (int i = 0; i < CONSOLES; ++i) {
		if (findFolder(found, folder, consoleFolderNames[i])) {
			return true;
		}
	}
	return false;
}

// A roms folder holding a console's folder in base, or in its games-internal or games-external, as
// ROCKNIX lays out a card.
static bool gamesIn(char out[PATH_SIZE], const char* base) {
	static const char* const roms[] = { "roms", NULL };
	static const char* const parts[] = { "", "/games-internal", "/games-external" };
	for (int i = 0; i < 3; ++i) {
		char at[PATH_SIZE];
		snprintf(at, sizeof(at), "%s%s", base, parts[i]);
		if (findFolder(out, at, roms) && holdsConsoles(out)) {
			return true;
		}
	}
	return false;
}

// The Games folder: Auto is ROCKNIX's roms, a roms folder with a console's folder in it in the home
// folder (Android's shared storage) or on a card, the folder above the last game's if that's a
// console's, else the last game's folder. Each console's: Auto is a folder in it named for the
// console, if there is one.
static void tellSaveFolders(void);

void chooseGameFolders(void) {
	const char* const home = getenv("HOME") ? getenv("HOME") : ".";
	bool found = settings.gamesFolder[0];
	snprintf(gamesDirectory, PATH_SIZE, "%s", settings.gamesFolder);
	if (!found && isFolder("/storage/roms")) {
		snprintf(gamesDirectory, PATH_SIZE, "/storage/roms");
		found = true;
	}
	found = found || gamesIn(gamesDirectory, home);
#ifdef __ANDROID__
	DIR* const cards = found ? NULL : opendir("/storage");
	struct dirent* e;
	while (cards && !found && (e = readdir(cards))) {
		char card[PATH_SIZE];
		snprintf(card, sizeof(card), "/storage/%s", e->d_name);
		found = e->d_name[0] != '.' && strcmp(e->d_name, "emulated") && strcmp(e->d_name, "self") && gamesIn(gamesDirectory, card);
	}
	if (cards) {
		closedir(cards);
	}
#endif
	if (!found) {
		snprintf(gamesDirectory, PATH_SIZE, "%s", settings.directory);
		char* const slash = strrchr(gamesDirectory, '/');
		bool console = false;
		for (int i = 0; slash && i < CONSOLES; ++i) {
			for (const char* const* name = consoleFolderNames[i]; *name; ++name) {
				console |= !strcasecmp(slash + 1, *name);
			}
		}
		if (console && slash != gamesDirectory) {
			*slash = '\0';
		}
	}
	for (int i = 0; i < CONSOLES; ++i) {
		snprintf(consoleDirectories[i], PATH_SIZE, "%s", settings.consoleFolders[i]);
		if (!consoleDirectories[i][0] && !findFolder(consoleDirectories[i], gamesDirectory, consoleFolderNames[i])) {
			consoleDirectories[i][0] = '\0';
		}
	}
	tellSaveFolders();
}

// Saves kept in each game's folder: In Game Folder, or Auto on ROCKNIX.
static bool savesBesideGames(void) {
	return !strcmp(settings.saveFolder, "beside") || (!settings.saveFolder[0] && onRocknix());
}

// Save Manager's folders, from the app's own settings, as retroarch.cfg's are in RetroArch: arqGBA's
// save folder and a typed one, and the game folders, first when saves are kept in each game's folder.
static void tellSaveFolders(void) {
	const char* const chosen = settings.saveFolder;
	bool const typed = chosen[0] && strcmp(chosen, APP_ID) && strcmp(chosen, "beside");
	const char* saves[2];
	const char* games[1 + CONSOLES];
	int saveCount = 0, gameCount = 0;
	saves[saveCount++] = ownSaveDirectory;
	if (typed) {
		saves[saveCount++] = chosen;
	}
	if (gamesDirectory[0]) {
		games[gameCount++] = gamesDirectory;
	}
	for (int c = 0; c < CONSOLES; ++c) {
		if (consoleDirectories[c][0]) {
			games[gameCount++] = consoleDirectories[c];
		}
	}
	if (appHooks.saveManagerFolders) {
		appHooks.saveManagerFolders(saves, saveCount, games, gameCount, savesBesideGames());
	}
}

// The BIOS and screenshot folders, as the Folders say; the core reads the BIOS folder as each game
// loads.
void chooseFolders(void) {
	chooseFolder(systemDirectory, settings.biosFolder, ownSystemDirectory, "/storage/roms/bios", false);
	chooseFolder(shotDirectory, settings.shotFolder, ownShotDirectory, "/storage/roms/screenshots", true);
	chooseGameFolders();
}

// The save and state folders for the game at path, as it loads, so a change can't put the running
// game's save over another: its own folder for saves kept beside the games; ROCKNIX's savestates
// folder named for the game's folder, as gba.
static void chooseGameDataFolders(const char* path) {
	char gameFolder[PATH_SIZE], states[PATH_SIZE];
	snprintf(gameFolder, sizeof(gameFolder), "%s", path);
	char* const slash = strrchr(gameFolder, '/');
	if (slash) {
		*slash = '\0';
	} else {
		snprintf(gameFolder, sizeof(gameFolder), ".");
	}
	const char* const console = strrchr(gameFolder, '/') ? strrchr(gameFolder, '/') + 1 : gameFolder;
	snprintf(states, sizeof(states), "/storage/roms/savestates/%s", console);
	if (savesBesideGames()) {
		snprintf(saveDirectory, PATH_SIZE, "%s", gameFolder);
	} else {
		chooseFolder(saveDirectory, settings.saveFolder, ownSaveDirectory, NULL, true);
	}
	chooseFolder(stateDirectory, settings.stateFolder, ownStateDirectory, states, true);
}

// The core's log, to stderr.
static void logMessage(enum retro_log_level level, const char* format, ...) {
	(void) level;
	va_list args;
	va_start(args, format);
	vfprintf(stderr, format, args);
	va_end(args);
}

// The core's calls back.

// The core sets each motor's strength; SDL takes both at once, kept on until changed.
static bool setRumble(unsigned port, enum retro_rumble_effect effect, uint16_t strength) {
	if (port >= PORTS || !app.pads[port]) {
		return false;
	}
	rumbleStrength[port][effect == RETRO_RUMBLE_STRONG ? 0 : 1] = strength;
	SDL_GameControllerRumble(app.pads[port], rumbleStrength[port][0], rumbleStrength[port][1], 10000);
	return true;
}

// The motion sensors for the core: nothing reads in netplay, where the other devices couldn't feel
// them.
static bool setSensorState(unsigned port, enum retro_sensor_action action, unsigned rate) {
	(void) rate;
	return !port && action <= RETRO_SENSOR_GYROSCOPE_DISABLE && motionWant(action / 2, MOTION_FOR_CORE, !(action & 1));
}

static float getSensorInput(unsigned port, unsigned id) {
	float v[3];
	return !port && id <= RETRO_SENSOR_GYROSCOPE_Z && !netRunning() && motionRead(id / 3, v) ? v[id % 3] : 0;
}

// The core's way to show and hide its options again for their values.
static retro_core_options_update_display_callback_t updateShown;

// Has the core show and hide its options again after one changes.
void refreshShownOptions(void) {
	if (updateShown && app.loaded) {
		updateShown();
	}
}

struct retro_disk_control_ext_callback discs;
bool haveDiscs;

void discInsert(unsigned index) {
	if (!haveDiscs || index >= discs.get_num_images()) {
		return;
	}
	discs.set_eject_state(true);
	discs.set_image_index(index);
	discs.set_eject_state(false);
}

bool discAdd(const char* path) {
	if (!haveDiscs || !discs.add_image_index || !discs.replace_image_index) {
		return false;
	}
	discs.set_eject_state(true);
	if (!discs.add_image_index()) {
		discs.set_eject_state(false);
		osd("No room for another");
		return false;
	}
	unsigned const index = discs.get_num_images() - 1;
	struct retro_game_info info = { path, NULL, 0, NULL };
	if (!discs.replace_image_index(index, &info)) {
		discs.replace_image_index(index, NULL);
		discs.set_eject_state(false);
		osd("Can't use that file");
		return false;
	}
	discs.set_image_index(index);
	discs.set_eject_state(false);
	return true;
}

// What the core asks of the frontend: its options, folders, pixel format, logging, rumble, discs, the
// link cable's netpacket interface, and whether this frame is shown and heard. The rest it does
// without.
static bool environment(unsigned command, void* data) {
	switch (command) {
	case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
		*(unsigned*) data = 2;
		return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
		if (data) {
			optionsDefine(data);
		}
		return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
		optionsDisplay(data);
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable* variable = data;
		struct Option* option = optionFind(variable->key);
		variable->value = option ? option->value : NULL;
		if (option && appHooks.optionRead && appHooks.optionRead(option)) {
			variable->value = appHooks.optionRead(option);
		}
		return option != NULL;
	}
	case RETRO_ENVIRONMENT_SET_VARIABLE: {
		const struct retro_variable* variable = data;
		if (!variable) {
			return true;
		}
		struct Option* option = optionFind(variable->key);
		if (option && variable->value) {
			optionSet(option, variable->value);
		}
		return option != NULL;
	}
	// Whether an option changed since the core last asked.
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
		*(bool*) data = optionsChanged;
		optionsChanged = false;
		return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
		updateShown = data ? ((const struct retro_core_options_update_display_callback*) data)->callback : NULL;
		return true;
	case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
		return hwPreferred(data);
	case RETRO_ENVIRONMENT_SET_HW_RENDER:
		return hwAsk(data);
	case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
	case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
	case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
		return hwEnvironment(command, data);
	case RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT:
		return true;
	case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
		app.noGame = *(const bool*) data;
		return true;
	// A core with a keyboard of its own: the keyboard types on it from the start
	case RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK:
		app.keyboard = data ? ((const struct retro_keyboard_callback*) data)->callback : NULL;
		app.typing = app.keyboard != NULL;
		return true;
	// What this frontend has no use for, accepted.
	case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
	case RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS:
		return true;
	case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
		controllerInfo = data;
		return true;
	case RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO:
		subsystems = data && ((const struct retro_subsystem_info*) data)->desc ? data : NULL;
		return true;
	case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
		cheevosSetMemoryMaps(data);
		return true;
	case RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE:
		return netPacketInterface(data);
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		*(const char**) data = systemDirectory;
		return true;
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char**) data = saveDirectory;
		return true;
	// RGB565 for the Advance, XRGB8888 for the Game Boy; the texture is made again for it.
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
		enum retro_pixel_format format = *(const enum retro_pixel_format*) data;
		if (format != RETRO_PIXEL_FORMAT_RGB565 && format != RETRO_PIXEL_FORMAT_XRGB8888) {
			return false;
		}
		setSoftwareFormat(format);
		return true;
	}
	case RETRO_ENVIRONMENT_SET_GEOMETRY:
		app.geometry = *(const struct retro_game_geometry*) data;
		return true;
	case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
		return takeAvInfo(data);
	case RETRO_ENVIRONMENT_SET_MESSAGE:
		osd("%s", ((const struct retro_message*) data)->msg);
		return true;
	case RETRO_ENVIRONMENT_SET_MESSAGE_EXT: {
		const struct retro_message_ext* m = data;
		if (m->target == RETRO_MESSAGE_TARGET_LOG) {
			return true;
		}
		if (m->type == RETRO_MESSAGE_TYPE_PROGRESS && m->progress >= 0) {
			osdProgress(m->msg, m->progress);
		} else {
			osd("%s", m->msg);
		}
		return true;
	}
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback*) data)->log = logMessage;
		return true;
	// Whether this frame is shown and heard: not while run-ahead or netplay runs frames ahead or again.
	case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
		if (data) {
			*(int*) data = app.avEnable;
		}
		return true;
	case RETRO_ENVIRONMENT_GET_FASTFORWARDING:
		if (data) {
			*(bool*) data = app.fastForward;
		}
		return true;
	case RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE: {
		const struct retro_fastforwarding_override* override = data;
		if (override) {
			coreFastForward = override->fastforward;
		}
		return true;
	}
	case RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION:
		*(unsigned*) data = 1;
		return true;
	case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
		memset(&discs, 0, sizeof(discs));
		memcpy(&discs, data, sizeof(struct retro_disk_control_callback));
		haveDiscs = true;
		return true;
	case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
		discs = *(const struct retro_disk_control_ext_callback*) data;
		haveDiscs = true;
		return true;
	case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:
		((struct retro_rumble_interface*) data)->set_rumble_state = setRumble;
		return true;
	case RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE:
		((struct retro_sensor_interface*) data)->set_sensor_state = setSensorState;
		((struct retro_sensor_interface*) data)->get_sensor_input = getSensorInput;
		return true;
	// Netplay's, rewind's and run-ahead's states need only load back into this same core.
	case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
		if (data) {
			*(int*) data = netRollingBack() ? RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY : app.stateContext;
		}
		return true;
	default:
		return false;
	}
}

// SDL 2.0.14 can't change the scaling of a texture the renderer converts (RGB565 under OpenGL), so
// the game's texture is made again when it changes.
static void makeGameTexture(unsigned width, unsigned height) {
	if (app.game) {
		SDL_DestroyTexture(app.game);
	}
	app.gameSmooth = settings.filter == FILTER_SMOOTH || settings.filter == FILTER_SGSR;
	Uint32 const format = app.hardwareTexture ? SDL_PIXELFORMAT_RGBA32 :
		app.format == RETRO_PIXEL_FORMAT_XRGB8888 ? SDL_PIXELFORMAT_ARGB8888 : SDL_PIXELFORMAT_RGB565;
	SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, app.gameSmooth ? "linear" : "nearest");
	app.game = SDL_CreateTexture(app.renderer, format, app.hardwareTexture ? SDL_TEXTUREACCESS_STATIC : SDL_TEXTUREACCESS_STREAMING, width, height);
	SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
	app.gameWidth = width;
	app.gameHeight = height;
}

// Frames the core has drawn, for the frame rate shown.
static unsigned framesDrawn;

// Whether the last frame is the core's image, shown by gfx, rather than app.picture. pictureRead reads
// it back.
static bool gfxFrame;

// The core's picture: to the game's texture, and kept for screenshots and recording.
static void takePicture(const void* data, unsigned width, unsigned height, size_t pitch);

static bool preparePicture(unsigned width, unsigned height, size_t pitch) {
	if (!app.game || (int) width != app.gameWidth || (int) height != app.gameHeight || pitch != app.picturePitch) {
		makeGameTexture(width, height);
		free(app.picture);
		app.picture = malloc(pitch * height);
		app.picturePitch = app.picture ? pitch : 0;
	}
	return app.game && app.picture;
}

static void videoRefresh(const void* data, unsigned width, unsigned height, size_t pitch) {
	// No picture: the last one stays. While a frame is run again, nothing is shown.
	if (!(app.avEnable & RETRO_AV_ENABLE_VIDEO)) {
		return;
	}
	++framesDrawn;
	if (data != RETRO_HW_FRAME_BUFFER_VALID) {
		if (data) {
			pictureFormat(softwareFormat);
			takePicture(data, width, height, pitch);
		}
		return;
	}
#ifdef APP_GFX
	// If the core drew the frame with Vulkan on the app's device, or with GL in a context sharing gfx's,
	// its image is the picture. It's only read back when something needs it.
	if (hwVulkan() || hwGlFrame(width, height)) {
		if (!hwVulkan() || drawGfxCoreFrame((int) width, (int) height)) {
			gfxFrame = true;
			pictureFormat(RETRO_PIXEL_FORMAT_XRGB8888);
			app.gameWidth = (int) width, app.gameHeight = (int) height;
			app.pictureStale = true;
			if (recording() && pictureRead()) {
				recordVideo(app.picture, width, height, app.picturePitch);
			}
		}
		return;
	}
#endif
	if (!recording() && !appHooks.pictureCame && !appHooks.pictureUpload && !appHooks.pictureDraw && hwCanPresent()) {
		hwEnd();
		pictureFormat(RETRO_PIXEL_FORMAT_XRGB8888);
		if (!app.hardwareTexture) { app.hardwareTexture = true; app.gameWidth = 0; }
		bool prepared = preparePicture(width, height, (size_t) width * 4);
		hwBegin();
		if (prepared && hwPresent(app.game, width, height)) {
			app.pictureStale = true;
			return;
		}
	}
	// A frame the core drew on the GPU, read back; the renderer's context is current for its texture.
	data = hwReadFrame(width, height, !recording());
	if (data) {
		hwEnd();
		// hwRead always returns XRGB8888, independently of the core's software
		// format. Reading it as RGB565 doubles pixels and corrupts their colors.
		pictureFormat(RETRO_PIXEL_FORMAT_XRGB8888);
		takePicture(data, width, height, width * 4);
		hwBegin();
	}
}

static void takePicture(const void* data, unsigned width, unsigned height, size_t pitch) {
	if (app.hardwareTexture) { app.hardwareTexture = false; app.gameWidth = 0; }
	gfxFrame = false;
	// On Vulkan and OpenGL, draw-gfx.c owns the picture's texture.
	bool const gpu = drawGfx();
	if (gpu) {
		if (!app.picture || (int) width != app.gameWidth || (int) height != app.gameHeight || pitch != app.picturePitch) {
			app.gameWidth = (int) width, app.gameHeight = (int) height;
			free(app.picture);
			app.picture = malloc(pitch * height);
			app.picturePitch = app.picture ? pitch : 0;
		}
		if (!app.picture) return;
	} else if (!preparePicture(width, height, pitch)) {
		return;
	}
#ifdef APP_GFX
	if (gpu) {
		drawGfxPicture(data, (int) width, (int) height, (int) pitch, app.format == RETRO_PIXEL_FORMAT_XRGB8888);
	} else
#endif
	if (!appHooks.pictureCame || !appHooks.pictureCame()) {
		SDL_UpdateTexture(app.game, NULL, data, (int) pitch);
	}
	memcpy(app.picture, data, pitch * height);
	app.picturePitch = pitch;
	app.pictureStale = false;
	if (recording()) {
		recordVideo(data, width, height, pitch);
	}
}

bool pictureRead(void) {
	if (!app.pictureStale) return app.picture != NULL;
	bool read = false;
#ifdef APP_GFX
	// Read gfx's image of the core's frame back into a picture of the same size.
	if (gfxFrame) {
		size_t const pitch = (size_t) app.gameWidth * 4;
		uint8_t* const picture = pitch && app.gameHeight ? realloc(app.picture, pitch * (size_t) app.gameHeight) : NULL;
		if (picture) {
			app.picture = picture;
			app.picturePitch = pitch;
			read = drawGfxCoreRead(app.picture, recording());
		}
	} else
#endif
	{
		hwBegin();
		const void* pixels = hwRead(app.gameWidth, app.gameHeight);
		if (pixels) memcpy(app.picture, pixels, app.picturePitch * app.gameHeight);
		hwEnd();
		read = pixels != NULL;
	}
	if (read) app.pictureStale = false;
	return read;
}

// The core's sound, gathered for the frame; sendSound sends it on.
static size_t audioBatch(const int16_t* data, size_t frames) {
	if (!(app.avEnable & RETRO_AV_ENABLE_AUDIO)) {
		return frames;
	}
	size_t const room = (sizeof(frameSound) / sizeof(*frameSound) - frameSoundCount) / 2;
	size_t const take = frames < room ? frames : room;
	memcpy(&frameSound[frameSoundCount], data, take * 4);
	frameSoundCount += take * 2;
	return frames;
}

static void audioSample(int16_t left, int16_t right) {
	int16_t frame[2] = { left, right };
	audioBatch(frame, 1);
}

static void inputPoll(void) {
}

// What a controller's face buttons say: Xbox letters, A at the bottom; Nintendo's, A on the right;
// PlayStation's symbols; or nothing known, places only.
enum Face { FACE_PLACES, FACE_XBOX, FACE_NINTENDO, FACE_PLAYSTATION };

// Controllers with Nintendo's letters, from RetroArch's Android profiles: by vendor and product, else
// by name.
static const struct {
	uint16_t vendor, product;
	const char* name;
} nintendoPads[] = {
	{0x0583, 0x2060, NULL}, // iBuffalo SNES
	{0x1949, 0x0402, NULL}, // Sminiker
	{0x2020, 0x0111, NULL}, // Odin Controller
	{0x2022, 0x0111, NULL}, // Retroid Pocket 2 Plus
	{0x2022, 0x0112, NULL}, // Retro Station
	{0x2022, 0x3001, NULL}, // Retroid Pocket
	{0x2dc8, 0x2810, NULL}, // 8BitDo FC30
	{0x2dc8, 0x2820, NULL}, // 8BitDo NES30
	{0x2dc8, 0x2830, NULL}, // 8BitDo SFC30
	{0x2dc8, 0x2840, NULL}, // 8BitDo SNES30
	{0x2dc8, 0x2862, NULL}, // 8BitDo SN30
	{0x2dc8, 0x2865, NULL}, // 8BitDo N30 Pro 2
	{0x2dc8, 0x3000, NULL}, // 8BitDo SN30
	{0x2dc8, 0x3001, NULL}, // 8BitDo SF30
	{0x2dc8, 0x3230, NULL}, // 8BitDo Zero 2
	{0x2dc8, 0x3810, NULL}, // 8BitDo FC30 Pro
	{0x2dc8, 0x3820, NULL}, // 8BitDo NES30 Pro
	{0x2dc8, 0x3830, NULL}, // 8BitDo N64
	{0x2dc8, 0x5103, NULL}, // 8BitDo SN30 Modkit
	{0x2dc8, 0x5104, NULL}, // 8BitDo N30 Modkit
	{0x2dc8, 0x5111, NULL}, // 8BitDo Lite 2
	{0x2dc8, 0x5112, NULL}, // 8BitDo Lite 2
	{0x2dc8, 0x6000, NULL}, // 8BitDo SF30 Pro
	{0x2dc8, 0x6001, NULL}, // 8BitDo SN30 Pro
	{0x2dc8, 0x6002, NULL}, // 8BitDo SN30 Pro+
	{0x2dc8, 0x6006, NULL}, // 8BitDo Pro 2
	{0x2dc8, 0x6100, NULL}, // 8BitDo SF30 Pro
	{0x2dc8, 0x6101, NULL}, // 8BitDo SN30 Pro
	{0x2dc8, 0x6102, NULL}, // 8BitDo SN30 Pro+
	{0x2dc8, 0x9000, NULL}, // 8BitDo FC30 Pro
	{0x2dc8, 0x9001, NULL}, // 8BitDo NES30 Pro
	{0x2dc8, 0x9002, NULL}, // 8BitDo N64
	{0x2dc8, 0x9012, NULL}, // 8BitDo SN30
	{0x2dc8, 0x9015, NULL}, // 8BitDo N30 Pro 2
	{0, 0, "2Axes 11Keys Game  Pad"},
	{0, 0, "G58-joy"},
	{0, 0, "Odin Handheld"},
	{0, 0, "Universal Human Interface Device"},
	{0, 0, "Wikipad"},
	{0, 0, "adc joystick"},
	{0, 0, "jxdkey_driver"},
	{0, 0, "matrix_keyboard"},
	{0, 0, "tincore_adc_joystick"},
};

static bool nintendoListed(SDL_GameController* pad) {
	uint16_t const vendor = SDL_GameControllerGetVendor(pad), product = SDL_GameControllerGetProduct(pad);
	const char* name = SDL_JoystickName(SDL_GameControllerGetJoystick(pad));
	for (size_t i = 0; i < sizeof(nintendoPads) / sizeof(nintendoPads[0]); ++i) {
		if (nintendoPads[i].name ? name && !strcmp(name, nintendoPads[i].name)
		                         : vendor == nintendoPads[i].vendor && product == nintendoPads[i].product) {
			return true;
		}
	}
	return false;
}

// What a handheld's own buttons say, by its name as ROCKNIX's quirks have it: the device tree's model,
// or on x86 its firmware's maker and product. A Retroid's are Nintendo's and an AYANEO's Xbox's;
// others' aren't known.
static enum Face handheldFace(void) {
	static int face = -1;
	if (face >= 0) {
		return (enum Face) face;
	}
	char name[256] = "";
	FILE* f = fopen("/proc/device-tree/model", "r");
	if (f) {
		size_t const length = fread(name, 1, sizeof(name) - 1, f);
		name[length] = '\0';
		fclose(f);
	}
	bool const tree = name[0];
	for (int i = 0; i < 2 && !tree; ++i) {
		f = fopen(i ? "/sys/class/dmi/id/product_name" : "/sys/class/dmi/id/sys_vendor", "r");
		char part[128] = "";
		if (f && fgets(part, sizeof(part), f)) {
			part[strcspn(part, "\n")] = '\0';
			strncat(name, part, sizeof(name) - strlen(name) - 2);
			strcat(name, " ");
		}
		if (f) {
			fclose(f);
		}
	}
	face = !strncmp(name, "Retroid", 7) ? FACE_NINTENDO : !strncasecmp(name, "AYANEO", 6) || !strncasecmp(name, "AYA NEO", 7) ? FACE_XBOX : FACE_PLACES;
	return (enum Face) face;
}

// Whether a controller is the handheld's own controls: ROCKNIX's InputPlumber shows them as a
// DualSense or an Xbox controller, which ROCKNIX's controller mappings name for InputPlumber.
static bool builtIn(SDL_GameController* pad) {
	const char* const shown = SDL_GameControllerName(pad);
	return shown && strstr(shown, "InputPlumber");
}

static enum Face faceOf(SDL_GameController* pad) {
	// Retroid's have Nintendo's letters, in its Xbox mode too.
	if (SDL_GameControllerGetVendor(pad) == 0x2022) {
		return FACE_NINTENDO;
	}
	// ROCKNIX's InputPlumber shows a handheld's own controls as a DualSense or an Xbox controller,
	// whatever its buttons say, so they go by the handheld's.
	if (builtIn(pad)) {
		return handheldFace();
	}
	switch (SDL_GameControllerGetType(pad)) {
	case SDL_CONTROLLER_TYPE_XBOX360:
	case SDL_CONTROLLER_TYPE_XBOXONE:
	case SDL_CONTROLLER_TYPE_AMAZON_LUNA:
	case SDL_CONTROLLER_TYPE_GOOGLE_STADIA:
	case SDL_CONTROLLER_TYPE_NVIDIA_SHIELD:
		return FACE_XBOX;
	case SDL_CONTROLLER_TYPE_PS3:
	case SDL_CONTROLLER_TYPE_PS4:
	case SDL_CONTROLLER_TYPE_PS5:
		return FACE_PLAYSTATION;
	case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO:
	case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
	case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
	case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
	case SDL_CONTROLLER_TYPE_VIRTUAL:
		return FACE_NINTENDO;
	default:
		break;
	}
	const char* name = SDL_GameControllerName(pad);
	if (nintendoListed(pad) || (name && (strstr(name, "Nintendo") || strstr(name, "GameCube")))) {
		return FACE_NINTENDO;
	}
	return name && (strstr(name, "Xbox") || strstr(name, "Steam")) ? FACE_XBOX : FACE_PLACES;
}

#ifdef __ANDROID__
// SDL's own guess at an Android controller's mapping goes by Android's button names, which those with
// Nintendo's letters give by letter, A on the right; SDL's list of controllers gives places.
static bool sentByLetter(SDL_GameController* pad) {
	char* mapping = SDL_GameControllerMapping(pad);
	bool const guessed = mapping && strstr(mapping, ",*,");
	SDL_free(mapping);
	return guessed && nintendoListed(pad);
}
#endif

static enum Face padFaces[PORTS];
static bool padByLetter[PORTS];
// Each player's controller is the handheld's own controls.
static bool padBuiltIn[PORTS];
static SDL_JoystickID lastPressed = -1;

// Whether a controller's A and B, X and Y swap to the places the bindings mean: A on the right, as
// RetroArch's RetroPad has it, or with Swap A/B and X/Y on, A at the bottom.
static bool faceSwap(int port) {
	return padByLetter[port] ^ settings.swapFaceButtons;
}

static int facePlace(SDL_GameController* pad, int button) {
	if (!pad || button < SDL_CONTROLLER_BUTTON_A || button > SDL_CONTROLLER_BUTTON_Y) {
		return button;
	}
	for (int port = 0; port < PORTS; ++port) {
		if (app.pads[port] == pad && faceSwap(port)) {
			return button ^ 1;
		}
	}
	return button;
}

// A face button binding's name on the controller last pressed, else the first: what the button says
// and where it is.
const char* faceName(int binding) {
	static const char* const names[4][4] = {
		[FACE_PLACES] = { "B (Bottom)", "A (Right)", "Y (Left)", "X (Top)" },
		[FACE_XBOX] = { "A (Bottom)", "B (Right)", "X (Left)", "Y (Top)" },
		[FACE_NINTENDO] = { "B (Bottom)", "A (Right)", "Y (Left)", "X (Top)" },
		[FACE_PLAYSTATION] = { "Cross (Bottom)", "Circle (Right)", "Square (Left)", "Triangle (Top)" },
	};
	int port = -1;
	for (int p = 0; p < PORTS; ++p) {
		if (!app.pads[p]) {
			continue;
		}
		port = port < 0 ? p : port;
		if (SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(app.pads[p])) == lastPressed) {
			port = p;
			break;
		}
	}
	if (port < 0) {
		return names[FACE_PLACES][binding];
	}
	return names[padFaces[port]][settings.swapFaceButtons ? binding ^ 1 : binding];
}

// A controller binding's state.
static bool padHeld(SDL_GameController* pad, int binding) {
	if (!pad || binding == PAD_NONE) {
		return false;
	}
	binding = facePlace(pad, binding);
	if (binding >= PAD_STICK && binding < PAD_STICK_END) {
		int const v = SDL_GameControllerGetAxis(pad, (SDL_GameControllerAxis) ((binding - PAD_STICK) / 2));
		return (binding - PAD_STICK) & 1 ? v > 16384 : v < -16384;
	}
	if (binding == PAD_LEFT_TRIGGER || binding == PAD_RIGHT_TRIGGER) {
		SDL_GameControllerAxis axis = binding == PAD_LEFT_TRIGGER ? SDL_CONTROLLER_AXIS_TRIGGERLEFT : SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
		return SDL_GameControllerGetAxis(pad, axis) > 16384;
	}
	return SDL_GameControllerGetButton(pad, (SDL_GameControllerButton) binding);
}

// A controller's Hotkey: the one chosen, or on Auto its Home button, or Select without one. Android
// keeps Home for itself, so there Auto is Select.
static int hotkeyOf(SDL_GameController* pad) {
	if (settings.padHotkey != PAD_AUTO) {
		return settings.padHotkey;
	}
#ifdef __ANDROID__
	(void) pad;
	return SDL_CONTROLLER_BUTTON_BACK;
#endif
	return pad && SDL_GameControllerHasButton(pad, SDL_CONTROLLER_BUTTON_GUIDE) ? SDL_CONTROLLER_BUTTON_GUIDE : SDL_CONTROLLER_BUTTON_BACK;
}

// The controller playing a port, by its joystick's id; -1 for none.
static int portOf(SDL_JoystickID which) {
	for (int port = 0; port < PORTS; ++port) {
		if (app.pads[port] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(app.pads[port])) == which) {
			return port;
		}
	}
	return -1;
}

// A hotkey's buttons on each controller, held back from the game after the hotkey until they're let go.
static uint32_t heldBack[PORTS];

static bool padHotkeyDown(SDL_JoystickID which, int binding, int action) {
	int const port = portOf(which);
	if (port < 0 || binding == PAD_NONE || binding != settings.padHotkeys[action]) {
		return false;
	}
	int const hotkey = hotkeyOf(app.pads[port]);
	return hotkey != binding && padHeld(app.pads[port], hotkey);
}

bool padHotkeyPressed(SDL_JoystickID which, int binding, int action) {
	if (!padHotkeyDown(which, binding, action)) {
		return false;
	}
	int const port = portOf(which);
	heldBack[port] |= padBit(hotkeyOf(app.pads[port])) | padBit(binding);
	return true;
}

// Player port's buttons here, as libretro's bits: the keyboard plays player 1, and each controller
// its own player.
static uint16_t readButtons(unsigned port) {
	if (app.menuOpen) {
		return 0;
	}
	for (int b = 0; b < 32; ++b) {
		if (heldBack[port] >> b & 1 && !padHeld(app.pads[port], b == 30 ? PAD_LEFT_TRIGGER : b == 31 ? PAD_RIGHT_TRIGGER : b)) {
			heldBack[port] &= ~(1u << b);
		}
	}
	const Uint8* keys = SDL_GetKeyboardState(NULL);
	uint16_t bits = 0;
	for (int id = 0; id < BUTTONS; ++id) {
		bool held = !(padBit(settings.pad[id]) & heldBack[port]) && padHeld(app.pads[port], settings.pad[id]);
		held |= !(padBit(settings.padAlt[id]) & heldBack[port]) && padHeld(app.pads[port], settings.padAlt[id]);
		held |= port == 0 && !app.typing && settings.keys[id] && keys[settings.keys[id]];
		bits |= held << id;
	}
	return bits;
}

// Each player's buttons, read once between the times the events are taken: they can't change until
// then, and each read of a controller takes SDL's joystick lock.
static uint16_t buttonsNow[PORTS];
static bool buttonsRead[PORTS];

uint16_t localButtons(unsigned port) {
	if (port >= PORTS) {
		return 0;
	}
	if (!buttonsRead[port]) {
		buttonsNow[port] = readButtons(port);
		buttonsRead[port] = true;
	}
	return buttonsNow[port];
}

// The keyboard's keys and the mouse as the core reads them; neither in netplay, which doesn't carry
// them. The mouse plays the game once a click on the picture captures it while the core reads one,
// until the menu opens; a light gun points where the mouse is over the picture.
static bool keysHeld[RETROK_LAST];
static bool mouseCaptured, mouseSeen;
static int mouseMoved[2], mouseFrame[2];
static float mouseAt[2];
static uint8_t mouseButtons;
static Uint32 mouseAsked, gunAsked;

static bool askedLately(Uint32 at) {
	return at && SDL_GetTicks() - at < 1000;
}

static void mouseFree(void) {
	if (mouseCaptured) {
		SDL_SetRelativeMouseMode(SDL_FALSE);
		mouseCaptured = false;
	}
	mouseMoved[0] = mouseMoved[1] = 0;
}

static int16_t mouseState(unsigned id) {
	mouseAsked = SDL_GetTicks();
	if (!mouseCaptured || app.menuOpen || netRunning()) {
		return 0;
	}
	switch (id) {
	case RETRO_DEVICE_ID_MOUSE_X: return (int16_t) mouseFrame[0];
	case RETRO_DEVICE_ID_MOUSE_Y: return (int16_t) mouseFrame[1];
	case RETRO_DEVICE_ID_MOUSE_LEFT: return mouseButtons >> SDL_BUTTON_LEFT & 1;
	case RETRO_DEVICE_ID_MOUSE_RIGHT: return mouseButtons >> SDL_BUTTON_RIGHT & 1;
	case RETRO_DEVICE_ID_MOUSE_MIDDLE: return mouseButtons >> SDL_BUTTON_MIDDLE & 1;
	default: return 0;
	}
}

// The light gun's buttons are the mouse's as RetroArch has them: left the trigger, right and middle
// the other two.
static int16_t gunState(unsigned id) {
	gunAsked = SDL_GetTicks();
	SDL_Rect const r = app.pictureRect;
	bool const on = mouseSeen && !mouseCaptured && !app.menuOpen && !netRunning() && r.w > 0 && r.h > 0 &&
	                mouseAt[0] >= r.x && mouseAt[0] < r.x + r.w && mouseAt[1] >= r.y && mouseAt[1] < r.y + r.h;
	switch (id) {
	case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X: return on ? (int16_t) ((mouseAt[0] - r.x) / r.w * 0xFFFE - 0x7FFF) : 0;
	case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y: return on ? (int16_t) ((mouseAt[1] - r.y) / r.h * 0xFFFE - 0x7FFF) : 0;
	case RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN: return !on;
	case RETRO_DEVICE_ID_LIGHTGUN_TRIGGER: return on && (mouseButtons >> SDL_BUTTON_LEFT & 1);
	case RETRO_DEVICE_ID_LIGHTGUN_AUX_A: return on && (mouseButtons >> SDL_BUTTON_RIGHT & 1);
	case RETRO_DEVICE_ID_LIGHTGUN_AUX_B: return on && (mouseButtons >> SDL_BUTTON_MIDDLE & 1);
	default: return 0;
	}
}

// The buttons the core reads: netplay's for each player when connected; the sticks only when not.
static int16_t inputState(unsigned port, unsigned device, unsigned index, unsigned id) {
	device &= RETRO_DEVICE_MASK;
	if (port >= PORTS) {
		return 0;
	}
	if (device == RETRO_DEVICE_JOYPAD && id < BUTTONS) {
		uint16_t const bits = netRunning() ? netInput(port, id) : localButtons(port);
		return (bits >> id) & 1;
	}
	if (device == RETRO_DEVICE_KEYBOARD) {
		return id < RETROK_LAST && keysHeld[id] && !app.menuOpen && !netRunning();
	}
	if (device == RETRO_DEVICE_MOUSE) {
		return mouseState(id);
	}
	if (device == RETRO_DEVICE_LIGHTGUN) {
		return gunState(id);
	}
	// A touch or click on the picture, as RetroArch gives it; not in netplay, which doesn't carry it.
	if (device == RETRO_DEVICE_POINTER && index == 0 && !netRunning()) {
		int x = 0, y = 0;
		bool const down = touchPointer(&x, &y);
		switch (id) {
		case RETRO_DEVICE_ID_POINTER_X: return (int16_t) (down ? x : 0);
		case RETRO_DEVICE_ID_POINTER_Y: return (int16_t) (down ? y : 0);
		case RETRO_DEVICE_ID_POINTER_PRESSED:
		case RETRO_DEVICE_ID_POINTER_COUNT: return down;
		default: return 0;
		}
	}
	// With stick rows, a stick is what its rows are bound to: each way, the furthest of its key (player
	// 1's), its buttons all the way, and the stick directions it's on as far as they're pushed.
	SDL_GameController* pad = app.pads[port];
	if (APP_STICK_KEYS && device == RETRO_DEVICE_ANALOG && index <= RETRO_DEVICE_INDEX_ANALOG_RIGHT && id <= RETRO_DEVICE_ID_ANALOG_Y) {
		if (app.menuOpen || netRunning()) {
			return 0;
		}
		const Uint8* const keys = SDL_GetKeyboardState(NULL);
		int const at = BUTTONS + (int) index * 4 + (id == RETRO_DEVICE_ID_ANALOG_Y ? 0 : 2);
		int push[2] = { 0, 0 };
		for (int i = 0; i < 2; ++i) {
			int const row = at + i;
			push[i] = port == 0 && !app.typing && settings.keys[row] && keys[settings.keys[row]] ? 32767 : 0;
			int const bindings[2] = { settings.pad[row], settings.padAlt[row] };
			for (int b = 0; b < 2; ++b) {
				int const binding = bindings[b];
				if (binding >= PAD_STICK && binding < PAD_STICK_END && pad) {
					int const v = SDL_GameControllerGetAxis(pad, (SDL_GameControllerAxis) ((binding - PAD_STICK) / 2));
					int const way = (binding - PAD_STICK) & 1 ? v : -v;
					push[i] = way > push[i] ? way : push[i];
				} else if (!(padBit(binding) & heldBack[port]) && padHeld(pad, binding)) {
					push[i] = 32767;
				}
			}
		}
		int const value = push[1] - push[0];
		return (int16_t) (value < -32767 ? -32767 : value > 32767 ? 32767 : value);
	}
	if (device == RETRO_DEVICE_ANALOG && pad && !app.menuOpen && !netRunning() && index <= RETRO_DEVICE_INDEX_ANALOG_RIGHT &&
	    id <= RETRO_DEVICE_ID_ANALOG_Y) {
		SDL_GameControllerAxis axis = index == RETRO_DEVICE_INDEX_ANALOG_LEFT ? (id ? SDL_CONTROLLER_AXIS_LEFTY : SDL_CONTROLLER_AXIS_LEFTX)
		                                                                      : (id ? SDL_CONTROLLER_AXIS_RIGHTY : SDL_CONTROLLER_AXIS_RIGHTX);
		int value = SDL_GameControllerGetAxis(pad, axis);
		return (int16_t) (value < -32767 ? -32767 : value);
	}
	return 0;
}

// Controllers take the players in the order they're plugged in.
// The player a newly connected controller plays: the one it was given in Controls > Players, if
// that's free, else the first free one.
static int portFor(SDL_GameController* pad) {
	char guid[33];
	SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(pad)), guid, sizeof(guid));
	for (int port = 0; port < PORTS; ++port) {
		if (!app.pads[port] && !strcmp(settings.playerPads[port], guid)) {
			return port;
		}
	}
	for (int port = 0; port < PORTS; ++port) {
		if (!app.pads[port]) {
			return port;
		}
	}
	return -1;
}

// Two players trade controllers, with what's kept for each, and the order is remembered.
void swapPlayers(int a, int b) {
	SDL_GameController* const pad = app.pads[a];
	app.pads[a] = app.pads[b];
	app.pads[b] = pad;
	enum Face const face = padFaces[a];
	padFaces[a] = padFaces[b];
	padFaces[b] = face;
	bool const byLetter = padByLetter[a];
	padByLetter[a] = padByLetter[b];
	padByLetter[b] = byLetter;
	bool const own = padBuiltIn[a];
	padBuiltIn[a] = padBuiltIn[b];
	padBuiltIn[b] = own;
	uint32_t const held = heldBack[a];
	heldBack[a] = heldBack[b];
	heldBack[b] = held;
	for (int side = 0; side < 2; ++side) {
		uint16_t const strength = rumbleStrength[a][side];
		rumbleStrength[a][side] = rumbleStrength[b][side];
		rumbleStrength[b][side] = strength;
	}
	for (int port = 0; port < PORTS; ++port) {
		settings.playerPads[port][0] = '\0';
		if (app.pads[port]) {
			SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(app.pads[port])), settings.playerPads[port],
			                          sizeof(settings.playerPads[port]));
		}
	}
	settingsWrite();
}

void setPadForPort(void) {
	touchUpdate();
	for (int port = 0; port < PORTS; ++port) {
		if (app.pads[port] && !SDL_GameControllerGetAttached(app.pads[port])) {
			SDL_GameControllerClose(app.pads[port]);
			app.pads[port] = NULL;
		}
	}
	for (int i = 0; i < SDL_NumJoysticks(); ++i) {
		if (!SDL_IsGameController(i)) {
			continue;
		}
		SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(i);
		bool open = false;
		for (int port = 0; port < PORTS; ++port) {
			open |= app.pads[port] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(app.pads[port])) == id;
		}
		SDL_GameController* const pad = open ? NULL : SDL_GameControllerOpen(i);
		int const port = pad ? portFor(pad) : -1;
		if (port < 0) {
			if (pad) {
				SDL_GameControllerClose(pad);
			}
			continue;
		}
		app.pads[port] = pad;
		padFaces[port] = faceOf(pad);
		padBuiltIn[port] = builtIn(pad);
#ifdef __ANDROID__
		padByLetter[port] = sentByLetter(pad);
#endif
		osd("Player %d: %s", port + 1, playerPadName(port));
	}
}

// A player's controller as the menus name it: the handheld's own controls, or the controller's name.
const char* playerPadName(int port) {
	const char* const name = app.pads[port] ? SDL_GameControllerName(app.pads[port]) : NULL;
	return !app.pads[port] ? NULL : padBuiltIn[port] ? "Built-In Controls" : name ? name : "Controller";
}

// Saves, by the game's name: game.srm and game.rtc, as RetroArch names them.

void savePath(char out[FILE_SIZE], const char* extension) {
	snprintf(out, FILE_SIZE, "%s/%s.%s", saveDirectory, app.gameName, extension);
}

// The save's memory as it is now, as written.
static void rememberSave(int slot, const uint8_t* memory, size_t size) {
	free(writtenSave[slot]);
	writtenSave[slot] = malloc(size);
	writtenSize[slot] = writtenSave[slot] ? size : 0;
	if (writtenSave[slot]) {
		memcpy(writtenSave[slot], memory, size);
	}
}

// The game's save memory from its file, when there is one.
static void readSave(unsigned id, int slot, const char* name, const char* extension) {
	uint8_t* memory = retro_get_memory_data(id);
	size_t size = retro_get_memory_size(id);
	if (!memory || !size) {
		return;
	}
	char path[FILE_SIZE];
	snprintf(path, sizeof(path), "%s/%s.%s", saveDirectory, name, extension);
	FILE* f = fopen(path, "rb");
	if (f) {
		fread(memory, 1, size, f);
		fclose(f);
	}
	rememberSave(slot, memory, size);
}

// The game's save memory to its file, when it has changed since last read or written.
static void writeSave(unsigned id, int slot, const char* name, const char* extension) {
	uint8_t* memory = retro_get_memory_data(id);
	size_t size = retro_get_memory_size(id);
	if (!memory || !size || (writtenSave[slot] && writtenSize[slot] == size && !memcmp(writtenSave[slot], memory, size))) {
		return;
	}
	char path[FILE_SIZE];
	snprintf(path, sizeof(path), "%s/%s.%s", saveDirectory, name, extension);
	if (writeFile(path, memory, size)) {
		rememberSave(slot, memory, size);
	}
}

// The cartridge's save and its clock's; for files loaded together, each file's memories by its own
// name, as RetroArch names them.
static void eachSave(void (*each)(unsigned id, int slot, const char* name, const char* extension)) {
	if (!loadedWith) {
		each(RETRO_MEMORY_SAVE_RAM, 0, app.gameName, "srm");
		each(RETRO_MEMORY_RTC, 1, app.gameName, "rtc");
		return;
	}
	int slot = 0;
	for (unsigned i = 0; i < loadedWith->num_roms && i < TOGETHER; ++i) {
		const struct retro_subsystem_rom_info* const rom = &loadedWith->roms[i];
		for (unsigned j = 0; loadedNames[i][0] && j < rom->num_memory && slot < SAVES; ++j) {
			each(rom->memory[j].type, slot++, loadedNames[i], rom->memory[j].extension);
		}
	}
}

void writeSaves(void) {
	if (app.loaded && !app.noCartridge) {
		eachSave(writeSave);
	}
}

// Games.

// Closes the game: netplay and recording stop, and the save, and the state when Save and Load State
// on Exit and Start is on, are written.
void unloadGame(void) {
	if (!app.loaded) {
		return;
	}
	// The host's game from a session isn't this device's to keep a state of.
	app.closing = true;
	netStop();
	app.closing = false;
	bool const hostsGame = app.hostsGame;
	app.hostsGame = false;
	recordStop();
	app.fastForwardOn = false;
	if (settings.autoState && app.states && !cheevosHardcore() && !app.noCartridge && !hostsGame) {
		saveState(-1);
	}
	cheevosUnloadGame();
	writeSaves();
	undoForget();
	hwBegin();
	retro_unload_game();
	hwStop();
	retro_deinit();
	gameSettingsEnd();
	app.keyboard = NULL;
	app.typing = false;
	mouseFree();
	haveDiscs = false;
	memset(&discs, 0, sizeof(discs));
	app.loaded = false;
	app.noCartridge = false;
	free((void*) app.gameData);
	app.gameData = NULL;
	loadedWith = NULL;
	for (int i = 0; i < TOGETHER; ++i) {
		free(loadedData[i]);
		loadedData[i] = NULL;
	}
	if (app.game) {
		SDL_DestroyTexture(app.game);
		app.game = NULL;
	}
	app.gameWidth = 0;
	free(cheats);
	cheats = NULL;
	cheatCount = 0;
}

// Starts the core with no game: a Game Boy Advance with no cartridge, waiting for a single-pak game
// another console sends over the link cable. Nothing is read or written for it.
bool loadNoCartridge(void) {
	if (!app.noGame) {
		osd(APP_NAME " can't start without a game");
		return false;
	}
	unloadGame();
	retro_set_environment(environment);
	retro_init();
	if (!retro_load_game(NULL)) {
		retro_deinit();
		osd("The core didn't start without a game");
		return false;
	}
	struct retro_system_av_info av;
	retro_get_system_av_info(&av);
	app.geometry = av.geometry;
	takeTiming(&av.timing);
	portDevicesGive();
	app.gamePath[0] = '\0';
	snprintf(app.gameName, sizeof(app.gameName), "No Cartridge");
	app.loaded = true;
	app.noCartridge = true;
	app.paused = false;
	netGameStarted();
	rewindReset();
	SDL_SetWindowTitle(app.window, APP_NAME " - No Cartridge");
	return true;
}

// A game's file, or the first game in an archive, read for the core, and named as RetroArch names a
// game in an archive, archive#game, so the core sees its extension.
static void* readContent(const char* path, char named[PATH_SIZE * 2], size_t* size) {
	snprintf(named, PATH_SIZE * 2, "%s", path);
	// An archive with no game file in it, such as an arcade set of chip files, goes to the core whole.
	if (path_is_compressed_file(path)) {
		struct string_list* entries = file_archive_get_file_list(path, APP_ARCHIVED);
		if (entries && entries->size) {
			snprintf(named, PATH_SIZE * 2, "%s#%s", path, entries->elems[0].data);
		}
		string_list_free(entries);
	}
	void* const data = readGame(named, size);
	if (!data) {
		osd("Can't read %s", path);
	}
	return data;
}

// A file's name without its folder or extension.
static void baseName(char out[NAME_SIZE], const char* path) {
	const char* base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
	snprintf(out, NAME_SIZE, "%s", base);
	char* dot = strrchr(out, '.');
	if (dot && dot != out) {
		*dot = '\0';
	}
}

// The core has the game, named name, from path: its picture starts, with its save, cheats and
// achievements, and its state when Auto Save State is on.
static bool gameStarted(const char* path, const char* name, void* data, size_t size) {
	// The game's file is kept for its achievements' hash and netplay's CRC.
	app.gameData = data;
	app.gameSize = size;
	struct retro_system_av_info av;
	retro_get_system_av_info(&av);
	app.geometry = av.geometry;
	takeTiming(&av.timing);
	if (!hwStart(&av.geometry)) {
		retro_unload_game();
		retro_deinit();
		free(data);
		app.gameData = NULL;
		return false;
	}
	snprintf(app.gamePath, sizeof(app.gamePath), "%s", path);
	snprintf(app.gameName, sizeof(app.gameName), "%s", name);
	// The folder it came from is where the menu's game list opens next time.
	snprintf(settings.directory, sizeof(settings.directory), "%s", path);
	char* slash = strrchr(settings.directory, '/');
	if (slash) {
		*slash = '\0';
	}
	portDevicesGive();
	app.loaded = true;
	app.states = retro_serialize_size() > 0;
	app.paused = false;
	netGameStarted();
	eachSave(readSave);
	cheatListLoad();
	cheatListApply();
	rewindReset();
	if (!loadedWith) {
		cheevosLoadGame();
	}
	if (settings.autoState && app.states && !cheevosHardcore() && stateExists(-1)) {
		loadState(-1);
		undoForget();
	}
	char title[NAME_SIZE + 16];
	snprintf(title, sizeof(title), APP_NAME " - %s", app.gameName);
	SDL_SetWindowTitle(app.window, title);
	return true;
}

// Loads a game, or the first game in an archive, with its save, cheats and achievements, and its
// state when Auto Save State is on.
bool loadGame(const char* path) {
	unloadGame();
	char named[PATH_SIZE * 2];
	size_t size = 0;
	void* data = NULL;
	char patchName[NAME_SIZE];
	int patches = 0;
	// A core that reads its games' files itself (a disc's, too big to read here) gets the path alone,
	// an archive's included when it takes them
	struct retro_system_info info;
	retro_get_system_info(&info);
	if (info.need_fullpath) {
		snprintf(named, sizeof(named), "%s", path);
		if (path_is_compressed_file(path) && !info.block_extract) {
			osd("%s can't open games in archives", APP_NAME);
			return false;
		}
	} else {
		data = readContent(path, named, &size);
		if (!data) {
			return false;
		}
		// A patch beside it applies, as in RetroArch.
		patches = patchGame(path, &data, &size, patchName, sizeof(patchName));
	}
	chooseGameDataFolders(path);
	retro_set_environment(environment);
	retro_init();
	// This game's own options and controls, before it loads, for options it reads only then.
	char own[NAME_SIZE];
	baseName(own, path);
	gameSettingsStart(own);
	struct retro_game_info game = { named, data, size, NULL };
	if (!retro_load_game(&game)) {
		free(data);
		retro_deinit();
		gameSettingsEnd();
		osd("That game didn't load");
		return false;
	}
	char name[NAME_SIZE];
	baseName(name, path);
	if (!gameStarted(path, name, data, size)) {
		return false;
	}
	if (patches < 0) {
		osd("%s doesn't fit this game, which runs unpatched", patchName);
	} else if (patches) {
		osd(patches == 1 ? "Patched" : "Patched with %d patches", patches);
	}
	recentAdd(path);
	return true;
}

const struct retro_subsystem_info* coreSubsystems(void) {
	return subsystems;
}

const struct retro_controller_description* corePortDevices(unsigned port, unsigned* count) {
	for (unsigned p = 0; controllerInfo && controllerInfo[p].types; ++p) {
		if (p == port) {
			*count = controllerInfo[p].num_types;
			return controllerInfo[p].types;
		}
	}
	*count = 0;
	return NULL;
}

void portDevicesGive(void) {
	for (unsigned port = 0; port < PORTS; ++port) {
		unsigned count;
		const struct retro_controller_description* const types = corePortDevices(port, &count);
		if (!count) {
			continue;
		}
		unsigned device = types[0].id;
		for (unsigned i = 0; i < count; ++i) {
			device = types[i].id == settings.portDevices[port] ? types[i].id : device;
		}
		retro_set_controller_port_device(port, device);
	}
}

bool loadedTogether(void) {
	return app.loaded && loadedWith;
}

// Loads files that go together as the core's subsystem with: paths[i] for each of its files, empty for
// one left out. Each file's saves go by its own name; the states by all of theirs. They aren't added
// to the recent games, nor have achievements or netplay, which take one file.
bool loadTogether(const struct retro_subsystem_info* with, char paths[][PATH_SIZE]) {
	if (netRunning()) {
		osd("Not during netplay");
		return false;
	}
	unloadGame();
	static char named[TOGETHER][PATH_SIZE * 2];
	struct retro_game_info games[TOGETHER] = { { 0 } };
	char name[NAME_SIZE] = "";
	unsigned const count = SDL_min(with->num_roms, (unsigned) TOGETHER);
	const char* first = NULL;
	for (unsigned i = 0; i < count; ++i) {
		loadedNames[i][0] = '\0';
		if (!paths[i][0]) {
			continue;
		}
		size_t size;
		void* const data = readContent(paths[i], named[i], &size);
		if (!data) {
			for (unsigned j = 0; j < i; ++j) {
				free(loadedData[j]);
				loadedData[j] = NULL;
			}
			return false;
		}
		loadedData[i] = data;
		games[i] = (struct retro_game_info) { named[i], data, size, NULL };
		baseName(loadedNames[i], paths[i]);
		size_t const length = strlen(name);
		snprintf(name + length, sizeof(name) - length, "%s%s", length ? " + " : "", loadedNames[i]);
		first = first ? first : paths[i];
	}
	if (!first) {
		return false;
	}
	chooseGameDataFolders(first);
	retro_set_environment(environment);
	retro_init();
	gameSettingsStart(name);
	loadedWith = with;
	if (!retro_load_game_special(with->id, games, count)) {
		retro_deinit();
		gameSettingsEnd();
		loadedWith = NULL;
		for (unsigned i = 0; i < count; ++i) {
			free(loadedData[i]);
			loadedData[i] = NULL;
		}
		osd("Those didn't load");
		return false;
	}
	// The first file's data stays as the game's, the others until the game closes.
	unsigned at = 0;
	while (!loadedData[at]) {
		++at;
	}
	void* const data = loadedData[at];
	loadedData[at] = NULL;
	if (!gameStarted(first, name, data, games[at].size)) {
		loadedWith = NULL;
		for (unsigned i = 0; i < count; ++i) {
			free(loadedData[i]);
			loadedData[i] = NULL;
		}
		return false;
	}
	return true;
}

// The picture.

// Sharp Smooth's picture, scaled up by whole numbers, sharp, which the renderer then scales smoothly.
static SDL_Texture* sharpTexture;
static int sharpWidth, sharpHeight;

void drawPicture(SDL_Rect to) {
	int const times = SDL_max(1, SDL_min(to.w / app.gameWidth, to.h / app.gameHeight));
	int const w = app.gameWidth * times, h = app.gameHeight * times;
	if (settings.filter != FILTER_SHARP_SMOOTH || (to.w == w && to.h == h)) {
		SDL_RenderCopy(app.renderer, app.game, NULL, &to);
		return;
	}
	if (!sharpTexture || sharpWidth != w || sharpHeight != h) {
		if (sharpTexture) {
			SDL_DestroyTexture(sharpTexture);
		}
		SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
		sharpTexture = SDL_CreateTexture(app.renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, w, h);
		SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
		sharpWidth = w;
		sharpHeight = h;
	}
	SDL_Texture* const target = SDL_GetRenderTarget(app.renderer);
	if (!sharpTexture || SDL_SetRenderTarget(app.renderer, sharpTexture) != 0) {
		SDL_RenderCopy(app.renderer, app.game, NULL, &to);
		return;
	}
	SDL_RenderCopy(app.renderer, app.game, NULL, NULL);
	SDL_SetRenderTarget(app.renderer, target);
	SDL_RenderCopy(app.renderer, sharpTexture, NULL, &to);
}

static void present(void) {
	drawFrameBegin();
	bool const gpu = drawGfx();
	if (!gpu && app.game && app.loaded && app.gameSmooth != (settings.filter == FILTER_SMOOTH || settings.filter == FILTER_SGSR)) {
		makeGameTexture(app.gameWidth, app.gameHeight);
		if (app.hardwareTexture) {
			hwBegin();
			bool uploaded = hwPresent(app.game, app.gameWidth, app.gameHeight);
			hwEnd();
			if (!uploaded && pictureRead()) {
				app.hardwareTexture = false;
				makeGameTexture(app.gameWidth, app.gameHeight);
				SDL_UpdateTexture(app.game, NULL, app.picture, (int) app.picturePitch);
			}
		} else if (appHooks.pictureUpload) {
			appHooks.pictureUpload();
		} else {
			SDL_UpdateTexture(app.game, NULL, app.picture, (int) app.picturePitch);
		}
	}
	if (app.loaded && (gpu ? app.gameWidth > 0 : app.game != NULL)) {
		int width, height;
		drawSize(&width, &height);
		SDL_Rect to = { 0, 0, width, height };
		// The console's shape, as large as fits; in whole multiples with Integer Scaling.
		if (!settings.stretch) {
			float const aspect = app.geometry.aspect_ratio > 0 ? app.geometry.aspect_ratio : (float) app.gameWidth / app.gameHeight;
			to.h = (int) (width / aspect);
			if (to.h > height) {
				to.h = height;
				to.w = (int) (height * aspect);
			}
			if (settings.integerScale) {
				int const factor = SDL_max(1, SDL_min(to.w / app.gameWidth, to.h / app.gameHeight));
				to.w = app.gameWidth * factor;
				to.h = app.gameHeight * factor;
			}
		}
		to.x = (width - to.w) / 2;
		to.y = (height - to.h) / 2;
		app.pictureRect = to;
#ifdef APP_GFX
		if (gpu) {
			if (!appHooks.pictureDrawGfx || !appHooks.pictureDrawGfx(to)) {
				drawGfxPictureDraw(to, settings.filter);
			}
		} else
#endif
		if (appHooks.pictureDraw) {
			appHooks.pictureDraw(to);
		} else {
			drawPicture(to);
		}
	}
	touchDraw();
	uiDraw();
	drawFrameEnd();
}

// Makes the renderer again, as VSync changes; a software one if the GPU's can't be made.
void recreateRenderer(void) {
#ifdef APP_GFX
	// gfx keeps its device. Vulkan makes the swapchain again for VSync, and OpenGL sets the swap interval.
	if (drawGfx()) {
		drawGfxRestart();
		return;
	}
#endif
	if (app.game) {
		SDL_DestroyTexture(app.game);
		app.game = NULL;
	}
	if (sharpTexture) {
		SDL_DestroyTexture(sharpTexture);
		sharpTexture = NULL;
	}
	if (appHooks.rendererGoing) {
		appHooks.rendererGoing();
	}
	if (app.renderer) {
		hwRendererGoing();
		SDL_DestroyRenderer(app.renderer);
	}
	Uint32 const vsync = settings.vsync ? SDL_RENDERER_PRESENTVSYNC : 0;
	app.renderer = SDL_CreateRenderer(app.window, -1, SDL_RENDERER_ACCELERATED | vsync);
	// SDL's desktop GL renderer where the driver's GL is GLES only (Mali under Wayland) draws in a
	// corner: its GLES one instead.
	SDL_RendererInfo info;
	const unsigned char* (*getString)(unsigned) = (const unsigned char* (*)(unsigned)) SDL_GL_GetProcAddress("glGetString");
	const char* version = app.renderer && SDL_GetRendererInfo(app.renderer, &info) == 0 && !strcmp(info.name, "opengl") && getString
	                          ? (const char*) getString(0x1F02) // GL_VERSION
	                          : NULL;
	if (version && !strncmp(version, "OpenGL ES", 9)) {
		SDL_DestroyRenderer(app.renderer);
		SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2");
		app.renderer = SDL_CreateRenderer(app.window, -1, SDL_RENDERER_ACCELERATED | vsync);
	}
	if (!app.renderer) {
		app.renderer = SDL_CreateRenderer(app.window, -1, SDL_RENDERER_SOFTWARE);
	}
	// The next frame makes the game's texture again.
	app.gameWidth = 0;
	uiRecreateTextures();
}

// A full screen window the display's size: some compositors (sway with SDL 2.0.14) keep the size it
// had before.
static void fitDisplay(int* width, int* height) {
	SDL_DisplayMode desktop;
	if (SDL_GetDesktopDisplayMode(0, &desktop) == 0 && desktop.w > 0 && desktop.h > 0) {
		*width = desktop.w;
		*height = desktop.h;
	}
}

// Full screen, or a window the console's screen times the window size.
void applyWindowSize(void) {
	if (settings.fullscreen) {
		int width = 0, height = 0;
		fitDisplay(&width, &height);
		if (width) {
			SDL_SetWindowSize(app.window, width, height);
		}
	}
	SDL_SetWindowFullscreen(app.window, settings.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
	if (!settings.fullscreen) {
		// The console's screen times the window size, whatever the core's LCD Grid made the picture.
		float const grid = appHooks.coreScale ? appHooks.coreScale() : 1;
		int const w = app.loaded && app.geometry.base_width ? (int) lroundf(app.geometry.base_width / grid) : APP_WINDOW_WIDTH;
		int const h = app.loaded && app.geometry.base_height ? (int) lroundf(app.geometry.base_height / grid) : APP_WINDOW_HEIGHT;
		SDL_SetWindowSize(app.window, w * settings.scale, h * settings.scale);
	}
}

// Sound: the frame's samples, at the volume, resampled to the device's rate and sent on. With vsync,
// the frames follow the screen, so the sound is stretched or squeezed by up to half a percent to keep
// the queue where it should be. The resampling runs on across frames, so no frame's sound is cut
// short or started over.
static void sendSound(void) {
	if (!audio || !frameSoundCount) {
		frameSoundCount = 0;
		return;
	}
	if (recording()) {
		recordAudio(frameSound, frameSoundCount / 2);
	}
	size_t const frames = frameSoundCount / 2;
	unsigned const queued = SDL_GetQueuedAudioSize(audio);
	unsigned const target = bytesPerFrame * settings.latency;
	// Fast-forwarding, sound beyond a few frames ahead is dropped so it never lags behind.
	if (queued > target * 2) {
		frameSoundCount = 0;
		return;
	}
	// Starting, or after a pause or a stall let the queue run dry, the cushion comes back at once as
	// silence: stretching alone would take seconds to rebuild it, crackling meanwhile.
	if (!queued && target > bytesPerFrame) {
		static uint8_t const silence[8 * 8192 * 4];
		SDL_QueueAudio(audio, silence, SDL_min(target - bytesPerFrame, (unsigned) sizeof(silence)));
	}
	double ratio = 1;
	if (settings.vsync) {
		ratio = 1 + 0.005 * ((double) target - queued) / target;
	}
	static int16_t out[2 * 8192];
	size_t const most = sizeof(out) / sizeof(*out) / 2;
	// Input samples per output sample; sample -1 is the last frame's last.
	double const step = app.soundRate * gameSpeed / (audioRate * ratio);
	int const volume = settings.volume * 256 / 100;
	size_t outFrames = 0;
	double at = soundPhase;
	for (; at < (double) frames - 1 && outFrames < most; at += step) {
		long const a = (long) floor(at);
		double const t = at - a;
		for (int c = 0; c < 2; ++c) {
			double const from = a < 0 ? soundLast[c] : frameSound[a * 2 + c];
			double const to = frameSound[(a + 1) * 2 + c];
			out[outFrames * 2 + c] = (int16_t) ((from + (to - from) * t) * volume / 256);
		}
		++outFrames;
	}
	soundPhase = at - frames;
	soundLast[0] = frameSound[(frames - 1) * 2];
	soundLast[1] = frameSound[(frames - 1) * 2 + 1];
	SDL_QueueAudio(audio, out, (Uint32) (outFrames * 4));
	frameSoundCount = 0;
}

// Starts the game again, as its reset button does.
void resetGame(void) {
	hwBegin();
	retro_reset();
	hwEnd();
}

// One frame of the game as it should run now: through netplay, rewinding, with run-ahead, or plainly.
void runFrames(void) {
	// The mouse's moves since the last frame are this frame's, run again as it is for run-ahead.
	mouseFrame[0] = mouseMoved[0];
	mouseFrame[1] = mouseMoved[1];
	mouseMoved[0] = mouseMoved[1] = 0;
	hwBegin();
	if (netRunning()) {
		netFrame();
	} else if (app.rewinding) {
		if (!rewindStep()) {
			app.rewinding = false;
		}
	} else if (settings.runahead && app.states && !cheevosHardcore()) {
		runAheadFrame();
	} else {
		retro_run();
	}
	if (!app.rewinding && !netRunning()) {
		rewindPush();
	}
	cheevosFrame();
	hwEnd();
	sendSound();
}

// Hotkeys and the menu.

// Whether the action being done came from a controller's hotkey, for what its messages name.
static bool actionFromPad;

// The Quit hotkey pressed: whether this press quits. With Quit Twice, a first press only asks for
// another within three seconds, held for Quit Hold on a controller.
static bool quitPressed(bool controller, bool hold) {
	static Uint32 asked;
	Uint32 const now = SDL_GetTicks();
	if (!settings.quitTwice || (asked && now - asked < 3000)) {
		return true;
	}
	asked = now;
	if (controller) {
		osd("%s Hotkey + %s again to quit", hold ? "Hold" : "Press", padName(settings.padHotkeys[ACT_QUIT]));
	} else {
		osd("Press %s again to quit", scancodeName(settings.hotkeys[ACT_QUIT]));
	}
	return false;
}

void requestQuit(bool controller) {
	if (quitPressed(controller, false)) {
		app.running = false;
	}
}

// A hotkey pressed. Menu and Full Screen work without a game; Pause and Restart not during netplay.
static void doAction(enum Action action) {
	if (action == ACT_MENU) {
		if (app.menuOpen) {
			uiCloseMenu();
		} else {
			uiOpenMenu();
		}
		return;
	}
	if (action == ACT_QUIT) {
		requestQuit(actionFromPad);
		return;
	}
	if (action == ACT_FPS) {
		settings.showFps = !settings.showFps;
		osd("Show Frame Rate: %s", settings.showFps ? "On" : "Off");
		return;
	}
	if (action == ACT_KEYBOARD) {
		if (app.keyboard) {
			app.typing = !app.typing;
			osd(app.typing ? "Keyboard: Typing (%s for the buttons)" : "Keyboard: Buttons (%s for typing)",
			    scancodeName(settings.hotkeys[ACT_KEYBOARD]));
		}
		return;
	}
	if (action == ACT_FULLSCREEN) {
		settings.fullscreen = !settings.fullscreen;
		applyWindowSize();
		return;
	}
	if (!app.loaded) {
		return;
	}
	switch (action) {
	case ACT_PAUSE:
		if (!netRunning()) {
			app.paused = !app.paused;
			osd(app.paused ? "Paused" : "Running");
		}
		break;
	case ACT_SAVE_STATE:
	case ACT_LOAD_STATE:
		stateCommand(action == ACT_LOAD_STATE);
		break;
	case ACT_SLOT_PREVIOUS:
	case ACT_SLOT_NEXT:
		app.slot = (app.slot + (action == ACT_SLOT_NEXT ? 1 : SLOTS - 1)) % SLOTS;
		osd("State slot %d%s", app.slot, stateExists(app.slot) ? "" : " (empty)");
		break;
	case ACT_SCREENSHOT:
		takeScreenshot();
		break;
	case ACT_RECORD:
		recordToggle();
		break;
	case ACT_RESET:
		if (!netRunning()) {
			resetGame();
			netGameStarted();
			cheevosReset();
			osd("Restarted");
		}
		break;
	default:
		break;
	}
}

// The controller whose Quit hotkey is being held to quit, and since when. Its buttons aren't held back,
// so a quick press of them (Select and Start) still reaches the game.
static SDL_JoystickID quitPad = -1;
static Uint32 quitSince;

static void quitHeld(void) {
	if (quitPad < 0) {
		return;
	}
	int const port = portOf(quitPad);
	SDL_GameController* const pad = port >= 0 ? app.pads[port] : NULL;
	if (app.menuOpen || !padHeld(pad, hotkeyOf(pad)) || !padHeld(pad, settings.padHotkeys[ACT_QUIT])) {
		quitPad = -1;
	} else if (SDL_GetTicks() - quitSince >= (Uint32) settings.quitHold * 1000) {
		app.running = false;
	}
}

// A controller button or trigger pressed: the hotkey it makes with the Hotkey held. Fast-Forward
// turns on and off, as on ROCKNIX; Rewind works while held.
static void padPressed(SDL_JoystickID which, int binding) {
	if (padHotkeyDown(which, binding, ACT_QUIT)) {
		if (!quitPressed(true, settings.quitHold > 0)) {
			return;
		}
		if (settings.quitHold) {
			quitPad = which;
			quitSince = SDL_GetTicks();
		} else {
			app.running = false;
		}
		return;
	}
	for (int a = 0; a < ACTIONS; ++a) {
		if (a == ACT_REWIND || !padHotkeyPressed(which, binding, a)) {
			continue;
		}
		if (a == ACT_FAST_FORWARD) {
			app.fastForwardOn = !app.fastForwardOn && app.loaded;
			osd("Fast-Forward %s", app.fastForwardOn ? "On" : "Off");
		} else {
			actionFromPad = true;
			doAction((enum Action) a);
			actionFromPad = false;
		}
	}
}

// The keyboard on a core's own keyboard: a key as libretro names it (the same as SDL's for the
// printable ones), its modifiers, and the characters typed, each a key press of its own.
static unsigned retroKey(SDL_Keycode key) {
	if (key >= 32 && key < 127) {
		return (unsigned) key;
	}
	switch (key) {
	case SDLK_BACKSPACE: return RETROK_BACKSPACE;
	case SDLK_TAB: return RETROK_TAB;
	case SDLK_RETURN: return RETROK_RETURN;
	case SDLK_ESCAPE: return RETROK_ESCAPE;
	case SDLK_DELETE: return RETROK_DELETE;
	case SDLK_UP: return RETROK_UP;
	case SDLK_DOWN: return RETROK_DOWN;
	case SDLK_LEFT: return RETROK_LEFT;
	case SDLK_RIGHT: return RETROK_RIGHT;
	case SDLK_HOME: return RETROK_HOME;
	case SDLK_END: return RETROK_END;
	case SDLK_PAGEUP: return RETROK_PAGEUP;
	case SDLK_PAGEDOWN: return RETROK_PAGEDOWN;
	case SDLK_INSERT: return RETROK_INSERT;
	case SDLK_PRINTSCREEN: return RETROK_PRINT;
	case SDLK_SCROLLLOCK: return RETROK_SCROLLOCK;
	case SDLK_CAPSLOCK: return RETROK_CAPSLOCK;
	case SDLK_LSHIFT: return RETROK_LSHIFT;
	case SDLK_RSHIFT: return RETROK_RSHIFT;
	case SDLK_LCTRL: return RETROK_LCTRL;
	case SDLK_RCTRL: return RETROK_RCTRL;
	case SDLK_LALT: return RETROK_LALT;
	case SDLK_RALT: return RETROK_RALT;
	case SDLK_KP_ENTER: return RETROK_KP_ENTER;
	case SDLK_KP_PLUS: return RETROK_KP_PLUS;
	case SDLK_KP_MINUS: return RETROK_KP_MINUS;
	case SDLK_KP_MULTIPLY: return RETROK_KP_MULTIPLY;
	case SDLK_KP_DIVIDE: return RETROK_KP_DIVIDE;
	case SDLK_KP_EQUALS: return RETROK_KP_EQUALS;
	case SDLK_KP_PERIOD: return RETROK_KP_PERIOD;
	}
	if (key >= SDLK_F1 && key <= SDLK_F12) {
		return RETROK_F1 + (unsigned) (key - SDLK_F1);
	}
	if (key >= SDLK_KP_1 && key <= SDLK_KP_9) {
		return RETROK_KP1 + (unsigned) (key - SDLK_KP_1);
	}
	return key == SDLK_KP_0 ? RETROK_KP0 : RETROK_UNKNOWN;
}

// The modifiers as the key event had them (not as they are when it's handled, which may be later)
static uint16_t retroModifiers(Uint16 mod) {
	return (mod & KMOD_SHIFT ? RETROKMOD_SHIFT : 0) | (mod & KMOD_CTRL ? RETROKMOD_CTRL : 0) |
	       (mod & KMOD_ALT ? RETROKMOD_ALT : 0) | (mod & KMOD_GUI ? RETROKMOD_META : 0) |
	       (mod & KMOD_CAPS ? RETROKMOD_CAPSLOCK : 0) | (mod & KMOD_NUM ? RETROKMOD_NUMLOCK : 0);
}

// Where a real mouse's event is, in the renderer's pixels, and whether that's over the picture.
static bool mouseOverPicture(int x, int y) {
	int ww, wh, width, height;
	SDL_GetWindowSize(app.window, &ww, &wh);
	drawSize(&width, &height);
	mouseAt[0] = ww ? (float) x * width / ww : 0;
	mouseAt[1] = wh ? (float) y * height / wh : 0;
	mouseSeen = true;
	SDL_Rect const r = app.pictureRect;
	return mouseAt[0] >= r.x && mouseAt[0] < r.x + r.w && mouseAt[1] >= r.y && mouseAt[1] < r.y + r.h;
}

// The keys held and the mouse, for the core. Returns whether the event is the game's alone: the
// captured mouse's, and a light gun's right and middle buttons, which would open the menu.
static bool coreInputEvent(const SDL_Event* event) {
	switch (event->type) {
	case SDL_KEYDOWN:
	case SDL_KEYUP: {
		unsigned const key = retroKey(event->key.keysym.sym);
		if (key < RETROK_LAST) {
			keysHeld[key] = event->type == SDL_KEYDOWN;
		}
		return false;
	}
	case SDL_WINDOWEVENT:
		if (event->window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
			memset(keysHeld, 0, sizeof(keysHeld));
			mouseButtons = 0;
			mouseFree();
		}
		return false;
	case SDL_MOUSEMOTION:
		if (event->motion.which == SDL_TOUCH_MOUSEID) {
			return false;
		}
		if (mouseCaptured) {
			mouseMoved[0] += event->motion.xrel;
			mouseMoved[1] += event->motion.yrel;
			return true;
		}
		mouseOverPicture(event->motion.x, event->motion.y);
		return false;
	case SDL_MOUSEBUTTONDOWN:
	case SDL_MOUSEBUTTONUP: {
		if (event->button.which == SDL_TOUCH_MOUSEID || event->button.button > SDL_BUTTON_X2) {
			return false;
		}
		bool const down = event->type == SDL_MOUSEBUTTONDOWN;
		uint8_t const bit = (uint8_t) (1u << event->button.button);
		mouseButtons = (uint8_t) (down ? mouseButtons | bit : mouseButtons & ~bit);
		if (mouseCaptured) {
			return true;
		}
		bool const over = mouseOverPicture(event->button.x, event->button.y);
		if (down && over && event->button.button == SDL_BUTTON_LEFT && app.loaded && !app.menuOpen && !netRunning() &&
		    askedLately(mouseAsked) && SDL_SetRelativeMouseMode(SDL_TRUE) == 0) {
			mouseCaptured = true;
			mouseButtons = (uint8_t) (mouseButtons & ~bit);
			mouseMoved[0] = mouseMoved[1] = 0;
			if (settings.hotkeys[ACT_MENU]) {
				osd("The mouse plays the game; %s frees it", scancodeName(settings.hotkeys[ACT_MENU]));
			} else {
				osd("The mouse plays the game; the menu frees it");
			}
			return true;
		}
		return app.loaded && !app.menuOpen && askedLately(gunAsked) && event->button.button != SDL_BUTTON_LEFT;
	}
	}
	return false;
}

// The first character of UTF-8 text
static uint32_t firstCharacter(const char* text) {
	const unsigned char* t = (const unsigned char*) text;
	if (t[0] < 0x80) {
		return t[0];
	}
	if ((t[0] & 0xE0) == 0xC0 && t[1]) {
		return (uint32_t) (t[0] & 0x1F) << 6 | (t[1] & 0x3F);
	}
	if ((t[0] & 0xF0) == 0xE0 && t[1] && t[2]) {
		return (uint32_t) (t[0] & 0x0F) << 12 | (uint32_t) (t[1] & 0x3F) << 6 | (t[2] & 0x3F);
	}
	return 0;
}

// While typing, the keyboard's keys go to the core, all but the Typing hotkey's, which switches back
// to the buttons; the menu still opens from a controller, the mouse or Back.
static bool typingEvent(const SDL_Event* event) {
	static Uint16 typedWith;
	if (!app.typing || !app.keyboard || !app.loaded || app.menuOpen) {
		return false;
	}
	if (!SDL_IsTextInputActive()) {
		SDL_StartTextInput();
	}
	switch (event->type) {
	case SDL_KEYDOWN:
	case SDL_KEYUP:
		if (event->key.keysym.scancode == SDL_SCANCODE_AC_BACK) {
			return false;
		}
		if (event->key.keysym.scancode == settings.hotkeys[ACT_KEYBOARD]) {
			if (event->type == SDL_KEYDOWN && !event->key.repeat) {
				doAction(ACT_KEYBOARD);
			}
			return true;
		}
		if (event->type == SDL_KEYDOWN) {
			typedWith = event->key.keysym.mod;
		}
		if (!event->key.repeat) {
			app.keyboard(event->type == SDL_KEYDOWN, retroKey(event->key.keysym.sym), 0, retroModifiers(event->key.keysym.mod));
		}
		return true;
	case SDL_TEXTINPUT: {
		// Text comes after the key press that typed it, with that press's modifiers
		uint32_t const character = firstCharacter(event->text.text);
		if (character) {
			app.keyboard(true, RETROK_UNKNOWN, character, retroModifiers(typedWith));
		}
		return true;
	}
	}
	return false;
}

// An event the menus didn't take: quitting, a file dropped on the window to load, controllers
// plugged in or out, hotkeys, and a right-click for the menu.
static void handleEvent(const SDL_Event* given) {
	SDL_Event placed = *given;
	if (given->type == SDL_CONTROLLERBUTTONDOWN) {
		lastPressed = given->cbutton.which;
	}
	if (given->type == SDL_CONTROLLERBUTTONDOWN || given->type == SDL_CONTROLLERBUTTONUP) {
		placed.cbutton.button = (Uint8) facePlace(SDL_GameControllerFromInstanceID(given->cbutton.which), given->cbutton.button);
	}
	SDL_Event const* const event = &placed;
	if (coreInputEvent(event) || typingEvent(event)) {
		return;
	}
	if (uiEvent(event) || touchEvent(event)) {
		return;
	}
	switch (event->type) {
	case SDL_QUIT:
		app.running = false;
		break;
	// Android may end an app it has sent to the background without a word, so its save, and the state
	// when Save and Load State on Exit and Start is on, are written as on quitting.
	case SDL_APP_WILLENTERBACKGROUND:
		if (app.loaded && settings.autoState && app.states && !cheevosHardcore() && !netInHostsGame() && !app.hostsGame) {
			saveState(-1);
		}
		writeSaves();
		break;
	case SDL_APP_DIDENTERFOREGROUND:
		osdClear();
		break;
	case SDL_DROPFILE:
		loadGame(event->drop.file);
		SDL_free(event->drop.file);
		break;
	case SDL_CONTROLLERDEVICEADDED:
	case SDL_CONTROLLERDEVICEREMOVED:
		setPadForPort();
		break;
	case SDL_KEYDOWN:
		if (!event->key.repeat) {
			for (int a = 0; a < ACTIONS; ++a) {
				if (settings.hotkeys[a] && event->key.keysym.scancode == settings.hotkeys[a] && a != ACT_FAST_FORWARD && a != ACT_REWIND) {
					doAction((enum Action) a);
				}
			}
			if (event->key.keysym.sym == SDLK_RETURN && (event->key.keysym.mod & KMOD_ALT)) {
				doAction(ACT_FULLSCREEN);
			}
			if (event->key.keysym.scancode == SDL_SCANCODE_AC_BACK) {
				uiOpenMenu();
			}
		}
		break;
	case SDL_CONTROLLERBUTTONDOWN:
		padPressed(event->cbutton.which, event->cbutton.button);
		break;
	case SDL_CONTROLLERAXISMOTION:
		if (event->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || event->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
			int const port = portOf(event->caxis.which);
			int const side = event->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
			static bool down[PORTS][2];
			bool const now = event->caxis.value > 16384;
			if (port >= 0 && now != down[port][side]) {
				down[port][side] = now;
				if (now) {
					padPressed(event->caxis.which, side ? PAD_RIGHT_TRIGGER : PAD_LEFT_TRIGGER);
				}
			}
		}
		break;
	case SDL_MOUSEBUTTONDOWN:
		if (event->button.button == SDL_BUTTON_RIGHT) {
			uiOpenMenu();
		}
		break;
	}
}

// The held hotkeys: fast forward and rewind.
static bool actionHeld(enum Action action) {
	if (app.menuOpen) {
		return false;
	}
	const Uint8* keys = SDL_GetKeyboardState(NULL);
	bool held = !app.typing && settings.hotkeys[action] && keys[settings.hotkeys[action]];
	// A controller's Fast-Forward turns on and off instead.
	for (int port = 0; port < PORTS && action != ACT_FAST_FORWARD; ++port) {
		SDL_GameController* const pad = app.pads[port];
		int const hotkey = hotkeyOf(pad), second = settings.padHotkeys[action];
		if (second != PAD_NONE && second != hotkey && padHeld(pad, hotkey) && padHeld(pad, second)) {
			heldBack[port] |= padBit(hotkey) | padBit(second);
			held = true;
		}
	}
	return held;
}

// Reads the settings and arguments, opens the window, sound and controllers, then runs the game until
// Quit, writing the saves every five seconds.
int main(int argc, char** argv) {
	const char* game = NULL;
	unsigned benchmarkFrames = 0;
	const char* benchmarkPath = NULL;
	bool benchmarkPaced = false;
	const char* connectTo = NULL;
	// --no-cartridge: no game, the core's cartridge out, for Save Manager or a single-pak game.
	bool noCartridge = false;
	bool listControllers = false;
	// Hosting from the command line: --host links as Link Mode says; --host-off, --host-together and
	// --host-separate as they say.
	bool host = false;
	const char* hostLink = NULL;
#ifdef __ANDROID__
	// On Android, arq_gba's folder is at the shared storage's top, where a file manager reaches it, and
	// the game list starts there.
	const char* const shared = !access("/storage/emulated/0", R_OK) || !getenv("EXTERNAL_STORAGE") ? "/storage/emulated/0" : getenv("EXTERNAL_STORAGE");
	setenv("HOME", shared, 1);
	setenv("XDG_CONFIG_HOME", shared, 1);
	setenv("XDG_DATA_HOME", shared, 1);
#endif
	// The settings, then the arguments over them.
	settingsDefaults();
	if (appHooks.settingsDefaults) {
		appHooks.settingsDefaults();
	}
	// The folders the app had as armgba, before it was arq_gba.
	arqMigrateApp(APP_ID);
	dataDirectory(configDirectory, "XDG_CONFIG_HOME", ".config", "");
	dataDirectory(ownSystemDirectory, "XDG_CONFIG_HOME", ".config", "/system");
	dataDirectory(ownSaveDirectory, "XDG_DATA_HOME", ".local/share", "/saves");
	dataDirectory(ownStateDirectory, "XDG_DATA_HOME", ".local/share", "/states");
	dataDirectory(ownShotDirectory, "XDG_DATA_HOME", ".local/share", "/screenshots");
	snprintf(saveDirectory, PATH_SIZE, "%s", ownSaveDirectory);
	dataDirectory(cheatDirectory, "XDG_DATA_HOME", ".local/share", "/cheats");
	settingsRead();
	chooseFolders();
	netInit();
	optionsReadSaved();
	for (int i = 1; i < argc; ++i) {
		if ((!strcmp(argv[i], "--benchmark") || !strcmp(argv[i], "--benchmark-paced")) && i + 2 < argc) {
			benchmarkPaced = !strcmp(argv[i], "--benchmark-paced");
			char* end;
			unsigned long count = strtoul(argv[++i], &end, 10);
			if (!count || *end || count > UINT32_MAX) { fprintf(stderr, "Invalid benchmark frame count\n"); return 1; }
			benchmarkFrames = (unsigned) count;
			benchmarkPath = argv[++i];
		} else if (!strcmp(argv[i], "--fullscreen")) {
			settings.fullscreen = true;
		} else if (!strcmp(argv[i], "--scale") && i + 1 < argc) {
			int const scale = atoi(argv[++i]);
			settings.scale = SDL_max(1, SDL_min(8, scale));
		} else if (!strcmp(argv[i], "--host")) {
			host = true;
		} else if (!strncmp(argv[i], "--host-", 7)) {
			host = true;
			hostLink = argv[i] + 7;
		} else if (!strcmp(argv[i], "--connect") && i + 1 < argc) {
			connectTo = argv[++i];
		} else if (!strcmp(argv[i], "--no-cartridge")) {
			noCartridge = true;
		} else if (!strcmp(argv[i], "--port") && i + 1 < argc) {
			settings.netPort = atoi(argv[++i]);
		} else if (!strcmp(argv[i], "--controllers")) {
			listControllers = true;
		} else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			printf("usage: " APP_ID " [--fullscreen] [--scale N] [--host | --host-off | --host-together | --host-separate | --connect ADDRESS] [--no-cartridge] [--port N] [--controllers] [--benchmark FRAMES CSV] [game]\n\n"
			       "Esc, the controller's Guide button or a right-click opens the menu, where everything else is.\n"
			       "Settings: ~/.config/" APP_ID "; saves, states, screenshots and cheats: ~/.local/share/" APP_ID ".\n");
			return 0;
		} else {
			game = argv[i];
		}
	}

	// Android's Back opens the menu instead of leaving, and the phone's tilt isn't a controller.
	SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
	SDL_SetHint(SDL_HINT_ACCELEROMETER_AS_JOYSTICK, "0");
	// Nintendo controllers by place too, as RetroArch has them.
	SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
		fprintf(stderr, APP_ID ": %s\n", SDL_GetError());
		return 1;
	}
	osdClear();
	if (appHooks.start) {
		appHooks.start();
	}
	if (listControllers) {
		// Each joystick SDL sees: its GUID, whether a mapping makes it a controller, its name, and for a
		// controller its mapping's name and the letters its face buttons are taken to have.
		static const char* const letters[] = { "unknown, by position", "Xbox", "Nintendo", "PlayStation" };
		for (int i = 0; i < SDL_NumJoysticks(); ++i) {
			char guid[33];
			SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i), guid, sizeof(guid));
			printf("%s %s %s", guid, SDL_IsGameController(i) ? "mapped  " : "unmapped", SDL_JoystickNameForIndex(i));
			SDL_GameController* const pad = SDL_IsGameController(i) ? SDL_GameControllerOpen(i) : NULL;
			if (pad) {
				printf(" (%s; letters: %s)", SDL_GameControllerName(pad), letters[faceOf(pad)]);
				SDL_GameControllerClose(pad);
			}
			printf("\n");
		}
		return 0;
	}
	int width = APP_WINDOW_WIDTH * settings.scale, height = APP_WINDOW_HEIGHT * settings.scale;
	bool vsyncBeforeBenchmark = settings.vsync;
	if (benchmarkFrames && !benchmarkPaced) settings.vsync = false;
	if (settings.fullscreen) {
		fitDisplay(&width, &height);
	}
	Uint32 const flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | (settings.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
	app.window = SDL_CreateWindow(APP_NAME, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height, flags | drawWindowFlags());
	// If SDL can't make a Vulkan window because its video driver has no Vulkan, make one for SDL's
	// renderer instead.
	if (!app.window && drawWindowFlags()) {
		fprintf(stderr, APP_ID ": Vulkan: %s; SDL's renderer draws instead\n", SDL_GetError());
		app.window = SDL_CreateWindow(APP_NAME, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height, flags);
	}
	if (!app.window) {
		fprintf(stderr, APP_ID ": %s\n", SDL_GetError());
		return 1;
	}
	if (!drawStart() || !uiInit()) {
		fprintf(stderr, APP_ID ": %s\n", SDL_GetError());
		return 1;
	}

	retro_set_environment(environment);
	// The core's calls back.
	retro_set_video_refresh(videoRefresh);
	retro_set_audio_sample(audioSample);
	retro_set_audio_sample_batch(audioBatch);
	retro_set_input_poll(inputPoll);
	retro_set_input_state(inputState);

	openAudio(AUDIO_RATE);
	bytesPerFrame = (unsigned) (audioRate / app.frameRate) * 4;

	// A game given loads, and hosts or joins if asked; without one, the menu opens.
	cheevosInit();
	setPadForPort();
	if (connectTo && (noCartridge || !game)) {
		netJoin(connectTo, noCartridge);
	} else if (host && noCartridge) {
		if (loadNoCartridge()) {
			netHost(NULL);
		}
	} else if (game && loadGame(game)) {
		if (host) {
			netHost(hostLink);
		} else if (connectTo) {
			netJoin(connectTo, false);
		}
	} else {
		uiOpenMenu();
	}

	// The main loop: events, then the frames due, then the picture.
	Uint64 const frequency = SDL_GetPerformanceFrequency();
	double frameTicks = frequency / app.frameRate;
	Uint64 last = SDL_GetPerformanceCounter(), fpsSince = last;
	double owed = 0;
	// With vsync, the screen's refresh as measured between passes (in counter ticks; 0 until a few have
	// been), and the refreshes counted toward the next frame while locked to them.
	double refreshTicks = 0;
	int refreshSamples = 0, refreshesOwed = 0;
	unsigned frame = 0, fpsFrames = framesDrawn;
	FILE* benchmark = benchmarkPath ? fopen(benchmarkPath, "w") : NULL;
	if (benchmarkPath && (!benchmark || !app.loaded)) {
		fprintf(stderr, "Benchmark needs a loaded game and a writable CSV path\n");
		if (benchmark) fclose(benchmark);
		unloadGame(); SDL_Quit(); return 1;
	}
	if (benchmark) fputs("frame,run_ms,present_ms,total_ms,width,height,elapsed_ms\n", benchmark);
	unsigned benchmarkFirst = framesDrawn;
	Uint64 benchmarkStart = SDL_GetPerformanceCounter();
	app.running = true;
	while (app.running) {
		Uint64 passStart = benchmark ? SDL_GetPerformanceCounter() : 0;
		SDL_Event event;
		while (SDL_PollEvent(&event)) {
			handleEvent(&event);
		}
		quitHeld();
		app.fastForward = actionHeld(ACT_FAST_FORWARD) || app.fastForwardOn || coreFastForward;
		if (benchmark) app.fastForward = false;
		app.rewinding = settings.rewind && app.states && !cheevosHardcore() && !netRunning() && actionHeld(ACT_REWIND);
		memset(buttonsRead, 0, sizeof(buttonsRead));
		if (mouseCaptured && (app.menuOpen || !app.loaded || netRunning() || (!app.paused && !askedLately(mouseAsked)))) {
			mouseFree();
		}
		cheevosIdle();
		netScanIdle();
		// Paused, in the menus or without a game: only the picture. Netplay runs on behind the menus.
		bool const idle = !app.loaded || ((app.paused || app.menuOpen) && !netRunning());
		if (idle) {
			if (!app.loaded && netRunning()) {
				netIdle();
			}
			present();
			if (!settings.vsync) {
				SDL_Delay(16);
			}
			last = SDL_GetPerformanceCounter();
			owed = 0;
			continue;
		}
		// How many frames are due. With vsync and a screen whose refresh is within 1% of a whole multiple
		// of the game's rate (60 or 120 Hz for a 59.73 Hz game), one frame every so many refreshes,
		// counted whole, so none is shown twice or skipped as the two rates drift apart (every few
		// seconds at 60 Hz); the game runs that little faster, its sound resampled to match. With vsync
		// otherwise (or in netplay, which keeps the game's own rate), as the time passes; without, one,
		// then the sound sets the pace.
		Uint64 const now = SDL_GetPerformanceCounter();
		double const elapsed = (double) (now - last);
		frameTicks = frequency / app.frameRate;
		int due = 1;
		gameSpeed = 1;
		if (settings.vsync) {
			// A refresh's length, from passes that look like one (not a stall, nor a present that didn't wait)
			if (elapsed > frameTicks / 5 && elapsed < frameTicks * 1.5 &&
			    (!refreshTicks || (elapsed > refreshTicks * 0.75 && elapsed < refreshTicks * 1.25))) {
				refreshTicks = refreshTicks ? refreshTicks + (elapsed - refreshTicks) * (refreshSamples < 60 ? 0.1 : 0.01) : elapsed;
				++refreshSamples;
			} else if (elapsed < frameTicks / 5) {
				// Presents not waiting for the screen: measured again
				refreshTicks = 0;
				refreshSamples = 0;
			}
			int const every = refreshTicks ? (int) (frameTicks / refreshTicks + 0.5) : 0;
			bool const locked = refreshSamples >= 30 && every >= 1 && !netRunning() &&
			                    fabs(frameTicks / (every * refreshTicks) - 1) < 0.01;
			if (locked) {
				refreshesOwed += SDL_max(1, (int) (elapsed / refreshTicks + 0.5));
				due = SDL_min(refreshesOwed / every, 4);
				refreshesOwed %= every;
				gameSpeed = frameTicks / (every * refreshTicks);
				owed = 0;
			} else {
				owed += elapsed / frameTicks;
				due = (int) owed;
				owed -= due;
				due = SDL_min(due, 4);
				refreshesOwed = 0;
			}
		}
		last = now;
		// Fast forward: as many frames as a 60th of a second takes, up to Fast-Forward Speed's, or 12. Only
		// the one that looks like the last before the picture is shown is drawn (every one while
		// recording); the core may leave the others' pictures out.
		Uint64 runStart = benchmark ? SDL_GetPerformanceCounter() : 0;
		if (app.fastForward && !netRunning()) {
			due = 0;
			Uint64 const until = now + frequency / 60;
			int const most = settings.fastForward ? settings.fastForward : 12;
			Uint64 took = 0;
			while (SDL_GetPerformanceCounter() < until && due < most) {
				Uint64 const start = SDL_GetPerformanceCounter();
				bool const shown = recording() || due == most - 1 || start + 2 * took >= until;
				int const av = app.avEnable;
				if (!shown) {
					app.avEnable &= ~RETRO_AV_ENABLE_VIDEO;
				}
				runFrames();
				if (!shown) {
					app.avEnable = av;
					++framesDrawn;
				}
				took = SDL_GetPerformanceCounter() - start;
				++due;
			}
		} else {
			for (int i = 0; i < due; ++i) {
				runFrames();
			}
		}
		Uint64 runEnd = benchmark ? SDL_GetPerformanceCounter() : 0;
		// The frames drawn, not the passes here: netplay's waits and rollbacks draw none.
		if (now - fpsSince > frequency) {
			app.fps = (framesDrawn - fpsFrames) * (double) frequency / (now - fpsSince);
			fpsFrames = framesDrawn;
			fpsSince = now;
		}
		present();
		if (++frame % 300 == 0) {
			writeSaves();
		}
		if (benchmark) {
			Uint64 end = SDL_GetPerformanceCounter();
			fprintf(benchmark, "%u,%.6f,%.6f,%.6f,%d,%d,%.6f\n", framesDrawn - benchmarkFirst,
				(runEnd - runStart) * 1000.0 / frequency, (end - runEnd) * 1000.0 / frequency,
				(end - passStart) * 1000.0 / frequency, app.gameWidth, app.gameHeight, (end - benchmarkStart) * 1000.0 / frequency);
			if (framesDrawn - benchmarkFirst >= benchmarkFrames) app.running = false;
			if (!benchmarkPaced) continue;
		}
		// Rewinding makes no sound, so then the clock sets the pace.
		if (!settings.vsync && !app.fastForward && audio && !app.rewinding) {
			while (SDL_GetQueuedAudioSize(audio) > bytesPerFrame * (unsigned) settings.latency) {
				SDL_Delay(1);
			}
		} else if (!settings.vsync && !app.fastForward) {
			Uint64 const until = now + (Uint64) frameTicks;
			while (SDL_GetPerformanceCounter() < until) {
				SDL_Delay(1);
			}
		}
	}
	if (benchmark) {
		double seconds = (SDL_GetPerformanceCounter() - benchmarkStart) / (double) frequency;
		fprintf(stderr, "Benchmark: %u frames in %.3f seconds (%.2f FPS)\n", framesDrawn - benchmarkFirst, seconds,
			(framesDrawn - benchmarkFirst) / seconds);
		fclose(benchmark);
	}
	// Quitting: the game's save, the settings and the options are written.
	unloadGame();
	if (benchmark) settings.vsync = vsyncBeforeBenchmark;
	settingsWrite();
	optionsWrite();
	if (audio) {
		SDL_CloseAudioDevice(audio);
	}
	drawStop();
	SDL_Quit();
	return 0;
}
