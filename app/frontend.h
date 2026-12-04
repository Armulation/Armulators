/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// arq_gba, arqGBA's own frontend: what its files share. main.c runs the core; settings.c keeps the
// frontend's settings and the core's options; ui.c draws the menus and messages; play.c has save
// states, rewind, run-ahead, screenshots and recording; cheats.c, net.c and cheevos.c the rest.

#pragma once

#include "app-info.h"
#include "libretro.h"
#include "../libretro/vulkan-present.h"

#include <SDL.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
	PATH_SIZE = 4096,
	NAME_SIZE = 256,
	// A directory, a file name and its extension.
	FILE_SIZE = PATH_SIZE + NAME_SIZE + 16,
	PORTS = 4,
	// The systems the app's games are for (app.cmake).
	CONSOLES = APP_SYSTEM_COUNT,
	BUTTONS = 16,
	// The keyboard's too: up, down, left and right of the left stick, then of the right one, when
	// app.cmake gives them keys.
	STICK_KEYS = 8,
	KEYS = BUTTONS + STICK_KEYS,
	// In libretro's order: B is the first button, A the ninth.
	BUTTON_B = 0,
	BUTTON_A = 8,
	RECENT_MAX = 15,
	SLOTS = 100,
	OPTIONS_MAX = 160,
	AUDIO_RATE = 32768,
};

#define FRAME_RATE (16777216.0 / 280896.0)

// What the user can do outside the game, each on a key and, if bound, a controller button.
enum Action {
	ACT_MENU,
	ACT_FAST_FORWARD,
	ACT_REWIND,
	ACT_PAUSE,
	ACT_SAVE_STATE,
	ACT_LOAD_STATE,
	ACT_SLOT_PREVIOUS,
	ACT_SLOT_NEXT,
	ACT_SCREENSHOT,
	ACT_RECORD,
	ACT_FULLSCREEN,
	ACT_RESET,
	ACT_QUIT,
	ACT_FPS,
	// For a core with a keyboard of its own (a computer's): the keyboard types on it, or plays the buttons
	ACT_KEYBOARD,
	ACTIONS,
};

enum Filter {
	FILTER_SHARP,
	FILTER_SMOOTH,
	FILTER_SHARP_SMOOTH,
	// Qualcomm's Snapdragon Game Super Resolution 1 (app/gfx/sgsr.frag). It's smooth with sharpened
	// edges, for 3D pictures drawn smaller than the window. It falls back to Smooth where it can't run
	// (SDL's renderer, GL without texture gathers).
	FILTER_SGSR,
	FILTERS,
};

// The Video Driver setting, used the next time the app starts. Vulkan and OpenGL are gfx's, in an app
// built with it (APP_GFX), and fall back to SDL's renderer when the GPU can't run them. SDL's renderer
// uses its own OpenGL, GLES or software driver. The numbers are the settings file's, which is why
// OpenGL comes after SDL's renderer.
enum VideoDriver { VIDEO_VULKAN, VIDEO_SDL, VIDEO_GL, VIDEO_DRIVERS };

// The menus' accent colors.
enum { ACCENTS = 11 };
// The descriptor's accent color (APP_ACCENT), the default, as its number.
int accentDefault(void);

// A controller binding: a button, a trigger past half way, or a stick direction (PAD_STICK plus its
// axis, SDL's left X and Y and right X and Y, times two, plus one for the positive way: right, down).
enum {
	PAD_NONE = -1,
	// The Hotkey on Auto: Home on a controller that has one, otherwise Select.
	PAD_AUTO = -2,
	PAD_LEFT_TRIGGER = 100,
	PAD_RIGHT_TRIGGER = 101,
	PAD_STICK = 200,
	PAD_STICK_END = PAD_STICK + 8,
};

