/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// lrshot core game frames: runs a libretro core headless. LR_SHOTS=prefix LR_AT=f,f saves pictures,
// LR_RAM=prefix saves system RAM at the same frames, LR_OPT="key=value;key=value" sets options,
// SYSDIR is the system (BIOS) folder. A core asking for OpenGL ES gets a context without a window
// (EGL's surfaceless platform, libEGL loaded at run time); the time counts until its GPU is done.
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "libretro.h"

// ---- OpenGL ES for cores that render with it (RETRO_ENVIRONMENT_SET_HW_RENDER)

typedef void* EGLDisplay;
typedef void* EGLConfig;
typedef void* EGLContext;
enum {
	EGL_PLATFORM_SURFACELESS_MESA = 0x31DD, EGL_SURFACE_TYPE = 0x3033, EGL_PBUFFER_BIT = 1, EGL_RENDERABLE_TYPE = 0x3040, EGL_OPENGL_ES3_BIT = 0x40, EGL_NONE = 0x3038,
	EGL_OPENGL_ES_API = 0x30A0, EGL_CONTEXT_MAJOR_VERSION = 0x3098, EGL_CONTEXT_MINOR_VERSION = 0x30FB,
	GL_FRAMEBUFFER = 0x8D40, GL_TEXTURE_2D = 0x0DE1, GL_RGBA = 0x1908, GL_RGBA8 = 0x8058, GL_UNSIGNED_BYTE = 0x1401,
	GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_RENDERBUFFER = 0x8D41, GL_DEPTH24_STENCIL8 = 0x88F0, GL_DEPTH_STENCIL_ATTACHMENT = 0x821A,
	GL_PACK_ALIGNMENT = 0x0D05, GL_READ_FRAMEBUFFER = 0x8CA8,
};
static struct {
	void* (*eglGetProcAddress)(const char*);
	EGLDisplay (*eglGetPlatformDisplayEXT)(unsigned, void*, const int*);
	EGLDisplay (*eglGetDisplay)(void*);
	unsigned (*eglInitialize)(EGLDisplay, int*, int*);
	unsigned (*eglBindAPI)(unsigned);
	unsigned (*eglChooseConfig)(EGLDisplay, const int*, EGLConfig*, int, int*);
	EGLContext (*eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const int*);
	unsigned (*eglMakeCurrent)(EGLDisplay, void*, void*, EGLContext);
	void (*glGenFramebuffers)(int, unsigned*);
	void (*glBindFramebuffer)(unsigned, unsigned);
	void (*glGenTextures)(int, unsigned*);
	void (*glBindTexture)(unsigned, unsigned);
	void (*glTexImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*);
	void (*glFramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
	void (*glGenRenderbuffers)(int, unsigned*);
	void (*glBindRenderbuffer)(unsigned, unsigned);
	void (*glRenderbufferStorage)(unsigned, unsigned, int, int);
	void (*glFramebufferRenderbuffer)(unsigned, unsigned, unsigned, unsigned);
	void (*glPixelStorei)(unsigned, int);
	void (*glReadPixels)(int, int, int, int, unsigned, unsigned, void*);
	void (*glFinish)(void);
} gl;
static struct retro_hw_render_callback hw;
static bool hwOn;
static unsigned hwFramebuffer;

static uintptr_t hwCurrentFramebuffer(void) {
	return hwFramebuffer;
}

static void *libEgl, *libGles;

// A function from libEGL or libGLESv2 itself, else as eglGetProcAddress has it (NVIDIA's gives only extensions).
static void* glFunction(const char* name) {
	void* f = libGles ? dlsym(libGles, name) : NULL;
	if (!f) f = dlsym(libEgl, name);
	return f ? f : gl.eglGetProcAddress(name);
}

static retro_proc_address_t hwProc(const char* name) {
	return (retro_proc_address_t) glFunction(name);
}

// A GLES 3 context (what a core asking for GLES 2, 3 or a 3.x version gets), current on this thread.
static bool hwContext(void) {
	libEgl = dlopen("libEGL.so.1", RTLD_NOW);
	libGles = dlopen("libGLESv2.so.2", RTLD_NOW);
	if (!libEgl || !(*(void**) &gl.eglGetProcAddress = dlsym(libEgl, "eglGetProcAddress"))) return false;
#define EGL(name) (*(void**) &gl.name = glFunction(#name), gl.name != NULL)
	if (!(EGL(eglGetDisplay) && EGL(eglInitialize) && EGL(eglBindAPI) && EGL(eglChooseConfig) && EGL(eglCreateContext) &&
	      EGL(eglMakeCurrent))) return false;
	// (Mesa's surfaceless platform, else the default display, as NVIDIA's EGL has it)
	EGLDisplay d = EGL(eglGetPlatformDisplayEXT) ? gl.eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, NULL, NULL) : NULL;
	if (!d || !gl.eglInitialize(d, NULL, NULL)) {
		d = gl.eglGetDisplay(NULL);
		if (!d || !gl.eglInitialize(d, NULL, NULL)) return false;
	}
	const int config[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
	int major = hw.context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION ? (int) hw.version_major : 3;
	int minor = hw.context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION ? (int) hw.version_minor : 0;
	const int context[] = { EGL_CONTEXT_MAJOR_VERSION, major, EGL_CONTEXT_MINOR_VERSION, minor, EGL_NONE };
	EGLConfig c;
	int n = 0;
	if (!gl.eglBindAPI(EGL_OPENGL_ES_API) || !gl.eglChooseConfig(d, config, &c, 1, &n) || !n) return false;
	EGLContext ctx = gl.eglCreateContext(d, c, NULL, context);
	if (!ctx || !gl.eglMakeCurrent(d, NULL, NULL, ctx)) return false;
	return EGL(glGenFramebuffers) && EGL(glBindFramebuffer) && EGL(glGenTextures) && EGL(glBindTexture) && EGL(glTexImage2D) &&
	       EGL(glFramebufferTexture2D) && EGL(glGenRenderbuffers) && EGL(glBindRenderbuffer) && EGL(glRenderbufferStorage) &&
	       EGL(glFramebufferRenderbuffer) && EGL(glPixelStorei) && EGL(glReadPixels) && EGL(glFinish);
}

// The framebuffer the core draws into, as big as its largest picture.
static unsigned hwTexture;

static void hwFramebufferMake(unsigned w, unsigned h) {
	unsigned t;
	gl.glGenTextures(1, &t);
	hwTexture = t;
	gl.glBindTexture(GL_TEXTURE_2D, t);
	gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (int) w, (int) h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	gl.glGenFramebuffers(1, &hwFramebuffer);
	gl.glBindFramebuffer(GL_FRAMEBUFFER, hwFramebuffer);
	gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
	if (hw.depth || hw.stencil) {
		unsigned r;
		gl.glGenRenderbuffers(1, &r);
		gl.glBindRenderbuffer(GL_RENDERBUFFER, r);
		gl.glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, (int) w, (int) h);
		gl.glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, r);
	}
}

