/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQULATORS_DISCAUDIO_H
#define ARQULATORS_DISCAUDIO_H

#include <stdint.h>

// A cue sheet's audio file that is compressed (Ogg Vorbis, FLAC or MP3), read as the 16-bit stereo
// samples at 44100 Hz a disc has, decoded as they are wanted (arqGEN's MD+ and MSU-MD packs).
struct DiscAudio;
// NULL if the file isn't one of them (or isn't at 44100 Hz); bytes: how long it is as samples.
struct DiscAudio* discAudioOpen(const char* path, uint64_t* bytes);
// The samples from a byte of them on (a whole number of samples), little-endian; silence past the end.
void discAudioRead(struct DiscAudio* audio, uint64_t offset, uint8_t* out, uint32_t size);
void discAudioClose(struct DiscAudio* audio);

#endif
