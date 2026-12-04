/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "discaudio.h"

#define STB_VORBIS_HEADER_ONLY
#include "../deps/audio/stb_vorbis.c"
#include "../deps/libchdr/include/dr_libs/dr_flac.h"
#include "../deps/audio/dr_mp3.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VORBIS, FLAC, MP3 };
enum { WINDOW = 16384, AHEAD = 1 << 20 };  // samples kept; how far ahead is decoded through, not seeked to

struct DiscAudio {
	int kind;
	void* decoder;
	FILE* file;  // FLAC's, read through callbacks
	unsigned channels;
	uint64_t frames, at;  // in samples of each channel; at: where the decoder is
	// The samples decoded last (left and right), from start on: a drive reads around where it is, and a
	// seek in a compressed file is slow.
	int16_t window[2 * WINDOW];
	uint64_t start, count;
};

static size_t flacRead(void* file, void* out, size_t bytes) {
	return fread(out, 1, bytes, file);
}

static drflac_bool32 flacSeek(void* file, int offset, drflac_seek_origin origin) {
	return !fseek(file, offset, origin == DRFLAC_SEEK_SET ? SEEK_SET : origin == DRFLAC_SEEK_CUR ? SEEK_CUR : SEEK_END);
}

static drflac_bool32 flacTell(void* file, drflac_int64* at) {
	*at = ftell(file);
	return *at >= 0;
}

struct DiscAudio* discAudioOpen(const char* path, uint64_t* bytes) {
	FILE* file = fopen(path, "rb");
	uint8_t head[4] = {0};
	if (!file) {
		return NULL;
	}
	size_t got = fread(head, 1, 4, file);
	fclose(file);
	const char* dot = strrchr(path, '.');
	bool mp3Name = dot && (!strcmp(dot, ".mp3") || !strcmp(dot, ".MP3"));
	struct DiscAudio a = {0};
	unsigned rate = 0;
	if (got == 4 && !memcmp(head, "OggS", 4)) {
		stb_vorbis* v = stb_vorbis_open_filename(path, NULL, NULL);
		if (v) {
			stb_vorbis_info info = stb_vorbis_get_info(v);
			a = (struct DiscAudio) {.kind = VORBIS, .decoder = v, .channels = (unsigned) info.channels, .frames = stb_vorbis_stream_length_in_samples(v)};
			rate = info.sample_rate;
		}
	} else if (got == 4 && !memcmp(head, "fLaC", 4)) {
		FILE* stream = fopen(path, "rb");
		drflac* f = stream ? drflac_open(flacRead, flacSeek, flacTell, stream, NULL) : NULL;
		if (f) {
			a = (struct DiscAudio) {.kind = FLAC, .decoder = f, .file = stream, .channels = f->channels, .frames = f->totalPCMFrameCount};
			rate = f->sampleRate;
		} else if (stream) {
			fclose(stream);
		}
	} else if (mp3Name) {
		drmp3* m = malloc(sizeof(drmp3));
		if (m && drmp3_init_file(m, path, NULL)) {
			a = (struct DiscAudio) {.kind = MP3, .decoder = m, .channels = m->channels, .frames = drmp3_get_pcm_frame_count(m)};
			rate = m->sampleRate;
		} else {
			free(m);
		}
	}
	if (!a.decoder) {
		return NULL;
	}
	struct DiscAudio* audio = malloc(sizeof(*audio));  // (big: the window is in it)
	*audio = a;
	if (rate != 44100 || (a.channels != 1 && a.channels != 2)) {
		discAudioClose(audio);
		return NULL;
	}
	*bytes = a.frames * 4;
	return audio;
}

static uint64_t decode(struct DiscAudio* a, int16_t* out, uint64_t frames) {
	switch (a->kind) {
	case VORBIS: return (uint64_t) stb_vorbis_get_samples_short_interleaved(a->decoder, (int) a->channels, out, (int) (frames * a->channels));
	case FLAC: return drflac_read_pcm_frames_s16(a->decoder, frames, out);
	default: return drmp3_read_pcm_frames_s16(a->decoder, frames, out);
	}
}

// The window refilled from frame on: decoded on from where the decoder is if that is a little before,
// else after a seek.
static void fill(struct DiscAudio* a, uint64_t frame) {
	if (frame < a->at || frame > a->at + AHEAD) {
		switch (a->kind) {
		case VORBIS: stb_vorbis_seek(a->decoder, (unsigned) frame); break;
		case FLAC: drflac_seek_to_pcm_frame(a->decoder, frame); break;
		default: drmp3_seek_to_pcm_frame(a->decoder, frame); break;
		}
		a->at = frame;
	}
	int16_t samples[2 * 4096];
	a->start = a->at, a->count = 0;
	while (a->count < WINDOW) {
		uint64_t want = WINDOW - a->count < 4096 ? WINDOW - a->count : 4096;
		uint64_t done = decode(a, samples, want);
		if (!done) {
			break;
		}
		for (uint64_t n = 0; n < done; ++n) {
			a->window[2 * (a->count + n)] = samples[n * a->channels];
			a->window[2 * (a->count + n) + 1] = samples[n * a->channels + a->channels - 1];
		}
		a->at += done, a->count += done;
		if (a->start + a->count <= frame) {
			a->start = a->at, a->count = 0;  // still before it: what was decoded isn't wanted
		}
	}
}

void discAudioRead(struct DiscAudio* a, uint64_t offset, uint8_t* out, uint32_t size) {
	memset(out, 0, size);
	for (uint64_t frame = offset / 4, n = 0; n < size / 4 && frame < a->frames; ++frame, ++n) {
		if (frame < a->start || frame >= a->start + a->count) {
			fill(a, frame);
			if (frame < a->start || frame >= a->start + a->count) {
				return;
			}
		}
		int16_t left = a->window[2 * (frame - a->start)], right = a->window[2 * (frame - a->start) + 1];
		out[n * 4] = (uint8_t) left, out[n * 4 + 1] = (uint8_t) ((uint16_t) left >> 8);
		out[n * 4 + 2] = (uint8_t) right, out[n * 4 + 3] = (uint8_t) ((uint16_t) right >> 8);
	}
}

void discAudioClose(struct DiscAudio* a) {
	if (!a) {
		return;
	}
	switch (a->kind) {
	case VORBIS: stb_vorbis_close(a->decoder); break;
	case FLAC: drflac_close(a->decoder), fclose(a->file); break;
	default: drmp3_uninit(a->decoder), free(a->decoder); break;
	}
	free(a);
}