struct Settings {
	int scale;
	bool fullscreen;
	bool integerScale;
	bool stretch;
	bool vsync;
	int filter;
	int videoDriver;
	bool showFps;
	int volume;
	int latency;
	int runahead;
	bool rewind;
	int rewindMegabytes;
	bool autoState;
	SDL_Scancode keys[KEYS];
	// A controller's bindings for the game's buttons, then (with stick keys) for pushing the sticks each
	// way, PAD_NONE for none; and a second, alternate one for each.
	int pad[KEYS];
	int padAlt[KEYS];
	SDL_Scancode hotkeys[ACTIONS];
	// A controller's hotkeys: the Hotkey held with each action's own button, as on ROCKNIX.
	int padHotkey;
	int padHotkeys[ACTIONS];
	char nickname[32];
	char host[128];
	int netPort;
	int inputDelay;
	char cheevosUser[64];
	char cheevosToken[64];
	bool hardcore;
	// The last game's folder.
	char directory[PATH_SIZE];
	// The Games folder and its consoles' (Game Boy, Game Boy Color, Game Boy Advance): "" for Auto, found
	// by name, or a folder chosen.
	char gamesFolder[PATH_SIZE];
	char consoleFolders[CONSOLES][PATH_SIZE];
	// The Folders: "" for Auto (ROCKNIX's on ROCKNIX, the app's elsewhere), APP_ID for the app's, for
	// saves "beside" for each game's folder, or a folder typed in.
	char biosFolder[PATH_SIZE];
	char saveFolder[PATH_SIZE];
	char stateFolder[PATH_SIZE];
	char shotFolder[PATH_SIZE];
	// Fast-Forward Speed: times as fast, 0 for as fast as it goes (up to 12).
	int fastForward;
	bool showMessages;
	// On-Screen Controls (Android), shown while no controller is connected.
	bool touchControls;
	// Swap A/B and X/Y: off, A is the right face button, as on a Game Boy and in RetroArch; on, A is
	// the bottom one, on every controller.
	bool swapFaceButtons;
	// Quit Twice: the Quit hotkey's first press only asks for another. Quit Hold: the seconds (0 to 5) the
	// controller's quitting press is held, so a quick press of its buttons reaches the game.
	bool quitTwice;
	int quitHold;
	// Each player's controller, as SDL's GUID, put back in its place when it connects; "" for any.
	char playerPads[PORTS][33];
	// What's in each player's port for the core (libretro's device ids, from its controller info), given
	// once a game has loaded: its first device until another is chosen.
	unsigned portDevices[PORTS];
	// The menus' look: the accent color, their size as a percentage, and how far the game behind them
	// is dimmed (0 to 2).
	int accent;
	int menuSize;
	int dim;
};

struct Option {
	char* key;
	char* value;
	char* defaultValue;
	char* description;
	// What it does, a sentence or two, shown under the menu.
	char* info;
	char* category;
	char** values;
	char** labels;
	int valueCount;
	bool visible;
};

struct Category {
	char* key;
	char* description;
	// What it holds, a sentence, shown under the menu.
	char* info;
};

extern struct Settings settings;
extern struct Option options[OPTIONS_MAX];
extern int optionCount;
extern struct Category categories[32];
extern int categoryCount;
extern bool optionsChanged;

extern const char* actionNames[ACTIONS];
// The buttons' and stick keys' names, NULL for those the core doesn't use (app.cmake).
extern const char* const buttonNames[KEYS];

// Directories, made at start.
extern char configDirectory[PATH_SIZE];
// The BIOS, save, state and screenshot folders in use, chosen by the Folders settings (the save folder
// as each game loads), and arqGBA's own.
extern char systemDirectory[PATH_SIZE];
// The Games folder and its consoles' as chosen, "" for a console's not found.
extern char gamesDirectory[PATH_SIZE];
extern char consoleDirectories[CONSOLES][PATH_SIZE];
extern const char* const consoleNames[CONSOLES];
// Their keys: each one's Games folder setting is <key>_folder.
extern const char* const consoleKeys[CONSOLES];
extern char ownSystemDirectory[PATH_SIZE];
extern char saveDirectory[PATH_SIZE];
extern char ownSaveDirectory[PATH_SIZE];
extern char stateDirectory[PATH_SIZE];
extern char ownStateDirectory[PATH_SIZE];
extern char shotDirectory[PATH_SIZE];
extern char ownShotDirectory[PATH_SIZE];
extern char cheatDirectory[PATH_SIZE];

