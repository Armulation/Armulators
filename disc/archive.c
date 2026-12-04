/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "archive.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <unistd.h>
#include "inplace.h"
#include "unpack.h"

struct Archive {
	char path[4096];
	enum ArchiveMode asked, mode;
	char image[8300];
	// The folder it's unpacked to (RAM or storage), removed on close
	char folder[4200];
	struct InPlace* inPlace;
	// Its files' size unpacked, and the RAM compressed RAM took
	uint64_t size, used;
};

// The archives open, for archiveFopen and for removing their folders at exit
enum { MOST = 8 };
static struct Archive* opened[MOST];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static bool hasExtension(const char* path, const char* ext) {
	size_t n = strlen(path), e = strlen(ext);
	return n > e && !strcasecmp(path + n - e, ext);
}

bool archiveIs(const char* path) {
	return hasExtension(path, ".zip") || hasExtension(path, ".7z");
}

static void removeAtExit(void) {
	for (int i = 0; i < MOST; i++) {
		if (opened[i] && opened[i]->folder[0]) unpackRemove(opened[i]->folder);
	}
}

static bool keep(struct Archive* a) {
	static bool atExit;
	pthread_mutex_lock(&lock);
	if (!atExit) atexit(removeAtExit);
	atExit = true;
	for (int i = 0; i < MOST; i++) {
		if (!opened[i]) {
			opened[i] = a;
			pthread_mutex_unlock(&lock);
			return true;
		}
	}
	pthread_mutex_unlock(&lock);
	return false;
}

// The images, best first (as unpack.c looks for them)
static const char* const kinds[] = { ".m3u", ".cue", ".ccd", ".mds", ".chd", ".pbp", ".ecm", ".iso" };
enum { KINDS = sizeof kinds / sizeof *kinds };

// In place: the image to load as "zip#member"; false if there's none, or it's a .chd (which libchdr
// reads by path) or a member that can't be read in place (*none says which)
static bool openInPlace(struct Archive* a, bool* none) {
	*none = false;
	a->inPlace = inPlaceOpen(a->path);
	if (!a->inPlace) return false;
	int best = KINDS, member = -1;
	for (int i = 0; i < inPlaceCount(a->inPlace); i++) {
		const char* name = inPlaceName(a->inPlace, i);
		for (int k = 0; k < best; k++) {
			if (hasExtension(name, kinds[k])) {
				best = k;
				member = i;
			}
		}
	}
	*none = member < 0;
	if (member < 0 || hasExtension(inPlaceName(a->inPlace, member), ".chd") || !inPlaceMember(a->inPlace, member)) {
		inPlaceClose(a->inPlace);
		a->inPlace = NULL;
		return false;
	}
	snprintf(a->image, sizeof a->image, "%s#%s", a->path, inPlaceName(a->inPlace, member));
	return true;
}

