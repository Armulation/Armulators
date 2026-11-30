/* Real GL framebuffer growth/shrink/readback, with no game or BIOS.
 * Run under a display: xvfb-run -a build/app-hw-resize-test
 */
#include "../app/hw.c"
#include <stdarg.h>
#include <stdio.h>

struct App app;
static unsigned resets, destroys;
static void reset(void) { resets++; }
static void destroy(void) { destroys++; }
void osd(const char* format, ...) {
	va_list args; va_start(args, format); vfprintf(stderr, format, args); va_end(args); fputc('\n', stderr);
}
#define CHECK(test, message) do { if (!(test)) { fprintf(stderr, "FAIL: %s (%s)\n", message, SDL_GetError()); exit(1); } } while (0)

int main(void) {
	CHECK(!SDL_Init(SDL_INIT_VIDEO), "initialize SDL video");
	app.window = SDL_CreateWindow("Framebuffer resize test", 0, 0, 32, 32, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
	CHECK(app.window, "create hidden GL window");
	app.renderer = SDL_CreateRenderer(app.window, -1, SDL_RENDERER_ACCELERATED);
	CHECK(app.renderer, "create GL renderer");
	unsigned preferred;
	CHECK(hwPreferred(&preferred), "hardware rendering available");
	struct retro_hw_render_callback callback = { 0 };
	callback.context_type = preferred;
	callback.version_major = 3;
	callback.version_minor = preferred == RETRO_HW_CONTEXT_OPENGL_CORE ? 3 : 0;
	callback.context_reset = reset; callback.context_destroy = destroy;
	callback.depth = callback.stencil = true;
	CHECK(hwAsk(&callback), "request core GL context");
	struct retro_game_geometry geometry = { 16, 8, 16, 8, 2.0f };
	CHECK(hwStart(&geometry), "start hardware framebuffer");
	void (*clearColor)(float, float, float, float) = (void*) SDL_GL_GetProcAddress("glClearColor");
	void (*clear)(unsigned) = (void*) SDL_GL_GetProcAddress("glClear");
	CHECK(clearColor && clear, "load test GL functions");
	const unsigned scales[] = { 1, 2, 4, 1, 3 };
	for (unsigned i = 0; i < sizeof scales / sizeof *scales; i++) {
		geometry.max_width = 16 * scales[i]; geometry.max_height = 8 * scales[i];
		hwBegin();
		CHECK(hwResize(&geometry) && depth == 1, "resize preserves the current context nesting");
		gl.BindFramebuffer(GL_FRAMEBUFFER, (GLuint) currentFramebuffer());
		clearColor(1, 0, 0, 1); clear(0x00004000);  // GL_COLOR_BUFFER_BIT
		const uint32_t* pixels = hwRead(geometry.max_width, geometry.max_height);
		CHECK(pixels, "read resized framebuffer");
		for (unsigned p = 0; p < geometry.max_width * geometry.max_height; p++) {
			CHECK((pixels[p] & 0xFFFFFF) == 0xFF0000, "new right and bottom edges contain the rendered frame");
		}

		CHECK(!hwRead(geometry.max_width + 1, geometry.max_height), "reject readback outside allocated framebuffer");
		CHECK(hwCanPresent(), "core context shares SDL texture objects");
		hwEnd();
		SDL_Texture* texture = SDL_CreateTexture(app.renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC,
			geometry.max_width, geometry.max_height);
		CHECK(texture, "create shared presentation texture");
		hwBegin();
		CHECK(hwPresent(texture, geometry.max_width, geometry.max_height) && depth == 1, "present directly without changing context nesting");
		hwEnd();
		CHECK(!SDL_RenderCopy(app.renderer, texture, NULL, NULL), "draw shared hardware texture");
		uint32_t shown;
		SDL_Rect point = { 16, 16, 1, 1 };
		CHECK(!SDL_RenderReadPixels(app.renderer, &point, SDL_PIXELFORMAT_ARGB8888, &shown, 4) &&
			(shown & 0xFFFFFF) == 0xFF0000, "GPU-only presentation retains red without channel swaps");
		SDL_DestroyTexture(texture);
		hwBegin();
		hwEnd();
	}
	GLuint previous = framebuffer;
	geometry.max_width = 0;
	CHECK(!hwResize(&geometry) && framebuffer == previous, "rejected resize preserves the last working framebuffer");
	CHECK(resets == 1 && destroys == 0, "resizing preserves core GPU objects without context reset");
	uint32_t bgra[] = { SDL_SwapLE32(0x12345678), SDL_SwapLE32(0x0000FF00), SDL_SwapLE32(0x000000FF),
		SDL_SwapLE32(0x00FF0000), SDL_SwapLE32(0x87654321) }, converted[5];
	gpuPixelsToXrgb(converted, bgra, 5, true);
	CHECK(converted[0] == 0xFF345678 && converted[1] == 0xFF00FF00 && converted[2] == 0xFF0000FF &&
		converted[3] == 0xFFFF0000 && converted[4] == 0xFF654321, "BGRA vector and tail preserve channels and force opaque alpha");
	hwStop();
	CHECK(destroys == 1, "destroy the core context once");
	SDL_DestroyRenderer(app.renderer); SDL_DestroyWindow(app.window); SDL_Quit();
	puts("PASS: real GL resize 1x/2x/4x/1x/3x, full-edge readback, depth attachment, bounds and context lifetime");
	return 0;
}