// main.c
struct App {
	SDL_Window* window;
	SDL_Renderer* renderer;
	SDL_Texture* game;
	int gameWidth, gameHeight;
	enum retro_pixel_format format;  // the displayed picture's format (hardware readback is XRGB8888)
	struct retro_game_geometry geometry;
	// Where the game's picture was last drawn, in the renderer's pixels.
	SDL_Rect pictureRect;
	// The core's frame rate and sound rate (its av info): frames run at that rate, and the sound
	// device is opened at the sound rate.
	double frameRate, soundRate;
	// The last picture as the core gave it, for screenshots and recording. When the core drew it on the
	// GPU and it's shown from there, it's stale until pictureRead reads it back.
	uint8_t* picture;
	size_t picturePitch;
	// The game's texture scales smoothly (the Smooth filter), as it was made.
	bool gameSmooth;
	bool hardwareTexture;
	bool pictureStale;
	bool loaded;
	// The core saves states (its state size isn't 0), which states, rewind, run-ahead and netplay need.
	bool states;
	// The core starts with no game (Save Manager, single-pak link play), and started so.
	bool noGame;
	// The core started with no game, a Game Boy Advance with its cartridge out.
	bool noCartridge;
	// The game ran a session this device joined in Off or Together, the host's game, so no state of it
	// is kept on exit.
	bool hostsGame;
	// The game is closing, so a session ending doesn't play it on.
	bool closing;
	char gamePath[PATH_SIZE];
	char gameName[NAME_SIZE];
	const void* gameData;
	size_t gameSize;
	bool paused;
	bool menuOpen;
	// The core's keyboard (RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK), and whether the keyboard types on it
	// rather than playing the buttons
	retro_keyboard_event_t keyboard;
	bool typing;
	bool running;
	bool fastForward;
	// Fast-forward turned on by the controller's hotkey, until it's pressed again.
	bool fastForwardOn;
	bool rewinding;
	int slot;
	// What the core may put out now: RETRO_AV_ENABLE_* bits, cleared while a frame is run again.
	int avEnable;
	// What the states saved now are for, as the core is told: kept in a file, or only for this session
	// (rewind, run-ahead and Undo Load State), which the core may save exactly.
	int stateContext;
	double fps;
	SDL_GameController* pads[PORTS];
};
extern struct App app;

