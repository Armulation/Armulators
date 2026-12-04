/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef INPLACE_H
#define INPLACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The in-place backend of archive.h (from arqSAT): a .zip's members read where they are. A file is on
// its own, or a member of a .zip read in place. A deflated member is read
// through points kept every 2 MiB of its contents (the decompressor's state and window), which a
// thread of the archive's makes ahead of the game, so a read anywhere costs at most that much
// decompression once the points exist.
struct InPlaceFile;
struct InPlace;

struct InPlaceFile* inPlaceFileOpen(const char* path);
int64_t inPlaceFileSize(const struct InPlaceFile* s);
// n bytes at off; false (and zeros) when they can't all be read.
bool inPlaceFileRead(struct InPlaceFile* s, int64_t off, void* buf, size_t n);
void inPlaceFileClose(struct InPlaceFile* s);

struct InPlace* inPlaceOpen(const char* path);
// The members' count and names; a member by its name without folders (any case), -1 if none.
int inPlaceCount(struct InPlace* a);
const char* inPlaceName(struct InPlace* a, int index);
int inPlaceFind(struct InPlace* a, const char* name);
// A member (stored or deflated), NULL for any other. It lives until inPlaceClose().
struct InPlaceFile* inPlaceMember(struct InPlace* a, int index);
// Starts the thread that makes the points of the members asked for so far.
void inPlaceIndex(struct InPlace* a);
// A whole small member, with a 0 after it (the caller frees it).
char* inPlaceText(struct InPlace* a, int index);
void inPlaceClose(struct InPlace* a);

#endif