struct Archive* archiveOpen(const char* path, enum ArchiveMode mode, const char* folder, char* error, size_t errorSize) {
	struct Archive* a = calloc(1, sizeof *a);
	if (!a) {
		snprintf(error, errorSize, "Not enough memory");
		return NULL;
	}
	snprintf(a->path, sizeof a->path, "%s", path);
	a->asked = mode;
	if (!unpackSize(path, &a->size)) {
		snprintf(error, errorSize, "Can't read this archive");
		free(a);
		return NULL;
	}
	if (mode == ARCHIVE_IN_PLACE) {
		bool none = false;
		if (!hasExtension(path, ".7z") && openInPlace(a, &none)) {
			a->mode = ARCHIVE_IN_PLACE;
			if (keep(a)) return a;
			archiveClose(a);
			snprintf(error, errorSize, "Too many archives open");
			return NULL;
		}
		if (none) {
			snprintf(error, errorSize, "Archive: no disc image in the archive");
			free(a);
			return NULL;
		}
		mode = ARCHIVE_RAM;
	}
	// A .7z's disc is decoded whole into memory first, wherever it then goes
	uint64_t decode = hasExtension(path, ".7z") ? a->size : 0, spare = 256ull << 20, available = unpackMemoryAvailable();
	bool ram = mode != ARCHIVE_STORAGE;
	if (decode + spare > available || (ram && decode + a->size + spare > available)) {
		snprintf(error, errorSize, "Not enough RAM for this archive's disc (it needs %u MB, %u MB are free). Convert it to CHD%s",
		         (unsigned) ((decode + (ram ? a->size : 0)) >> 20), (unsigned) (available >> 20), ram ? ", or unpack archives to storage" : "");
		free(a);
		return NULL;
	}
	char why[256];
	if (mode == ARCHIVE_RAM_COMPRESSED) {
		// Compressed as it's unpacked (LZ4), stopping when the room runs out
		uint64_t limit = available - decode - spare;
		if (unpackToMemory(path, limit, a->image, sizeof a->image, why, sizeof why, &a->used)) {
			a->mode = ARCHIVE_RAM_COMPRESSED;
			if (keep(a)) return a;
			archiveClose(a);
			snprintf(error, errorSize, "Too many archives open");
			return NULL;
		}
		if (why[0]) {
			snprintf(error, errorSize, "Archive: %s. Convert it to CHD, or unpack archives to storage", why);
			free(a);
			return NULL;
		}
		// (an archived CHD: as it is, into RAM)
	}
	const char* base = "/dev/shm";
	if (ram) {
		struct statvfs shm;
		uint64_t shmFree = !statvfs("/dev/shm", &shm) ? (uint64_t) shm.f_bavail * shm.f_frsize : 0;
		if (a->size > shmFree) {
			snprintf(error, errorSize, "Not enough RAM for this archive's disc (it needs %u MB, %u MB are free). Convert it to CHD, or unpack archives to storage",
			         (unsigned) (a->size >> 20), (unsigned) (shmFree >> 20));
			free(a);
			return NULL;
		}
	} else {
		base = folder && folder[0] ? folder : "/tmp";
	}
	archiveRemoveStale(base);
	static unsigned made;
	snprintf(a->folder, sizeof a->folder, "%s/arqulators-archive-%d-%u", base, (int) getpid(), made++);
	unpackRemove(a->folder);
	if (!unpackToFolder(path, a->folder, a->image, sizeof a->image, why, sizeof why)) {
		snprintf(error, errorSize, "Archive: %s", why);
		free(a);
		return NULL;
	}
	a->mode = ram ? ARCHIVE_RAM : ARCHIVE_STORAGE;
	if (keep(a)) return a;
	archiveClose(a);
	snprintf(error, errorSize, "Too many archives open");
	return NULL;
}

const char* archiveImage(const struct Archive* a) {
	return a->image;
}

enum ArchiveMode archiveMode(const struct Archive* a) {
	return a->mode;
}

void archiveDescribe(const struct Archive* a, char* text, size_t size) {
	const char* why = a->asked == ARCHIVE_IN_PLACE && a->mode != ARCHIVE_IN_PLACE ?
	                  (hasExtension(a->path, ".7z") ? "A .7z can't be read in place: " : "This archive's disc can't be read in place: ") : "";
	switch (a->mode) {
	case ARCHIVE_IN_PLACE:
		snprintf(text, size, "Disc read from the archive in place.");
		break;
	case ARCHIVE_RAM_COMPRESSED:
		snprintf(text, size, "Disc unpacked into RAM, compressed to %u of %u MB.", (unsigned) (a->used >> 20), (unsigned) (a->size >> 20));
		break;
	default:
		snprintf(text, size, "%s%s unpacked into %s.", why, why[0] ? "disc" : "Disc", a->mode == ARCHIVE_STORAGE ? "storage" : "RAM");
		break;
	}
}

// ---- A member read in place, as a FILE*

struct Reader {
	struct InPlaceFile* file;
	int64_t at;
};

static ssize_t readerRead(void* cookie, char* buf, size_t n) {
	struct Reader* r = cookie;
	int64_t size = inPlaceFileSize(r->file);
	if (r->at >= size) return 0;
	if ((int64_t) n > size - r->at) n = (size_t) (size - r->at);
	if (!inPlaceFileRead(r->file, r->at, buf, n)) return -1;
	r->at += (int64_t) n;
	return (ssize_t) n;
}