bool loadGame(const char* path);
// The most files loaded together.
enum { TOGETHER = 4 };
// The core's loads of files that go together (libretro's subsystems), NULL when it has none;
// loadTogether loads with one, paths[i] being each of its files (empty for one left out).
const struct retro_subsystem_info* coreSubsystems(void);
bool loadTogether(const struct retro_subsystem_info* with, char paths[][PATH_SIZE]);
bool loadedTogether(void);
// The devices the core takes in a port (libretro's controller info) and how many; NULL when it names none.
const struct retro_controller_description* corePortDevices(unsigned port, unsigned* count);
// Gives the core each port's device from the settings, as RetroArch does once a game has loaded.
void portDevicesGive(void);
// This game's own core options and controls (games/<name>.cfg): taken up as it loads when it has them,
// the shared ones back as it closes; Keep starts them from the settings as they are, or deletes them.
void gameSettingsStart(const char* name);
void gameSettingsEnd(void);
bool gameSettingsOwn(void);
void gameSettingsKeep(bool keep);
bool loadNoCartridge(void);
void unloadGame(void);
// The core's discs (libretro's disk control), when it has them; the members the older interface
// lacks are NULL. discAdd adds a file as a new disc and puts it in, as RetroArch's Load New Disc
// does; discInsert takes the disc in out and puts disc index in.
extern struct retro_disk_control_ext_callback discs;
extern bool haveDiscs;
bool discAdd(const char* path);
void discInsert(unsigned index);
void recreateRenderer(void);
void applyWindowSize(void);
// The game's picture drawn into to with the filter: Sharp Smooth scales it by whole numbers first.
void drawPicture(SDL_Rect to);
void refreshShownOptions(void);
void chooseFolders(void);
void chooseGameFolders(void);
void writeSaves(void);
// The loaded game's save file, game.srm, or its clock's, game.rtc.
void savePath(char out[FILE_SIZE], const char* extension);
void runFrames(void);
void resetGame(void);
// A core drawing with the GPU (hw.c): the context it should ask for, its asking, the context and
// framebuffer made once the game has loaded (false if they can't be) and dropped, the context current
// while the core runs (nested), whether there is one, and a frame it drew, read back.
bool hwPreferred(unsigned* type);
bool hwAsk(struct retro_hw_render_callback* callback);
bool hwStart(const struct retro_game_geometry* geometry);
bool hwResize(const struct retro_game_geometry* geometry);
// Vulkan's offscreen device and readback, optional in the app's build.
bool hwVulkanAsk(struct retro_hw_render_callback* callback);
bool hwVulkanEnvironment(unsigned command, void* data);
bool hwVulkanStart(const struct retro_game_geometry* geometry);
bool hwVulkanResize(const struct retro_game_geometry* geometry);
bool hwVulkanRunning(void);
void hwVulkanStop(void);
const void* hwVulkanRead(unsigned width, unsigned height);
const void* hwVulkanReadFrame(unsigned width, unsigned height, bool buffered);
void hwStop(void);
void hwBegin(void);
void hwEnd(void);
bool hwRunning(void);
const void* hwRead(unsigned width, unsigned height);
const void* hwReadFrame(unsigned width, unsigned height, bool buffered);
bool hwCanPresent(void);
bool hwPresent(SDL_Texture* texture, unsigned width, unsigned height);
struct HwSharedImage {
	uint64_t id;
	int fd;
	unsigned width, height;
	uint64_t offset, pitch, serial;
};
bool hwSharedStart(void);
void hwSharedStop(void);
bool hwSharedReady(void);
bool hwSharedPresent(SDL_Texture* texture, unsigned index, const struct HwSharedImage* image);
bool hwVulkanCanPresent(void);
bool hwVulkanPresent(SDL_Texture* texture, unsigned width, unsigned height);
void hwVulkanRendererReady(void);
void hwRendererGoing(void);
void hwRendererReady(void);
// Download a hardware picture only when screenshots, states or recording need it.
bool pictureRead(void);
// hwEnvironment handles a Vulkan core's environment calls, for gfx's device or vulkan.c's. hwVulkan says
// whether the core draws on the app's device. If it does, its frames' images are the picture
// (drawGfxCoreFrame) and are only read back when needed.
bool hwEnvironment(unsigned command, void* data);
bool hwVulkan(void);
// With gfx's OpenGL driver, draws a GL core's frame from its texture. Returns false if the frame has to
// be read back instead.
bool hwGlFrame(unsigned width, unsigned height);
void setPadForPort(void);
void swapPlayers(int a, int b);
const char* playerPadName(int port);
uint16_t localButtons(unsigned port);

