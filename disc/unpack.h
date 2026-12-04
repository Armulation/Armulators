/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UNPACK_H
#define UNPACK_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

// The unpacking backend of archive.h (from arqPSX). A zipped disc: its files unpacked into a folder
// of their own (made for it, removed with unpackRemove), and the disc image among them to open (an
// .m3u's first, then a .cue, .ccd, .mds, .chd, .pbp, .ecm or .iso). The files' size unpacked, for
// seeing whether they fit somewhere first.
bool unpackSize(const char* zip, uint64_t* size);
bool unpackToFolder(const char* zip, const char* folder, char* image, size_t imageSize, char* error, size_t errorSize);
void unpackRemove(const char* folder);
// Or into RAM as it unpacks, each file in blocks compressed with LZ4 (memory only, each named
// "zip#member", which unpackFopen knows), stopping when the blocks reach limit bytes. A zip holding a
// .chd can't be (it's compressed already): false with error empty.
bool unpackToMemory(const char* zip, uint64_t limit, char* image, size_t imageSize, char* error, size_t errorSize, uint64_t* used);
// A file of the unpacked disc in RAM read as a FILE* (NULL for any other path); and the memory freed.
FILE* unpackFopen(const char* path, const char* mode);
void unpackFreeMemory(void);
// Memory the system can still give (bytes; 0 when it can't be told).
uint64_t unpackMemoryAvailable(void);

#endif
