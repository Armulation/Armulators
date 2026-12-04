/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "unpack.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <miniz.h>
#include "lz4.h"
#include "7z.h"
#include "7zCrc.h"
#include "7zFile.h"

static size_t readAt(void* opaque, mz_uint64 offset, void* buf, size_t n) {
	FILE* f = opaque;
	if (fseeko(f, (off_t) offset, SEEK_SET)) return 0;
	return fread(buf, 1, n, f);
}

static size_t writeOut(void* opaque, mz_uint64 offset, const void* buf, size_t n) {
	(void) offset;
	return fwrite(buf, 1, n, (FILE*) opaque);
}

static bool hasExtension(const char* name, const char* ext);

// The unpacking backend of archive.h (from arqPSX): a .zip's or .7z's files unpacked to a folder,
// or into RAM as LZ4-compressed blocks read back through a FILE*.

// A .zip or a .7z: its files by index (a 7z's decoded a solid block at a time, kept for the next file)
struct Packed {
	bool sevenZip;
	mz_zip_archive z;
	FILE* f;
	CFileInStream file;
	CLookToRead2 look;
	CSzArEx db;
	Byte* block;
	size_t blockSize;
	uint32_t blockIndex;
};

static void* szAlloc(ISzAllocPtr p, size_t size) {
	(void) p;
	return size ? malloc(size) : NULL;
}

static void szFree(ISzAllocPtr p, void* address) {
	(void) p;
	free(address);
}

static const ISzAlloc alloc = { szAlloc, szFree };

static bool packedOpen(struct Packed* a, const char* path) {
	memset(a, 0, sizeof *a);
	a->sevenZip = hasExtension(path, ".7z");
	if (!a->sevenZip) {
		a->f = fopen(path, "rb");
		if (!a->f) return false;
		fseeko(a->f, 0, SEEK_END);
		off_t size = ftello(a->f);
		a->z.m_pRead = readAt;
		a->z.m_pIO_opaque = a->f;
		if (size > 0 && mz_zip_reader_init(&a->z, (mz_uint64) size, 0)) return true;
		fclose(a->f);
		return false;
	}
	static bool crc;
	if (!crc) CrcGenerateTable();
	crc = true;
	if (InFile_Open(&a->file.file, path)) return false;
	FileInStream_CreateVTable(&a->file);
	LookToRead2_CreateVTable(&a->look, False);
	a->look.buf = malloc(1 << 18);
	a->look.bufSize = 1 << 18;
	a->look.realStream = &a->file.vt;
	LookToRead2_Init(&a->look);
	SzArEx_Init(&a->db);
	a->blockIndex = 0xFFFFFFFF;
	if (a->look.buf && SzArEx_Open(&a->db, &a->look.vt, &alloc, &alloc) == SZ_OK) return true;
	SzArEx_Free(&a->db, &alloc);
	free(a->look.buf);
	File_Close(&a->file.file);
	return false;
}

static void packedClose(struct Packed* a) {
	if (!a->sevenZip) {
		mz_zip_reader_end(&a->z);
		fclose(a->f);
		return;
	}
	free(a->block);
	SzArEx_Free(&a->db, &alloc);
	free(a->look.buf);
	File_Close(&a->file.file);
}

static unsigned packedCount(struct Packed* a) {
	return a->sevenZip ? a->db.NumFiles : mz_zip_reader_get_num_files(&a->z);
}

