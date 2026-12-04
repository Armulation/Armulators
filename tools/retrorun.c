/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "libretro.h"

#include <dlfcn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// retrorun <core.so> <game> <frames> [--ppm-every n prefix] [--ppm-range a b prefix] [--wav file]
//          [--state-check a b]
//          [--input file] [--system dir]
//          [--option key=value]... [--cheat code]...
//          [--device port id]... [--devices-first] [--disc frame index]... [--unload]
// Runs a game in any libretro core, headless, and writes its frames as pictures: the reference
// emulators' side of the comparisons. The input file's lines are "frame port bits" with bits a
// hex mask of libretro's joypad buttons (bit 0 B, 2 Select, 3 Start, 4 Up, 5 Down, 6 Left,
// 7 Right, 8 A ...), then optionally the left stick's x and y (a light gun's aim too), each holding from
// that frame on.

static unsigned width, height, format = RETRO_PIXEL_FORMAT_0RGB1555;
static uint32_t* frame;
static uint32_t pads[4];
static const char* cheatCodes[16];
static int cheatCount;
static unsigned devices[4][2];
static int deviceCount;
// The left analog stick's x and y per port
static int16_t sticks[4][2];
static const char* systemDir = ".";
static const char* options[64][2];
static int optionCount;

static void logger(enum retro_log_level level, const char* fmt, ...) {
	if (level < RETRO_LOG_WARN) {
		return;
	}
	va_list args;
	va_start(args, fmt);
	vfprintf(stderr, fmt, args);
	va_end(args);
}

static struct retro_disk_control_ext_callback discControl;
static long discFrames[8];
static unsigned discIndices[8];
static int discSwapCount;
static bool unload;
static bool devicesFirst;  // the devices plugged in before the game loads, not after

static bool environment(unsigned cmd, void* data) {
	switch (cmd) {
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		format = *(const enum retro_pixel_format*) data;
		return true;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char**) data = systemDir;
		return true;
	case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
		discControl = *(const struct retro_disk_control_ext_callback*) data;
		return true;
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback*) data)->log = logger;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable* v = data;
		v->value = NULL;
		for (int i = 0; i < optionCount; i++) {
			if (!strcmp(options[i][0], v->key)) {
				v->value = options[i][1];
			}
		}
		return v->value != NULL;
	}
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
		*(bool*) data = false;
		return true;
	case RETRO_ENVIRONMENT_GET_CAN_DUPE:
		*(bool*) data = true;
		return true;
	default:
		return false;
	}
}

static void video(const void* data, unsigned w, unsigned h, size_t pitch) {
	if (!data) {
		return;
	}
	if (w != width || h != height) {
		width = w;
		height = h;
		frame = realloc(frame, (size_t) w * h * 4);
	}
	for (unsigned y = 0; y < h; y++) {
		const uint8_t* row = (const uint8_t*) data + y * pitch;
		for (unsigned x = 0; x < w; x++) {
			uint32_t p;
			if (format == RETRO_PIXEL_FORMAT_XRGB8888) {
				p = ((const uint32_t*) row)[x] & 0xFFFFFF;
			} else if (format == RETRO_PIXEL_FORMAT_RGB565) {
				uint16_t v = ((const uint16_t*) row)[x];
				p = (uint32_t) (v >> 11 << 3) << 16 | (uint32_t) ((v >> 5 & 63) << 2) << 8 | (v & 31) << 3;
			} else {
				uint16_t v = ((const uint16_t*) row)[x];
				p = (uint32_t) ((v >> 10 & 31) << 3) << 16 | (uint32_t) ((v >> 5 & 31) << 3) << 8 | (v & 31) << 3;
			}
			frame[y * w + x] = p;
		}
	}
}

static FILE* wav;  // --wav: the sound as raw 16-bit stereo
static uint64_t wavHash = 14695981039346656037ull;  // and a hash of it
static long stateFrom = -1, stateTo;

static void audioSample(int16_t l, int16_t r) {
	int16_t pair[2] = {l, r};
	if (wav) {
		fwrite(pair, sizeof(pair), 1, wav);
	}
}

static size_t audioBatch(const int16_t* data, size_t frames) {
	for (size_t i = 0; i < frames * 2; i++) {
		wavHash = (wavHash ^ (uint16_t) data[i]) * 1099511628211ull;
	}
	if (wav) {
		fwrite(data, sizeof(int16_t) * 2, frames, wav);
	}
	return frames;
}

static void inputPoll(void) {
}

