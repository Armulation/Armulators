/* Exercise the actual frame callback with SDL's software renderer, without a GPU.
 * Build the app-pixel-format-test target in any standalone app build.
 */
#define main unused_app_main
#include "../app/main.c"
#undef main

struct Settings settings;
const struct AppHooks appHooks = { 0 };
static const uint32_t hardwarePixels[] = { 0xFFFF0000, 0xFF00FF00 };
static unsigned downloads, directCopies, recordedFrames;
static bool directAvailable, isRecording;
const void* hwRead(unsigned width, unsigned height) { downloads++; return hardwarePixels; }
const void* hwReadFrame(unsigned width, unsigned height, bool buffered) { return hwRead(width, height); }
void hwBegin(void) {}
void hwEnd(void) {}
bool hwCanPresent(void) { return directAvailable; }
bool hwPresent(SDL_Texture* texture, unsigned width, unsigned height) {
	const uint8_t rgba[] = { 255, 0, 0, 255, 0, 255, 0, 255 };
	directCopies++;
	return SDL_UpdateTexture(texture, NULL, rgba, 8) == 0;
}
static bool resizeAllowed = true;
static unsigned resizedWidth, resizedHeight;
bool hwResize(const struct retro_game_geometry* geometry) {
	resizedWidth = geometry->max_width; resizedHeight = geometry->max_height;
	return resizeAllowed;
}
bool recording(void) { return isRecording; }
// (draw.c isn't built here: the frames go through SDL's renderer, not the gfx drivers)
bool drawGfx(void) { return false; }
void recordVideo(const void* data, unsigned width, unsigned height, size_t pitch) { recordedFrames++; }

#define CHECK(test, message) do { if (!(test)) { fprintf(stderr, "FAIL: %s (%s)\n", message, SDL_GetError()); exit(1); } } while (0)

static void checkTexture(Uint32 expected) {
	Uint32 format;
	CHECK(!SDL_QueryTexture(app.game, &format, NULL, NULL, NULL), "query frame texture");
	CHECK(format == expected, "texture matches the current frame format");
	CHECK(!SDL_RenderCopy(app.renderer, app.game, NULL, NULL), "draw frame texture");
	uint32_t pixels[2];
	CHECK(!SDL_RenderReadPixels(app.renderer, NULL, SDL_PIXELFORMAT_ARGB8888, pixels, 8), "read displayed frame");
	uint32_t mask = expected == SDL_PIXELFORMAT_RGB565 ? 0xF8FCF8 : 0xFFFFFF;
	CHECK((pixels[0] & mask) == (0xFF0000 & mask) && (pixels[1] & mask) == (0x00FF00 & mask), "red and green retain their colors and occupy one pixel each");
}

int main(void) {
	CHECK(!SDL_Init(0), "initialize SDL");
	SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, 2, 1, 32, SDL_PIXELFORMAT_ARGB8888);
	CHECK(surface, "create test surface");
	app.renderer = SDL_CreateSoftwareRenderer(surface);
	CHECK(app.renderer, "create SDL software renderer");
	struct retro_system_av_info av = { { 32, 16, 64, 32, 2.0f }, { 50, 48000 } };
	CHECK(takeAvInfo(&av), "accept runtime AV information");
	CHECK(resizedWidth == 64 && resizedHeight == 32 && app.geometry.max_width == 64, "runtime AV information resizes the hardware framebuffer");
	CHECK(app.frameRate == 50 && app.soundRate == 48000, "runtime timing is updated");
	resizeAllowed = false;
	av.geometry.max_width = 128;
	CHECK(!takeAvInfo(&av) && app.geometry.max_width == 64, "failed resize keeps the previous geometry");
	setSoftwareFormat(RETRO_PIXEL_FORMAT_RGB565);
	videoRefresh(RETRO_HW_FRAME_BUFFER_VALID, 2, 1, 0);
	checkTexture(SDL_PIXELFORMAT_ARGB8888);
	videoRefresh(NULL, 2, 1, 0);
	checkTexture(SDL_PIXELFORMAT_ARGB8888);
	const uint16_t softwarePixels[] = { 0xF800, 0x07E0 };
	videoRefresh(softwarePixels, 2, 1, 4);
	checkTexture(SDL_PIXELFORMAT_RGB565);
	videoRefresh(RETRO_HW_FRAME_BUFFER_VALID, 2, 1, 0);
	checkTexture(SDL_PIXELFORMAT_ARGB8888);
	setSoftwareFormat(RETRO_PIXEL_FORMAT_XRGB8888);
	videoRefresh(hardwarePixels, 2, 1, 8);
	checkTexture(SDL_PIXELFORMAT_ARGB8888);
	directAvailable = true;
	unsigned before = downloads;
	videoRefresh(RETRO_HW_FRAME_BUFFER_VALID, 2, 1, 0);
	CHECK(app.hardwareTexture && app.pictureStale && directCopies == 1 && downloads == before,
		"direct presentation skips per-frame CPU downloads");
	checkTexture(SDL_PIXELFORMAT_RGBA32);
	CHECK(pictureRead() && !app.pictureStale && downloads == before + 1 &&
		!memcmp(app.picture, hardwarePixels, sizeof hardwarePixels), "screenshot readback downloads the current hardware frame on demand");
	videoRefresh(NULL, 2, 1, 0);
	checkTexture(SDL_PIXELFORMAT_RGBA32);
	isRecording = true;
	videoRefresh(RETRO_HW_FRAME_BUFFER_VALID, 2, 1, 0);
	CHECK(!app.hardwareTexture && recordedFrames == 1, "recording keeps CPU frame delivery");
	checkTexture(SDL_PIXELFORMAT_ARGB8888);
	isRecording = false;
	setSoftwareFormat(RETRO_PIXEL_FORMAT_RGB565);
	videoRefresh(softwarePixels, 2, 1, 4);
	checkTexture(SDL_PIXELFORMAT_RGB565);
	SDL_DestroyTexture(app.game);
	SDL_DestroyRenderer(app.renderer);
	SDL_FreeSurface(surface);
	free(app.picture);
	SDL_Quit();
	puts("PASS: hardware/software format changes and duplicate frames preserve pixel colors and horizontal geometry");
	return 0;
}