static int readerSeek(void* cookie, off64_t* offset, int whence) {
	struct Reader* r = cookie;
	int64_t to = whence == SEEK_SET ? *offset : whence == SEEK_CUR ? r->at + *offset : inPlaceFileSize(r->file) + *offset;
	if (to < 0) return -1;
	*offset = r->at = to;
	return 0;
}

static int readerClose(void* cookie) {
	free(cookie);
	return 0;
}

#ifdef __ANDROID__
// (Android has fopencookie only from API 32, funopen64 from 24)
static int readerRead64(void* cookie, char* buf, int n) {
	return (int) readerRead(cookie, buf, (size_t) n);
}

static fpos64_t readerSeek64(void* cookie, fpos64_t offset, int whence) {
	off64_t at = offset;
	return readerSeek(cookie, &at, whence) ? -1 : at;
}
#endif

static FILE* readerOpen(struct InPlaceFile* file) {
	struct Reader* r = calloc(1, sizeof *r);
	if (!r) return NULL;
	r->file = file;
#ifdef __ANDROID__
	FILE* f = funopen64(r, readerRead64, NULL, readerSeek64, readerClose);
#else
	cookie_io_functions_t io = { readerRead, NULL, readerSeek, readerClose };
	FILE* f = fopencookie(r, "r", io);
#endif
	if (!f) free(r);
	return f;
}

FILE* archiveFopen(const char* path) {
	pthread_mutex_lock(&lock);
	struct Archive* a = NULL;
	for (int i = 0; i < MOST && !a; i++) {
		size_t n = opened[i] ? strlen(opened[i]->path) : 0;
		if (opened[i] && !strncmp(path, opened[i]->path, n) && path[n] == '#') a = opened[i];
	}
	pthread_mutex_unlock(&lock);
	if (!a) return NULL;
	if (a->mode == ARCHIVE_RAM_COMPRESSED) return unpackFopen(path, "rb");
	if (a->mode != ARCHIVE_IN_PLACE) return NULL;
	// The member by its whole name, or by its name without folders (a sheet naming its files without
	// the folder they're in)
	const char* name = path + strlen(a->path) + 1;
	int member = -1;
	for (int i = 0; i < inPlaceCount(a->inPlace) && member < 0; i++) {
		if (!strcasecmp(inPlaceName(a->inPlace, i), name)) member = i;
	}
	if (member < 0) member = inPlaceFind(a->inPlace, name);
	struct InPlaceFile* file = member < 0 ? NULL : inPlaceMember(a->inPlace, member);
	FILE* f = file ? readerOpen(file) : NULL;
	// Its points made ahead of the game, with any other member's asked for
	if (f) inPlaceIndex(a->inPlace);
	return f;
}

void archiveClose(struct Archive* a) {
	if (!a) return;
	pthread_mutex_lock(&lock);
	for (int i = 0; i < MOST; i++) {
		if (opened[i] == a) opened[i] = NULL;
	}
	pthread_mutex_unlock(&lock);
	if (a->inPlace) inPlaceClose(a->inPlace);
	if (a->mode == ARCHIVE_RAM_COMPRESSED) unpackFreeMemory();
	if (a->folder[0]) unpackRemove(a->folder);
	free(a);
}

void archiveRemoveStale(const char* folder) {
	DIR* d = opendir(folder);
	if (!d) return;
	struct dirent* e;
	while ((e = readdir(d))) {
		int pid;
		unsigned n;
		char rest;
		// (arq_psx-zip-pid: arqPSX's before Arqulators had them)
		if (sscanf(e->d_name, "arqulators-archive-%d-%u%c", &pid, &n, &rest) != 2 && sscanf(e->d_name, "arq_psx-zip-%d%c", &pid, &rest) != 1) continue;
		if (pid <= 0 || pid == (int) getpid() || !(kill(pid, 0) && errno == ESRCH)) continue;
		char path[4200];
		snprintf(path, sizeof path, "%s/%s", folder, e->d_name);
		unpackRemove(path);
	}
	closedir(d);
}