static int16_t inputState(unsigned port, unsigned device, unsigned index, unsigned id) {
	if (port < 4 && device == RETRO_DEVICE_ANALOG && index == RETRO_DEVICE_INDEX_ANALOG_LEFT && id < 2) {
		return sticks[port][id];
	}
	// a light gun points where the stick is (off the screen at its corner); its trigger is B, A and X its
	// other buttons, Start its start
	if (port < 4 && device == RETRO_DEVICE_LIGHTGUN) {
		switch (id) {
		case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X: return sticks[port][0];
		case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y: return sticks[port][1];
		case RETRO_DEVICE_ID_LIGHTGUN_TRIGGER: return pads[port] & 1;
		case RETRO_DEVICE_ID_LIGHTGUN_AUX_A: return pads[port] >> 8 & 1;
		case RETRO_DEVICE_ID_LIGHTGUN_AUX_B: return pads[port] >> 9 & 1;
		case RETRO_DEVICE_ID_LIGHTGUN_START: return pads[port] >> 3 & 1;
		case RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN: return sticks[port][0] == -32768 && sticks[port][1] == -32768;
		}
		return 0;
	}
	if (port >= 4 || device != RETRO_DEVICE_JOYPAD) {
		return 0;
	}
	if (id == RETRO_DEVICE_ID_JOYPAD_MASK) {
		return (int16_t) pads[port];
	}
	return pads[port] >> id & 1;
}

#define SYMBOL(name) __typeof__(name)* p_##name = (__typeof__(name)*) dlsym(core, #name); if (!p_##name) { fprintf(stderr, "no " #name "\n"); return 2; }