// File i's name (UTF-8), size, and whether it's a folder
static bool packedEntry(struct Packed* a, unsigned i, char* name, size_t n, uint64_t* size, bool* folder) {
	if (!a->sevenZip) {
		mz_zip_archive_file_stat st;
		if (!mz_zip_reader_file_stat(&a->z, i, &st)) return false;
		snprintf(name, n, "%s", st.m_filename);
		*size = st.m_uncomp_size;
		*folder = st.m_is_directory;
		return true;
	}
	uint16_t utf16[1024];
	if (SzArEx_GetFileNameUtf16(&a->db, i, NULL) > sizeof utf16 / sizeof *utf16) return false;
	SzArEx_GetFileNameUtf16(&a->db, i, utf16);
	size_t o = 0;
	for (size_t k = 0; utf16[k] && o + 4 < n; k++) {
		uint32_t c = utf16[k];
		if (c >= 0xD800 && c < 0xDC00 && utf16[k + 1] >= 0xDC00 && utf16[k + 1] < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (utf16[++k] - 0xDC00);
		if (c < 0x80) name[o++] = (char) c;
		else if (c < 0x800) name[o++] = (char) (0xC0 | c >> 6), name[o++] = (char) (0x80 | (c & 63));
		else if (c < 0x10000) name[o++] = (char) (0xE0 | c >> 12), name[o++] = (char) (0x80 | (c >> 6 & 63)), name[o++] = (char) (0x80 | (c & 63));
		else name[o++] = (char) (0xF0 | c >> 18), name[o++] = (char) (0x80 | (c >> 12 & 63)), name[o++] = (char) (0x80 | (c >> 6 & 63)), name[o++] = (char) (0x80 | (c & 63));
	}
	name[o] = 0;
	*size = SzArEx_GetFileSize(&a->db, i);
	*folder = SzArEx_IsDir(&a->db, i);
	return true;
}

// File i's bytes, to write in pieces (a 7z's whole solid block is decoded into memory first)
static bool packedExtract(struct Packed* a, unsigned i, size_t (*write)(void*, mz_uint64, const void*, size_t), void* opaque) {
	if (!a->sevenZip) return mz_zip_reader_extract_to_callback(&a->z, i, write, opaque, 0);
	size_t offset = 0, size = 0;
	if (SzArEx_Extract(&a->db, &a->look.vt, i, &a->blockIndex, &a->block, &a->blockSize, &offset, &size, &alloc, &alloc) != SZ_OK) return false;
	for (size_t at = 0; at < size; at += 1 << 20) {
		size_t n = size - at < (1u << 20) ? size - at : 1u << 20;
		if (write(opaque, at, a->block + offset + at, n) != n) return false;
	}
	return true;
}

bool unpackSize(const char* zip, uint64_t* size) {
	struct Packed a;
	if (!packedOpen(&a, zip)) return false;
	*size = 0;
	for (unsigned i = 0; i < packedCount(&a); i++) {
		char name[1024];
		uint64_t n;
		bool folder;
		if (packedEntry(&a, i, name, sizeof name, &n, &folder) && !folder) *size += n;
	}
	packedClose(&a);
	return true;
}

static bool hasExtension(const char* name, const char* ext) {
	size_t n = strlen(name), e = strlen(ext);
	return n > e && !strcasecmp(name + n - e, ext);
}

// Its folders made, from the one the files go into on
static void makeFolders(const char* path, size_t from) {
	char p[4096];
	snprintf(p, sizeof p, "%s", path);
	for (char* c = p + from; *c; c++) {
		if (*c != '/') continue;
		*c = 0;
		mkdir(p, 0755);
		*c = '/';
	}
}

bool unpackToFolder(const char* zip, const char* folder, char* image, size_t imageSize, char* error, size_t errorSize) {
	static const char* const kinds[] = { ".m3u", ".cue", ".ccd", ".mds", ".chd", ".pbp", ".ecm", ".iso" };
	struct Packed a;
	if (!packedOpen(&a, zip)) {
		snprintf(error, errorSize, "can't read the archive");
		return false;
	}
	mkdir(folder, 0700);
	int best = (int) (sizeof kinds / sizeof *kinds);
	image[0] = 0;
	bool ok = true;
	for (unsigned i = 0; ok && i < packedCount(&a); i++) {
		char name[1024];
		uint64_t size;
		bool isFolder;
		if (!packedEntry(&a, i, name, sizeof name, &size, &isFolder) || isFolder) continue;
		// (no way out of the folder)
		if (name[0] == '/' || strstr(name, "..")) continue;
		char path[4096];
		snprintf(path, sizeof path, "%s/%s", folder, name);
		makeFolders(path, strlen(folder) + 1);
		FILE* out = fopen(path, "wb");
		ok = out && packedExtract(&a, i, writeOut, out);
		if (out && fclose(out)) ok = false;
		if (!ok) {
			snprintf(error, errorSize, "can't unpack %s (%s)", name, out ? "damaged, or a kind of compression that isn't read" : "no room to write it");
			break;
		}
		for (int k = 0; k < best; k++) {
			if (hasExtension(name, kinds[k])) {
				best = k;
				snprintf(image, imageSize, "%s", path);
			}
		}
	}
	packedClose(&a);
	if (ok && !image[0]) {
		snprintf(error, errorSize, "no disc image in the archive");
		ok = false;
	}
	if (!ok) unpackRemove(folder);
	return ok;
}

void unpackRemove(const char* folder) {
	DIR* d = opendir(folder);
	if (!d) return;
	struct dirent* e;
	while ((e = readdir(d))) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
		char path[4096];
		snprintf(path, sizeof path, "%s/%s", folder, e->d_name);
		struct stat st;
		if (!lstat(path, &st) && S_ISDIR(st.st_mode)) unpackRemove(path);
		else unlink(path);
	}
	closedir(d);
	rmdir(folder);
}