// settings.c
void settingsDefaults(void);
void settingsRead(void);
void settingsWrite(void);
// The games loaded last, newest first, kept in recent.txt.
void recentAdd(const char* path);
int recentList(char (*out)[PATH_SIZE], int max);
void optionsReadSaved(void);
void optionsWrite(void);
void optionsDefine(const struct retro_core_options_v2* definitions);
void optionsDisplay(const struct retro_core_option_display* display);
struct Option* optionFind(const char* key);
void optionSet(struct Option* option, const char* value);
const char* scancodeName(SDL_Scancode code);
const char* padName(int binding);
const char* faceName(int binding);
uint32_t padBit(int binding);
// Whole files (files.c), to be freed; NULL if there is none, or it is empty. A game may be in an
// archive, named archive#game as RetroArch names it. A file written keeps the old one whole until the
// new one is; false if it couldn't be.
void* readFile(const char* path, size_t* size);
void* readGame(const char* path, size_t* size);
bool writeFile(const char* path, const void* data, size_t size);
// Whether a button or trigger pressed on a controller, with its Hotkey held, is action's; both are
// then kept from the game until let go.
bool padHotkeyPressed(SDL_JoystickID which, int binding, int action);
const char* padHotkeyName(void);
// The device's motion sensors (motion.c), Android's through SDL: the accelerometer in m/s^2 and the
// gyroscope in rad/s, along the screen's right, up and out towards the player as the display is
// turned. Each user wants one on or off, and it's open while any does; motionWant returns whether it
// is; while the core wants one, the screen keeps the way it's turned. motionRead is false without a
// reading.
enum { MOTION_ACCEL, MOTION_GYRO, MOTION_SENSORS };
enum { MOTION_FOR_CORE = 1, MOTION_FOR_APP = 2 };
bool motionAvailable(int sensor);
bool motionWant(int sensor, unsigned user, bool on);
bool motionRead(int sensor, float out[3]);

// The On-Screen Controls (touch.c): attached or detached as wanted when the controllers change, a
// touch, and drawn over the game.
void touchUpdate(void);
// Whether the device is played by touch alone: Android with no controller connected.
bool touchOnly(void);
bool touchEvent(const SDL_Event* event);
// The pointer the core reads: a finger on the game's picture that didn't come down on a control, or
// the mouse's left button there, -0x7FFF to 0x7FFF across the picture each way. False while nothing
// points.
bool touchPointer(int* x, int* y);
void touchDraw(void);
void touchHideMenuButton(void);
// Quits on the Quit hotkey's second press within three seconds; the first says so.
void requestQuit(bool controller);

// ui.c
bool uiInit(void);
void uiRecreateTextures(void);
void uiOpenMenu(void);
void uiPickGame(const char* title, const char* wanted, bool (*picked)(const char* path));
bool uiPickingGame(void);
void uiCloseMenu(void);
// Closes the game, the menu open on General.
void uiCloseGame(void);
bool uiEvent(const SDL_Event* event);
void uiDraw(void);
void osd(const char* format, ...);
// A core's progress (0 to 100) as a message with a bar, updated in place.
void osdProgress(const char* text, int percent);
// The messages, the press a row asked for and the menu button forgotten, as the app starts or comes
// back: on Android its clock stops while it's away, and starts again with the app in the same process.
void osdClear(void);
// A small sync arrow at the top left for a moment: netplay took the host's state.
void osdResync(void);
// Waits for a key, or a controller's button (or stick, for the game's), to bind: which's alternate with alt.
void uiCaptureBinding(int which, bool controller, bool hotkey, bool alt);

// play.c
// The core's state saved and loaded with its GL context current: it may read its pictures back.
bool coreSerialize(void* data, size_t size);
bool coreUnserialize(const void* data, size_t size);
bool saveState(int slot);
bool loadState(int slot);
bool stateExists(int slot);
// The picture saved with a state, and how many states have been saved.
void stateThumbnailPath(char out[FILE_SIZE + 8], int slot);
extern int statesSaved;
uint8_t* readPng(const char* path, int* width, int* height);
// Saves or loads the chosen slot from a hotkey or the menu, saying how it went.
bool stateCommand(bool load);
// The game as it was before the last state was loaded, until the game closes.
bool canUndoLoad(void);
bool undoLoadState(void);
void undoForget(void);
void rewindReset(void);
void rewindPush(void);
bool rewindStep(void);
void runAheadFrame(void);
void takeScreenshot(void);
bool recordToggle(void);
bool recording(void);
void recordVideo(const void* data, unsigned width, unsigned height, size_t pitch);
void recordAudio(const int16_t* data, size_t frames);
void recordStop(void);

