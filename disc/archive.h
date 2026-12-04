/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARCHIVE_H
#define ARCHIVE_H

// A disc in a .zip or .7z, opened one of four ways, after which discOpen opens archiveImage's path and
// reads every file of the disc through archiveFopen. arqPSX and arqSAT offer the four as an option.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

enum ArchiveMode {
	ARCHIVE_IN_PLACE,        // read from the archive as it is, through points kept every 2 MiB (inplace.h)
	ARCHIVE_RAM,             // unpacked into RAM (a folder in /dev/shm)
	ARCHIVE_RAM_COMPRESSED,  // unpacked into RAM as it's read, LZ4-compressed (unpack.h)
	ARCHIVE_STORAGE,         // unpacked to a folder in the folder given
};

struct Archive;

// Whether path is a .zip or a .7z.
bool archiveIs(const char* path);
// Opens path's archive and finds the image to load (an .m3u's first, then a .cue, .ccd, .mds, .chd, .pbp,
// .ecm or .iso). A .7z, or a .chd in an archive, can't be read in place: asked for in place, it goes to
// RAM (archiveMode says which it took). Storage's folder is made in folder (/tmp if NULL). NULL with
// why in error (no room in RAM, can't be read, no disc in it).
struct Archive* archiveOpen(const char* path, enum ArchiveMode mode, const char* folder, char* error, size_t errorSize);
// The image's path for discOpen: "Game.zip#Game.cue" for one in place or in compressed RAM, the file's
// own path for one unpacked to a folder.
const char* archiveImage(const struct Archive* a);
enum ArchiveMode archiveMode(const struct Archive* a);
// What became of it, as a sentence for the core's message ("Disc unpacked into RAM, compressed to 412
// of 650 MB.").
void archiveDescribe(const struct Archive* a, char* text, size_t size);
// A file of an open archive by its "Game.zip#member" path, read-only; NULL for any other path.
FILE* archiveFopen(const char* path);
// The archive closed and its unpacked files removed (also at exit, for a frontend that quits without
// unloading the game).
void archiveClose(struct Archive* a);
// The folders archives left in folder when their process stopped without closing them (a crash),
// removed.
void archiveRemoveStale(const char* folder);

#ifdef __cplusplus
}
#endif

#endif