uint64_t unpackMemoryAvailable(void) {
	FILE* f = fopen("/proc/meminfo", "r");
	if (!f) return 0;
	char line[256];
	uint64_t kb = 0;
	while (fgets(line, sizeof line, f)) {
		if (sscanf(line, "MemAvailable: %lu kB", (unsigned long*) &kb) == 1) break;
	}
	fclose(f);
	return kb * 1024;
}

// The disc unpacked into RAM: its files, each in BLOCK-sized blocks compressed with LZ4
enum { BLOCK = 65536 };

struct MemFile {
	char path[4200];
	uint64_t size;
	char** blocks;  // each malloc'ed, LZ4-compressed (a block that doesn't compress is kept as it is)
	int* lengths;   // its compressed length (BLOCK or the last block's size when kept as it is)
	size_t count;
};

static struct MemFile* memFiles;
static size_t memCount;

struct Unpacking {
	struct MemFile* file;
	unsigned char block[BLOCK];
	size_t fill;
	uint64_t used, limit;
	bool full;
};

static bool keepBlock(struct Unpacking* u) {
	struct MemFile* m = u->file;
	int n = (int) u->fill, cap = LZ4_compressBound(BLOCK);
	char* out = malloc((size_t) cap);
	if (!out) return false;
	int len = LZ4_compress_default((const char*) u->block, out, n, cap);
	if (len <= 0 || len >= n) {
		memcpy(out, u->block, (size_t) n);
		len = -n;  // (kept as it is)
	}
	char* fit = realloc(out, (size_t) (len < 0 ? -len : len));
	if (fit) out = fit;
	char** blocks = realloc(m->blocks, (m->count + 1) * sizeof *blocks);
	int* lengths = blocks ? realloc(m->lengths, (m->count + 1) * sizeof *lengths) : NULL;
	if (blocks) m->blocks = blocks;
	if (lengths) m->lengths = lengths;
	if (!blocks || !lengths) {
		free(out);
		return false;
	}
	m->blocks[m->count] = out;
	m->lengths[m->count++] = len;
	u->used += (uint64_t) (len < 0 ? -len : len);
	u->fill = 0;
	if (u->used > u->limit) u->full = true;
	return !u->full;
}

static size_t writeBlocks(void* opaque, mz_uint64 offset, const void* buf, size_t n) {
	(void) offset;
	struct Unpacking* u = opaque;
	const unsigned char* p = buf;
	size_t left = n;
	while (left) {
		size_t take = BLOCK - u->fill < left ? BLOCK - u->fill : left;
		memcpy(u->block + u->fill, p, take);
		u->fill += take;
		p += take;
		left -= take;
		u->file->size += take;
		if (u->fill == BLOCK && !keepBlock(u)) return 0;
	}
	return n;
}

void unpackFreeMemory(void) {
	for (size_t i = 0; i < memCount; i++) {
		for (size_t b = 0; b < memFiles[i].count; b++) free(memFiles[i].blocks[b]);
		free(memFiles[i].blocks);
		free(memFiles[i].lengths);
	}
	free(memFiles);
	memFiles = NULL;
	memCount = 0;
}