// cheats.c
struct Cheat {
	char description[128];
	char code[256];
	bool enabled;
	// For a code with XX or ?? in it (a template, as RetroArch's cheat database has some), the hex
	// digits they take; empty until given.
	char fill[16];
};
extern struct Cheat* cheats;
extern int cheatCount;
void cheatListLoad(void);
void cheatListSave(void);
void cheatListApply(void);
void cheatListAdd(const char* description, const char* code);
void cheatListRemove(int index);
// Adds a RetroArch .cht file's cheats to the game's; returns how many, or -1 if it can't be read.
int cheatListImport(const char* path);
// How many hex digits a cheat's code takes for its XX or ?? (its longest run of them), 0 for none.
int cheatFillDigits(const char* code);
// The code with its XX or ?? filled in from fill; false while it has them and no fill.
bool cheatFilledCode(const struct Cheat* c, char* out, size_t size);

// net.c
enum NetMode {
	NET_OFF,
	NET_HOSTING,
	NET_JOINED,
};
extern enum NetMode netMode;
extern bool netTogether;
extern char netStatus[256];
// Link Mode in netplay: every player's console on every device, each device its own, or one console every player shares.
enum { LINK_TOGETHER, LINK_SEPARATE, LINK_OFF };
bool netHost(const char* link);
void netGameStarted(void);
extern const char* const netLinkNames[];
// A host found on the local network.
enum { NET_HOSTS_MOST = 8 };
struct NetHost {
	char address[64];
	char nickname[32];
	char game[128];
	// Shared Controls: 0 off, 1 Everyone, 2 Pass Around.
	int how, players, most, shared;
	Uint32 seen;
};
int netScan(const struct NetHost** hosts);
void netScanIdle(void);
void netScanStop(void);
bool netJoin(const char* address, bool noCartridge);
void netStop(void);
// Send My Save: whether it can be sent now, and sending it.
bool netCanSendSave(void);
void netSendSave(void);
void netFrame(void);
void netIdle(void);
bool netPacketInterface(const struct retro_netpacket_callback* callback);
int netPlayers(void);
bool netRunning(void);
// Whether this device joined a session in Off or Together, running the host's game.
bool netInHostsGame(void);
// This device's address on the local network, as another device joins it, with the port.
bool netOwnAddress(char out[64]);
// A player's name in the session, and whether they play on this device.
const char* netPlayerName(int player);
bool netPlayerHere(int player);
uint16_t netInput(unsigned port, unsigned id);
bool netRollingBack(void);
void netInit(void);

// http.c: downloads to a file. httpPrepare (on the main thread, first) is false when there is no way
// to download (no libcurl); httpDownload (on a worker thread) returns the HTTP status, 0 when the
// server couldn't be reached or the file written, -1 without httpPrepare.
bool httpPrepare(void);
int httpDownload(const char* url, const char* path);
// The download under way's KiB so far and in all (0 until the server says), for a progress bar.
void httpProgress(int* doneKib, int* allKib);

// cheevos.c
void cheevosInit(void);
void cheevosLogin(const char* user, const char* password);
void cheevosLogout(void);
void cheevosLoadGame(void);
void cheevosUnloadGame(void);
void cheevosFrame(void);
void cheevosReset(void);
void cheevosSetHardcore(bool on);
void cheevosIdle(void);
void cheevosSetMemoryMaps(const struct retro_memory_map* maps);
bool cheevosHardcore(void);
int cheevosList(char lines[][160], int most);
const char* cheevosStatus(void);