int main(int argc, char** argv) {
	if (argc < 4) {
		fprintf(stderr, "usage: retrorun <core.so> <game> <frames> [--ppm-every n prefix] [--input file] [--system dir]\n");
		return 2;
	}
	long frames = atol(argv[3]), every = 0, from = 0, to = -1;
	const char* prefix = NULL;
	const char* inputPath = NULL;
	for (int i = 4; i < argc; i++) {
		if (!strcmp(argv[i], "--ppm-every") && i + 2 < argc) {
			every = atol(argv[++i]);
			prefix = argv[++i];
		} else if (!strcmp(argv[i], "--ppm-range") && i + 3 < argc) {
			from = atol(argv[++i]);
			to = atol(argv[++i]);
			prefix = argv[++i];
		} else if (!strcmp(argv[i], "--input") && i + 1 < argc) {
			inputPath = argv[++i];
		} else if (!strcmp(argv[i], "--state-check") && i + 2 < argc) {
			stateFrom = atol(argv[++i]);
			stateTo = atol(argv[++i]);
		} else if (!strcmp(argv[i], "--wav") && i + 1 < argc) {
			wav = fopen(argv[++i], "wb");
		} else if (!strcmp(argv[i], "--system") && i + 1 < argc) {
			systemDir = argv[++i];
		} else if (!strcmp(argv[i], "--device") && i + 2 < argc && deviceCount < 4) {
			devices[deviceCount][0] = (unsigned) atoi(argv[++i]);
			devices[deviceCount++][1] = (unsigned) strtoul(argv[++i], NULL, 0);
		} else if (!strcmp(argv[i], "--devices-first")) {
			devicesFirst = true;
		} else if (!strcmp(argv[i], "--unload")) {
			unload = true;
		} else if (!strcmp(argv[i], "--disc") && i + 2 < argc && discSwapCount < 8) {
			discFrames[discSwapCount] = atol(argv[++i]);
			discIndices[discSwapCount++] = (unsigned) atoi(argv[++i]);
		} else if (!strcmp(argv[i], "--cheat") && i + 1 < argc && cheatCount < 16) {
			cheatCodes[cheatCount++] = argv[++i];
		} else if (!strcmp(argv[i], "--option") && i + 1 < argc && optionCount < 64) {
			char* equals = strchr(argv[++i], '=');
			if (equals) {
				*equals = 0;
				options[optionCount][0] = argv[i];
				options[optionCount++][1] = equals + 1;
			}
		}
	}
	void* core = dlopen(argv[1], RTLD_NOW);
	if (!core) {
		fprintf(stderr, "%s\n", dlerror());
		return 2;
	}
	SYMBOL(retro_set_environment)
	SYMBOL(retro_set_video_refresh)
	SYMBOL(retro_set_audio_sample)
	SYMBOL(retro_set_audio_sample_batch)
	SYMBOL(retro_set_input_poll)
	SYMBOL(retro_set_input_state)
	SYMBOL(retro_init)
	SYMBOL(retro_load_game)
	SYMBOL(retro_run)
	SYMBOL(retro_get_system_info)
	p_retro_set_environment(environment);
	p_retro_set_video_refresh(video);
	p_retro_set_audio_sample(audioSample);
	p_retro_set_audio_sample_batch(audioBatch);
	p_retro_set_input_poll(inputPoll);
	p_retro_set_input_state(inputState);
	p_retro_init();
	struct retro_system_info system = { 0 };
	p_retro_get_system_info(&system);
	struct retro_game_info game = { .path = argv[2] };
	FILE* f = fopen(argv[2], "rb");
	if (!f) {
		fprintf(stderr, "%s: can't read\n", argv[2]);
		return 2;
	}
	fseek(f, 0, SEEK_END);
	game.size = ftell(f);
	fseek(f, 0, SEEK_SET);
	void* data = malloc(game.size);
	if (fread(data, 1, game.size, f) != game.size) {
		return 2;
	}
	fclose(f);
	if (!system.need_fullpath) {
		game.data = data;
	}
	if (devicesFirst && deviceCount) {
		SYMBOL(retro_set_controller_port_device)
		for (int i = 0; i < deviceCount; i++) {
			p_retro_set_controller_port_device(devices[i][0], devices[i][1]);
		}
		deviceCount = 0;
	}
	if (!p_retro_load_game(&game)) {
		fprintf(stderr, "%s: the core didn't load it\n", argv[2]);
		return 1;
	}
	if (deviceCount) {
		SYMBOL(retro_set_controller_port_device)
		for (int i = 0; i < deviceCount; i++) {
			p_retro_set_controller_port_device(devices[i][0], devices[i][1]);
		}
	}
	if (cheatCount) {
		SYMBOL(retro_cheat_set)
		for (int i = 0; i < cheatCount; i++) {
			p_retro_cheat_set(i, true, cheatCodes[i]);
		}
	}
	struct {
		long frame;
		int port;
		unsigned bits;
		int x, y;
	} events[1024];
	int eventCount = 0;
	if (inputPath && (f = fopen(inputPath, "r"))) {
		char line[256];
		while (fgets(line, sizeof(line), f) && eventCount < 1024) {
			events[eventCount].x = events[eventCount].y = 0;
			if (sscanf(line, "%ld %d %x %d %d", &events[eventCount].frame, &events[eventCount].port,
					&events[eventCount].bits, &events[eventCount].x, &events[eventCount].y) >= 3) {
				eventCount++;
			}
		}
		fclose(f);
	}
	if (stateFrom >= 0) {
		// --state-check a b: a state saved after frame a, frames a+1 to b played, the state loaded, and the
		// same frames played again: their pictures and sound must come out the same.
		SYMBOL(retro_serialize_size)
		SYMBOL(retro_serialize)
		SYMBOL(retro_unserialize)
		uint64_t hashes[2] = {14695981039346656037ull, 14695981039346656037ull}, sounds[2] = {0, 0};
		void* state = NULL;
		uint32_t padsAt[4] = { 0 };
		for (int pass = 0; pass < 2; pass++) {
			for (long n = pass ? stateFrom : 0; n < stateTo; n++) {
				for (int i = 0; i < eventCount; i++) {
					if (events[i].frame == n && events[i].port >= 0 && events[i].port < 4) {
						pads[events[i].port] = events[i].bits;
					}
				}
				p_retro_run();
				if (n + 1 == stateFrom && !pass) {
					size_t size = p_retro_serialize_size();
					state = malloc(size);
					if (!p_retro_serialize(state, size)) {
						printf("serialize failed\n");
						return 1;
					}
					memcpy(padsAt, pads, sizeof(padsAt));
					wavHash = 14695981039346656037ull;
				}
				if (n + 1 > stateFrom) {
					for (unsigned i = 0; frame && i < width * height; i++) {
						hashes[pass] = (hashes[pass] ^ frame[i]) * 1099511628211ull;
					}
				}
			}
			if (!pass) {
				sounds[0] = wavHash;
				if (!p_retro_unserialize(state, p_retro_serialize_size())) {
					printf("unserialize failed\n");
					return 1;
				}
				memcpy(pads, padsAt, sizeof(padsAt));
				wavHash = 14695981039346656037ull;
			} else {
				sounds[1] = wavHash;
			}
		}
		printf("state check: pictures %s, sound %s\n", hashes[0] == hashes[1] ? "same" : "DIFFERENT", sounds[0] == sounds[1] ? "same" : "DIFFERENT");
		fflush(stdout);
		_exit(0);
	}
	for (long n = 0; n < frames; n++) {
		for (int i = 0; i < eventCount; i++) {
			if (events[i].frame == n && events[i].port >= 0 && events[i].port < 4) {
				pads[events[i].port] = events[i].bits;
				sticks[events[i].port][0] = events[i].x;
				sticks[events[i].port][1] = events[i].y;
			}
		}
		// --disc: the tray opened at that frame, the disc changed, and the tray closed a second later
		for (int i = 0; i < discSwapCount && discControl.set_eject_state; i++) {
			if (discFrames[i] == n) {
				discControl.set_eject_state(true);
				discControl.set_image_index(discIndices[i]);
			} else if (discFrames[i] + 60 == n) {
				discControl.set_eject_state(false);
			}
		}
		p_retro_run();
		if (frame && ((every && (n + 1) % every == 0) || (n + 1 >= from && n + 1 <= to))) {
			char path[1024];
			snprintf(path, sizeof(path), "%s%05ld.ppm", prefix, n + 1);
			FILE* out = fopen(path, "wb");
			fprintf(out, "P6\n%u %u\n255\n", width, height);
			for (unsigned i = 0; i < width * height; i++) {
				uint8_t rgb[3] = { frame[i] >> 16, frame[i] >> 8, frame[i] };
				fwrite(rgb, 1, 3, out);
			}
			fclose(out);
		}
	}
	printf("%s %ux%u\n", system.library_name, width, height);
	fflush(stdout);
	// Cores' shutdowns are not this tool's business, unless asked for (what the core writes as a game ends)
	if (unload) {
		SYMBOL(retro_unload_game)
		p_retro_unload_game();
	}
	_exit(0);
}