static unsigned frame;
static const char* sysdir;
static unsigned format = RETRO_PIXEL_FORMAT_0RGB1555;
static char opts[4096];

static void logf_(enum retro_log_level level, const char* fmt, ...) {
	if (!getenv("LR_LOG")) return;
	va_list a;
	va_start(a, fmt);
	vfprintf(stderr, fmt, a);
	va_end(a);
}

static bool env(unsigned cmd, void* data) {
	switch (cmd) {
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable* v = data;
		v->value = NULL;
		char key[256];
		snprintf(key, sizeof key, "%s=", v->key);
		char* at = strstr(opts, key);
		if (at && (at == opts || at[-1] == ';')) {
			static char value[256];
			at += strlen(key);
			size_t n = strcspn(at, ";");
			memcpy(value, at, n);
			value[n] = 0;
			v->value = value;
			return true;
		}
		return false;
	}
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char**) data = sysdir;
		return true;
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback*) data)->log = logf_;
		return true;
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		format = *(enum retro_pixel_format*) data;
		return true;
	case RETRO_ENVIRONMENT_SET_ROTATION:
		fprintf(stderr, "rotation %u\n", *(const unsigned*) data);
		return true;
	case RETRO_ENVIRONMENT_GET_CAN_DUPE:
		*(bool*) data = true;
		return true;
	case RETRO_ENVIRONMENT_SET_HW_RENDER: {
		struct retro_hw_render_callback* h = data;
		if (getenv("LR_NOGL") || (h->context_type != RETRO_HW_CONTEXT_OPENGLES2 && h->context_type != RETRO_HW_CONTEXT_OPENGLES3 &&
		                          h->context_type != RETRO_HW_CONTEXT_OPENGLES_VERSION)) return false;
		h->get_current_framebuffer = hwCurrentFramebuffer;
		h->get_proc_address = hwProc;
		hw = *h;
		// (made now, so that a version the GPU hasn't is refused and the core asks for another)
		hwOn = hwContext();
		return hwOn;
	}
	}
	return false;
}