bool unpackToMemory(const char* zip, uint64_t limit, char* image, size_t imageSize, char* error, size_t errorSize, uint64_t* used) {
	static const char* const kinds[] = { ".m3u", ".cue", ".ccd", ".mds", ".pbp", ".ecm", ".iso" };
	struct Packed a;
	error[0] = image[0] = 0;
	if (!packedOpen(&a, zip)) {
		snprintf(error, errorSize, "can't read the archive");
		return false;
	}
	unpackFreeMemory();
	unsigned files = packedCount(&a);
	for (unsigned i = 0; i < files; i++) {
		char name[1024];
		uint64_t size;
		bool isFolder;
		if (packedEntry(&a, i, name, sizeof name, &size, &isFolder) && hasExtension(name, ".chd")) {
			packedClose(&a);
			return false;
		}
	}
	memFiles = calloc(files ? files : 1, sizeof *memFiles);
	struct Unpacking* u = malloc(sizeof *u);
	bool ok = memFiles && u;
	int best = (int) (sizeof kinds / sizeof *kinds);
	if (u) {
		u->used = 0;
		u->limit = limit;
		u->full = false;
	}
	for (unsigned i = 0; ok && i < files; i++) {
		char name[1024];
		uint64_t size;
		bool isFolder;
		if (!packedEntry(&a, i, name, sizeof name, &size, &isFolder) || isFolder) continue;
		struct MemFile* m = &memFiles[memCount++];
		snprintf(m->path, sizeof m->path, "%s#%s", zip, name);
		u->file = m;
		u->fill = 0;
		ok = packedExtract(&a, i, writeBlocks, u) && (!u->fill || keepBlock(u));
		if (!ok) {
			if (u->full) snprintf(error, errorSize, "it needs more RAM than is free, even compressed");
			else snprintf(error, errorSize, "can't unpack %s", name);
			break;
		}
		for (int k = 0; k < best; k++) {
			if (hasExtension(name, kinds[k])) {
				best = k;
				snprintf(image, imageSize, "%s", m->path);
			}
		}
	}
	if (u) *used = u->used;
	free(u);
	packedClose(&a);
	if (ok && !image[0]) {
		snprintf(error, errorSize, "no disc image in the archive");
		ok = false;
	}
	if (!ok) {
		unpackFreeMemory();
		if (!error[0]) snprintf(error, errorSize, "not enough memory");
	}
	return ok;
}

// A reader of one: its place, and the block last decompressed
struct MemReader {
	const struct MemFile* file;
	uint64_t at;
	size_t cached;
	unsigned char block[BLOCK];
};

static ssize_t memRead(void* cookie, char* buf, size_t n) {
	struct MemReader* r = cookie;
	const struct MemFile* m = r->file;
	size_t done = 0;
	while (done < n && r->at < m->size) {
		size_t b = (size_t) (r->at / BLOCK), off = (size_t) (r->at % BLOCK);
		size_t bytes = b + 1 == m->count ? (size_t) (m->size - (uint64_t) b * BLOCK) : BLOCK;
		if (r->cached != b) {
			int len = m->lengths[b];
			if (len < 0) memcpy(r->block, m->blocks[b], (size_t) -len);
			else if (LZ4_decompress_safe(m->blocks[b], (char*) r->block, len, BLOCK) != (int) bytes) return -1;
			r->cached = b;
		}
		size_t take = bytes - off < n - done ? bytes - off : n - done;
		memcpy(buf + done, r->block + off, take);
		done += take;
		r->at += take;
	}
	return (ssize_t) done;
}

static int memSeek(void* cookie, off64_t* offset, int whence) {
	struct MemReader* r = cookie;
	int64_t at = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t) r->at : (int64_t) r->file->size;
	at += *offset;
	if (at < 0) return -1;
	r->at = (uint64_t) at;
	*offset = at;
	return 0;
}

static int memClose(void* cookie) {
	free(cookie);
	return 0;
}

#ifdef __ANDROID__
// (Android has fopencookie only from API 32, funopen64 from 24)
static int memRead64(void* cookie, char* buf, int n) {
	return (int) memRead(cookie, buf, (size_t) n);
}

static fpos64_t memSeek64(void* cookie, fpos64_t offset, int whence) {
	off64_t at = offset;
	return memSeek(cookie, &at, whence) ? -1 : at;
}
#endif

FILE* unpackFopen(const char* path, const char* mode) {
	if (strchr(mode, 'w') || strchr(mode, 'a')) return NULL;
	for (size_t i = 0; i < memCount; i++) {
		if (strcmp(memFiles[i].path, path)) continue;
		struct MemReader* r = malloc(sizeof *r);
		if (!r) return NULL;
		r->file = &memFiles[i];
		r->at = 0;
		r->cached = (size_t) -1;
#ifdef __ANDROID__
		FILE* f = funopen64(r, memRead64, NULL, memSeek64, memClose);
#else
		cookie_io_functions_t io = { memRead, NULL, memSeek, memClose };
		FILE* f = fopencookie(r, mode, io);
#endif
		if (!f) free(r);
		return f;
	}
	return NULL;
}