static const void* lastFrame;
static unsigned lastW, lastH;
static size_t lastPitch;
static uint8_t* copy;

static void video(const void* d, unsigned w, unsigned h, size_t pitch) {
	if (!d) return;
	if (d == RETRO_HW_FRAME_BUFFER_VALID) {
		// (read back only when a picture is to be saved: see hwRead)
		lastW = w;
		lastH = h;
		lastFrame = NULL;
		return;
	}
	// LR_NOCOPY=1: the picture isn't copied, as a frontend would (to time the core alone)
	static int noCopy = -1;
	if (noCopy < 0) noCopy = getenv("LR_NOCOPY") != NULL;
	if (noCopy) return;
	if (!copy) copy = malloc(4096 * 2048 * 4);
	for (unsigned y = 0; y < h; y++) memcpy(copy + y * pitch, (const uint8_t*) d + y * pitch, w * (format == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2));
	lastFrame = copy;
	lastW = w;
	lastH = h;
	lastPitch = pitch;
}

// The core's last picture from its framebuffer, as XRGB8888 rows top first.
static void hwRead(void) {
	if (!copy) copy = malloc(4096 * 2048 * 4);
	uint8_t* rgba = malloc((size_t) lastW * lastH * 4);
	// (attached again: a core drawing into it from a context of its own is seen only then)
	gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, hwFramebuffer);
	gl.glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hwTexture, 0);
	gl.glPixelStorei(GL_PACK_ALIGNMENT, 1);
	gl.glReadPixels(0, 0, (int) lastW, (int) lastH, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	for (unsigned y = 0; y < lastH; y++) {
		const uint8_t* from = rgba + (size_t) (hw.bottom_left_origin ? lastH - 1 - y : y) * lastW * 4;
		uint32_t* to = (uint32_t*) (copy + (size_t) y * lastW * 4);
		for (unsigned x = 0; x < lastW; x++) to[x] = (uint32_t) from[x * 4] << 16 | (uint32_t) from[x * 4 + 1] << 8 | from[x * 4 + 2];
	}
	free(rgba);
	lastFrame = copy;
	lastPitch = lastW * 4;
	format = RETRO_PIXEL_FORMAT_XRGB8888;
}

static void savePpm(const char* path) {
	if (hwOn) hwRead();
	FILE* f = fopen(path, "wb");
	if (!f || !lastFrame) return;
	fprintf(f, "P6\n%u %u\n255\n", lastW, lastH);
	for (unsigned y = 0; y < lastH; y++) {
		for (unsigned x = 0; x < lastW; x++) {
			uint8_t rgb[3];
			const uint8_t* row = (const uint8_t*) lastFrame + y * lastPitch;
			if (format == RETRO_PIXEL_FORMAT_XRGB8888) {
				uint32_t p;
				memcpy(&p, row + x * 4, 4);
				rgb[0] = p >> 16; rgb[1] = p >> 8; rgb[2] = p;
			} else if (format == RETRO_PIXEL_FORMAT_RGB565) {
				uint16_t p;
				memcpy(&p, row + x * 2, 2);
				rgb[0] = (p >> 11) << 3; rgb[1] = ((p >> 5) & 63) << 2; rgb[2] = (p & 31) << 3;
			} else {
				uint16_t p;
				memcpy(&p, row + x * 2, 2);
				rgb[0] = ((p >> 10) & 31) << 3; rgb[1] = ((p >> 5) & 31) << 3; rgb[2] = (p & 31) << 3;
			}
			fwrite(rgb, 1, 3, f);
		}
	}
	fclose(f);
}

static void sample(int16_t l, int16_t r) {}
static size_t batch(const int16_t* d, size_t n) { return n; }
static void poll(void) {}
// LR_PRESS: the same script as psxrun's PSXRUN_PRESS, in PlayStation pad bits.
static uint16_t held;
static uint16_t pressed(const char* script, int frame) {
	uint16_t h = 0;
	const char* s = script;
	while (s && *s) {
		int a = 0, b = 0, c = 0;
		unsigned mask = 0;
		if (sscanf(s, "%d/%d@%d:%x", &a, &b, &c, &mask) == 4) {
			if (frame >= c && (frame - c) % a < b) h |= mask;
		} else if (sscanf(s, "%d-%d:%x", &a, &b, &mask) == 3) {
			if (frame >= a && frame <= b) h |= mask;
		}
		s = strchr(s, ',');
		if (s) s++;
	}
	return h;
}

static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id) {
	static const uint16_t bit[16] = {
		[RETRO_DEVICE_ID_JOYPAD_SELECT] = 0x0001, [RETRO_DEVICE_ID_JOYPAD_L3] = 0x0002, [RETRO_DEVICE_ID_JOYPAD_R3] = 0x0004,
		[RETRO_DEVICE_ID_JOYPAD_START] = 0x0008, [RETRO_DEVICE_ID_JOYPAD_UP] = 0x0010, [RETRO_DEVICE_ID_JOYPAD_RIGHT] = 0x0020,
		[RETRO_DEVICE_ID_JOYPAD_DOWN] = 0x0040, [RETRO_DEVICE_ID_JOYPAD_LEFT] = 0x0080, [RETRO_DEVICE_ID_JOYPAD_L2] = 0x0100,
		[RETRO_DEVICE_ID_JOYPAD_R2] = 0x0200, [RETRO_DEVICE_ID_JOYPAD_L] = 0x0400, [RETRO_DEVICE_ID_JOYPAD_R] = 0x0800,
		[RETRO_DEVICE_ID_JOYPAD_X] = 0x1000, [RETRO_DEVICE_ID_JOYPAD_A] = 0x2000, [RETRO_DEVICE_ID_JOYPAD_B] = 0x4000,
		[RETRO_DEVICE_ID_JOYPAD_Y] = 0x8000,
	};
	if (port != 0 || device != RETRO_DEVICE_JOYPAD || id >= 16) return 0;
	return (held & bit[id]) != 0;
}

int main(int argc, char** argv) {
	if (argc < 4) {
		fprintf(stderr, "usage: lrshot core game frames\n");
		return 2;
	}
	sysdir = getenv("SYSDIR") ? getenv("SYSDIR") : ".";
	if (getenv("LR_OPT")) snprintf(opts, sizeof opts, "%s", getenv("LR_OPT"));
	void* core = dlopen(argv[1], RTLD_NOW);
	if (!core) {
		fprintf(stderr, "%s\n", dlerror());
		return 1;
	}
#define F(name) __typeof__(&name) p_##name = dlsym(core, #name)
	F(retro_set_environment); F(retro_set_video_refresh); F(retro_set_audio_sample); F(retro_set_audio_sample_batch);
	F(retro_set_input_poll); F(retro_set_input_state); F(retro_init); F(retro_load_game); F(retro_run);
	F(retro_get_memory_data); F(retro_get_memory_size); F(retro_serialize_size); F(retro_serialize); F(retro_unserialize);
	F(retro_get_system_av_info);
	p_retro_set_environment(env);
	p_retro_init();
	p_retro_set_video_refresh(video);
	p_retro_set_audio_sample(sample);
	p_retro_set_audio_sample_batch(batch);
	p_retro_set_input_poll(poll);
	p_retro_set_input_state(input);
	// LR_DEVICE=n: port 1's device (the libretro device id the core lists, e.g. 516 for a GunCon)
	F(retro_set_controller_port_device);
	if (getenv("LR_DEVICE")) p_retro_set_controller_port_device(0, (unsigned) atoi(getenv("LR_DEVICE")));
	// The game's bytes too, as a frontend gives them, when the core doesn't ask for the path alone
	F(retro_get_system_info);
	struct retro_system_info system = { 0 };
	p_retro_get_system_info(&system);
	struct retro_game_info game = { argv[2], NULL, 0, NULL };
	void* gameData = NULL;
	FILE* gameFile = system.need_fullpath ? NULL : fopen(argv[2], "rb");
	if (gameFile) {
		fseek(gameFile, 0, SEEK_END);
		long length = ftell(gameFile);
		fseek(gameFile, 0, SEEK_SET);
		if (length > 0 && (gameData = malloc((size_t) length)) && fread(gameData, 1, (size_t) length, gameFile) == (size_t) length) {
			game.data = gameData;
			game.size = (size_t) length;
		}
		fclose(gameFile);
	}
	if (!p_retro_load_game(&game)) {
		fprintf(stderr, "load failed\n");
		return 1;
	}
	if (hwOn) {
		struct retro_system_av_info av;
		p_retro_get_system_av_info(&av);
		hwFramebufferMake(av.geometry.max_width, av.geometry.max_height);
		fprintf(stderr, "OpenGL ES, framebuffer %ux%u\n", av.geometry.max_width, av.geometry.max_height);
		hw.context_reset();
	}
	int frames = atoi(argv[3]);
	const char* shots = getenv("LR_SHOTS");
	const char* ram = getenv("LR_RAM");
	char list[1024];
	snprintf(list, sizeof list, ",%s,", getenv("LR_AT") ? getenv("LR_AT") : "");
	// LR_FROM=n: the speed counts from frame n on
	int from = getenv("LR_FROM") ? atoi(getenv("LR_FROM")) : 1;
	// LR_RUNAHEAD=1: each frame is run, taken back with a save state and run again, as run-ahead does
	bool runAhead = getenv("LR_RUNAHEAD") && strcmp(getenv("LR_RUNAHEAD"), "0");
	size_t stateSize = p_retro_serialize_size();
	void* state = malloc(stateSize);
	struct timespec start, end;
	clock_gettime(CLOCK_MONOTONIC, &start);
	for (frame = 1; frame <= (unsigned) frames; frame++) {
		if ((int) frame == from) clock_gettime(CLOCK_MONOTONIC, &start);
		held = pressed(getenv("LR_PRESS"), frame);
		if (runAhead) {
			if (!p_retro_serialize(state, stateSize)) return 1;
			p_retro_run();
			if (!p_retro_unserialize(state, stateSize)) return 1;
		}
		p_retro_run();
		char key[16];
		snprintf(key, sizeof key, ",%u,", frame);
		if (strstr(list, key)) {
			char path[512];
			if (shots) {
				snprintf(path, sizeof path, "%s-%05u.ppm", shots, frame);
				savePpm(path);
			}
			if (ram) {
				snprintf(path, sizeof path, "%s-%05u.ram", ram, frame);
				FILE* f = fopen(path, "wb");
				if (f) {
					fwrite(p_retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM), 1, p_retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM), f);
					fclose(f);
				}
			}
		}
	}
	if (hwOn) gl.glFinish();
	clock_gettime(CLOCK_MONOTONIC, &end);
	double secs = (double) (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9;
	int timed = frames - (from > 1 ? from - 1 : 0);
	fprintf(stderr, "%d frames in %.2f s (%.1f fps)\n", timed, secs, timed / secs);
	return 0;
}
