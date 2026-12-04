/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <libchdr/chd.h>
#include <miniz.h>
#include "disc.h"
#include "archive.h"
#include "discaudio.h"

// Disc images: .cue sheets with their .bin files, CloneCD .ccd files with their .img (and .sub), .iso
// (one track of 2048-byte sectors), .chd, .mds/.mdf, .ecm, a PlayStation .pbp, and .m3u lists of any
// of them; in an archive too, opened with archive.h first. The track layout (pregaps in and out of
// the image, postgaps) and the subchannel Q made for each sector follow Mednafen's CDAccess_Image and
// Beetle PSX's CDAccess_CHD (GPL-2.0-or-later). arqPSX and arqSAT read their discs with it.

// The PlayStation's own handling (discSetPlayStation): Mode 1 sectors read as Mode 2 Form 1, and a
// LibCrypt disc's .sbi and a .ppf patch beside the image applied.
static bool playStation;

void discSetPlayStation(bool on) {
	playStation = on;
}

// A file of the disc: one of an archive's (archive.h), or one on storage
static FILE* discFopen(const char* path, const char* mode) {
	FILE* f = archiveFopen(path);
	return f ? f : fopen(path, mode);
}

enum { FORMAT_AUDIO = DISC_FORMAT_AUDIO, FORMAT_MODE1 = DISC_FORMAT_MODE1_2048, FORMAT_MODE1_RAW = DISC_FORMAT_MODE1, FORMAT_MODE2_RAW = DISC_FORMAT_MODE2 };

struct Track {
	int format;
	uint8_t control;
	int32_t lba, pregap, pregapDv, sectors, postgap;
	int32_t index[100];
	FILE* file;            // .bin; NULL for a .chd
	int64_t fileOffset;    // bytes (.bin) or frames (.chd) of the first INDEX 01 sector
	int sectorSize;
	bool audioMsbFirst;
	struct DiscAudio* audio;  // a compressed audio file's decoder (discaudio.h), or NULL
	int32_t loop;             // a cue sheet's REM LOOP, sectors into the track (-1: none)
	bool noLoop;              // its REM NOLOOP
	bool absent;              // a number the cue sheet skips (MD+ sheets number tracks by what the game asks for)
	// A cue sheet's files run on one after another, so the sectors at the start of the next file, before
	// the next track's first INDEX, are the end of this track.
	int32_t runOn;
	FILE* runOnFile;
	struct DiscAudio* runOnAudio;
	int64_t runOnBase;
	int subMode;  // the subchannel the image records for it: SUB_NONE, SUB_RW (deinterleaved) or SUB_RW_RAW
};

enum { SUB_NONE, SUB_RW, SUB_RW_RAW };

// Deinterleaved P-W subchannel (12 bytes a channel) to the interleaved layout (Mednafen's
// subpw_interleave, CDUtility.cpp).
static void subpwInterleave(const uint8_t* in, uint8_t* out) {
	for (unsigned d = 0; d < 12; d++) {
		for (unsigned bit = 0; bit < 8; bit++) {
			uint8_t raw = 0;
			for (unsigned ch = 0; ch < 8; ch++) raw |= ((in[ch * 12 + d] >> (7 - bit)) & 1) << (7 - ch);
			out[(d << 3) + bit] = raw;
		}
	}
}

enum { HUNK_SLOTS = 4 };

// From files beside the image: subchannel Q as a LibCrypt disc has it (name.sbi), and bytes of the
// image patched (name.ppf)
struct SubQ {
	int32_t lba;
	uint8_t q[12];
};

struct Patch {
	uint64_t offset;
	uint32_t length;
	const uint8_t* data;
};

struct Disc {
	struct SubQ* subq;
	int subqCount;
	struct Patch* patches;
	int patchCount;
	uint8_t* ppf;
	// The image read into memory (discPreload): a .chd's hunks decoded, or each .bin file's bytes
	uint8_t* preloaded;
	// A .ccd's subchannel, deinterleaved, 96 bytes a sector from LBA 0
	uint8_t* sub;
	int32_t subSectors;
	// A .pbp's disc: its blocks of 16 sectors (file offset, size), the one decoded last
	FILE* pbp;
	int64_t* pbpOffset;
	uint32_t* pbpSize;
	int32_t pbpBlocks, pbpBlock;
	uint8_t pbpRaw[16 * 2352], pbpIn[16 * 2352];
	uint8_t* fileData[100];
	size_t fileSize[100];
	struct Ecm* ecm[100];
	struct DiscAudio* audio[100];  // the files that are compressed audio
	struct Track tracks[100];
	int first, last;
	int32_t total;
	struct Toc toc;
	FILE* files[100];
	int fileCount;
	// The archive discOpen opened it from (a .zip or .7z given to it), closed with it
	struct Archive* archive;
	chd_file* chd;
	uint8_t* hunk;
	uint32_t hunkBytes, hunks;
	int64_t hunkNumber;
	// The last few hunks, and the next one decoded by a thread of its own while the game runs (it
	// owns the slot it decodes into and the chd while busy)
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t changed;
	bool threaded, busy, quit;
	uint8_t* slots[HUNK_SLOTS];
	int64_t slotHunk[HUNK_SLOTS];  // the hunk each holds, or -1
	unsigned slotUsed[HUNK_SLOTS], useClock;
	int current, busySlot;
	int64_t want;  // the hunk the thread decodes while busy
};

static void makeToc(struct Disc* d) {
	struct Toc* t = &d->toc;
	memset(t, 0, sizeof *t);
	t->first_track = d->first;
	t->last_track = d->last;
	t->disc_type = DISC_TYPE_CDDA_OR_M1;
	for (int i = d->first; i <= d->last; i++) {
		if (d->tracks[i].absent) continue;
		t->tracks[i].adr = 1;
		t->tracks[i].control = d->tracks[i].control;
		t->tracks[i].lba = d->tracks[i].lba;
		t->tracks[i].valid = true;
		if (d->tracks[i].format == FORMAT_MODE2_RAW) {
			t->disc_type = DISC_TYPE_CD_XA;
		}
	}
	t->tracks[100].adr = 1;
	t->tracks[100].control = d->tracks[d->last].control & 4;
	t->tracks[100].lba = d->total;
	t->tracks[100].valid = true;
}

static void finishIndexes(struct Disc* d) {
	for (int x = d->first; x <= d->last; x++) {
		struct Track* t = &d->tracks[x];
		int32_t base = t->index[1];
		for (int i = 0; i < 100; i++) {
			t->index[i] = i == 0 || t->index[i] == -1 ? INT32_MAX : t->lba + (t->index[i] - base);
		}
	}
}

// .chd

static void* readAhead(void* arg) {
	struct Disc* d = arg;
	pthread_mutex_lock(&d->lock);
	for (;;) {
		while (!d->busy && !d->quit) pthread_cond_wait(&d->changed, &d->lock);
		if (d->quit) break;
		int64_t hunk = d->want;
		int slot = d->busySlot;
		pthread_mutex_unlock(&d->lock);
		bool ok = chd_read(d->chd, (uint32_t) hunk, d->slots[slot]) == CHDERR_NONE;
		pthread_mutex_lock(&d->lock);
		d->slotHunk[slot] = ok ? hunk : -1;
		d->busy = false;
		pthread_cond_broadcast(&d->changed);
	}
	pthread_mutex_unlock(&d->lock);
	return NULL;
}

// The slot holding hunk (not the one being decoded into), or -1.
static int findSlot(struct Disc* d, int64_t hunk) {
	for (int i = 0; i < HUNK_SLOTS; i++) {
		if (d->slotHunk[i] == hunk && !(d->busy && i == d->busySlot)) return i;
	}
	return -1;
}

// The least recently used slot besides the current one.
static int spareSlot(struct Disc* d) {
	int best = -1;
	for (int i = 0; i < HUNK_SLOTS; i++) {
		if (i != d->current && (best < 0 || d->slotUsed[i] < d->slotUsed[best])) best = i;
	}
	return best;
}

// d->hunk = the hunk (false when it can't be read); the one after it is decoded ahead.
static bool loadHunk(struct Disc* d, int64_t hunk) {
	if (hunk == d->hunkNumber) return true;
	if (!d->threaded) {
		d->hunkNumber = chd_read(d->chd, (uint32_t) hunk, d->hunk) == CHDERR_NONE ? hunk : -1;
		return d->hunkNumber == hunk;
	}
	pthread_mutex_lock(&d->lock);
	while (d->busy && d->want == hunk) pthread_cond_wait(&d->changed, &d->lock);
	int slot = findSlot(d, hunk);
	if (slot < 0) {
		while (d->busy) pthread_cond_wait(&d->changed, &d->lock);
		slot = spareSlot(d);
		d->slotHunk[slot] = chd_read(d->chd, (uint32_t) hunk, d->slots[slot]) == CHDERR_NONE ? hunk : -1;
	}
	d->current = slot;
	d->slotUsed[slot] = ++d->useClock;
	d->hunk = d->slots[slot];
	d->hunkNumber = d->slotHunk[slot];
	if (d->hunkNumber == hunk && hunk + 1 < d->hunks && !d->busy && findSlot(d, hunk + 1) < 0) {
		d->busySlot = spareSlot(d);
		d->slotHunk[d->busySlot] = -1;
		d->want = hunk + 1;
		d->busy = true;
		pthread_cond_broadcast(&d->changed);
	}
	pthread_mutex_unlock(&d->lock);
	return d->hunkNumber == hunk;
}

static struct Disc* newDisc(void) {
	struct Disc* d = calloc(1, sizeof *d);
	for (int i = 0; i < 100; i++) d->tracks[i].loop = -1;
	return d;
}

static struct Disc* openChd(const char* path) {
	chd_file* chd;
	if (chd_open(path, CHD_OPEN_READ, NULL, &chd) != CHDERR_NONE) {
		return NULL;
	}
	struct Disc* d = newDisc();
	d->chd = chd;
	d->hunkBytes = chd_get_header(chd)->hunkbytes;
	d->hunks = chd_get_header(chd)->totalhunks;
	d->hunk = malloc(d->hunkBytes);
	d->hunkNumber = -1;
	int32_t plba = -150;
	int64_t offset = 0;
	d->first = 1;
	for (int i = 0; i < 99; i++) {
		char meta[256];
		uint32_t length;
		int track = 0, frames = 0, pregap = 0, postgap = 0;
		char type[64] = "", subtype[64] = "", pgtype[64] = "", pgsub[64] = "";
		if (chd_get_metadata(chd, CDROM_TRACK_METADATA2_TAG, i, meta, sizeof meta - 1, &length, NULL, NULL) == CHDERR_NONE) {
			meta[length < sizeof meta ? length : sizeof meta - 1] = 0;
			sscanf(meta, "TRACK:%d TYPE:%63s SUBTYPE:%63s FRAMES:%d PREGAP:%d PGTYPE:%63s PGSUB:%63s POSTGAP:%d", &track, type, subtype, &frames, &pregap, pgtype, pgsub, &postgap);
		} else if (chd_get_metadata(chd, CDROM_TRACK_METADATA_TAG, i, meta, sizeof meta - 1, &length, NULL, NULL) == CHDERR_NONE) {
			meta[length < sizeof meta ? length : sizeof meta - 1] = 0;
			sscanf(meta, "TRACK:%d TYPE:%63s SUBTYPE:%63s FRAMES:%d", &track, type, subtype, &frames);
		} else {
			break;
		}
		if (track < 1 || track > 99) break;
		struct Track* t = &d->tracks[track];
		if (!strncmp(type, "AUDIO", 5)) {
			t->format = FORMAT_AUDIO;
			t->control = 0;
		} else if (!strncmp(type, "MODE1_RAW", 9)) {
			t->format = FORMAT_MODE1_RAW;
			t->control = SUBQ_CTRLF_DATA;
		} else if (!strncmp(type, "MODE1", 5)) {
			t->format = FORMAT_MODE1;  // 2048 bytes of each frame
			t->control = SUBQ_CTRLF_DATA;
		} else {
			t->format = FORMAT_MODE2_RAW;
			t->control = SUBQ_CTRLF_DATA;
		}
		t->audioMsbFirst = true;
		// Recorded subchannel (LibCrypt discs) trails each sector in the hunk (Beetle PSX's CDAccess_CHD)
		t->subMode = !strncmp(subtype, "RW_RAW", 6) ? SUB_RW_RAW : !strncmp(subtype, "RW", 2) ? SUB_RW : SUB_NONE;
		t->pregap = track == 1 ? 150 : pgtype[0] == 'V' ? 0 : pregap;
		t->pregapDv = pgtype[0] == 'V' ? pregap : 0;
		plba += t->pregap + t->pregapDv;
		t->lba = plba;
		t->postgap = postgap;
		t->sectors = frames - t->pregapDv;
		offset += t->pregapDv;
		t->fileOffset = offset;
		offset += frames - t->pregapDv;
		offset += t->postgap;
		offset += ((frames + 3) & ~3) - frames;
		plba += frames - t->pregapDv + t->postgap;
		for (int k = 0; k < 100; k++) t->index[k] = -1;
		t->index[1] = 0;
		d->last = track;
	}
	if (!d->last) {
		chd_close(chd);
		free(d->hunk);
		free(d);
		return NULL;
	}
	d->total = plba;
	finishIndexes(d);
	makeToc(d);
	bool slots = true;
	d->slots[0] = d->hunk;
	for (int i = 0; i < HUNK_SLOTS; i++) {
		if (i) d->slots[i] = malloc(d->hunkBytes);
		if (!d->slots[i]) slots = false;
		d->slotHunk[i] = -1;
	}
	pthread_mutex_init(&d->lock, NULL);
	pthread_cond_init(&d->changed, NULL);
	d->threaded = slots && pthread_create(&d->thread, NULL, readAhead, d) == 0;
	return d;
}

// .cue

static int32_t msf(const char* s) {
	int m = 0, sec = 0, f = 0;
	sscanf(s, "%d:%d:%d", &m, &sec, &f);
	return (m * 60 + sec) * 75 + f;
}

static char* nextToken(char** p) {
	char* s = *p;
	while (*s && isspace((unsigned char) *s)) s++;
	if (!*s) return NULL;
	char* start;
	if (*s == '"') {
		start = ++s;
		while (*s && *s != '"') s++;
	} else {
		start = s;
		while (*s && !isspace((unsigned char) *s)) s++;
	}
	if (*s) *s++ = 0;
	*p = s;
	return start;
}

static void pathNextTo(char* out, size_t size, const char* base, const char* name) {
	const char* slash = strrchr(base, '/');
	// A member of an archive at its top ("Game.zip#Game.cue"): the file is the archive's member too
	const char* hash = strrchr(base, '#');
	if (hash && (!slash || hash > slash)) {
		char archive[1024];
		size_t length = (size_t) (hash - base);
		if (length < sizeof archive) {
			memcpy(archive, base, length);
			archive[length] = 0;
		}
		if (length < sizeof archive && archiveIs(archive)) {
			if (snprintf(out, size, "%s#%s", archive, name[0] == '/' ? name + 1 : name) >= (int) size) out[0] = 0;
			return;
		}
	}
	if (name[0] == '/' || !slash) {
		snprintf(out, size, "%s", name);
	} else {
		snprintf(out, size, "%.*s/%s", (int) (slash - base), base, name);
	}
}

// .ecm (Neill Corlett's Error Code Modeler): an image with the sync, EDC and ECC of its sectors left
// out where they can be made again. After "ECM\0", records: a byte with the type in bits 0-1 and the
// count less one from bit 2 (7 more bits a byte while bit 7 is set); type 0 = that many bytes as
// they are, 1 = mode 1 sectors (address, 2048 bytes), 2 = mode 2 form 1 (subheader, 2048 bytes), 3 =
// form 2 (subheader, 2324 bytes), the last two without sync and header; 0xFFFFFFFF ends them. Read
// a sector at a time, after unecm.c (GPL-2.0-or-later).
struct EcmRecord {
	int64_t out, in;
	uint32_t count;
	uint8_t type;
};

struct Ecm {
	FILE* f;
	struct EcmRecord* records;
	int count;
	int64_t size;
};

static const uint32_t ecmIn[4] = { 1, 0x803, 0x804, 0x918 }, ecmOut[4] = { 1, 2352, 2336, 2336 };
static uint8_t eccF[256], eccB[256];
static uint32_t edcLut[256];

static void eccedcInit(void) {
	for (uint32_t i = 0; i < 256; i++) {
		uint32_t j = (i << 1) ^ (i & 0x80 ? 0x11D : 0);
		eccF[i] = (uint8_t) j;
		eccB[i ^ j] = (uint8_t) i;
		uint32_t edc = i;
		for (j = 0; j < 8; j++) edc = (edc >> 1) ^ (edc & 1 ? 0xD8018001 : 0);
		edcLut[i] = edc;
	}
}

static void edcBlock(const uint8_t* src, size_t size, uint8_t* dest) {
	uint32_t edc = 0;
	while (size--) edc = (edc >> 8) ^ edcLut[(edc ^ *src++) & 0xFF];
	for (int i = 0; i < 4; i++) dest[i] = (uint8_t) (edc >> (8 * i));
}

static void eccBlock(const uint8_t* src, uint32_t majorCount, uint32_t minorCount, uint32_t majorMult, uint32_t minorInc, uint8_t* dest) {
	uint32_t size = majorCount * minorCount;
	for (uint32_t major = 0; major < majorCount; major++) {
		uint32_t index = (major >> 1) * majorMult + (major & 1);
		uint8_t a = 0, b = 0;
		for (uint32_t minor = 0; minor < minorCount; minor++) {
			uint8_t temp = src[index];
			index += minorInc;
			if (index >= size) index -= size;
			a ^= temp;
			b ^= temp;
			a = eccF[a];
		}
		a = eccB[eccF[a] ^ b];
		dest[major] = a;
		dest[major + majorCount] = a ^ b;
	}
}

static pthread_once_t eccedcOnce = PTHREAD_ONCE_INIT;

static void eccMake(uint8_t* sector, bool zeroAddress) {
	uint8_t address[4];
	memcpy(address, sector + 12, 4);
	if (zeroAddress) memset(sector + 12, 0, 4);
	eccBlock(sector + 0xC, 86, 24, 2, 86, sector + 0x81C);
	eccBlock(sector + 0xC, 52, 43, 86, 88, sector + 0x8C8);
	memcpy(sector + 12, address, 4);
}

// The EDC and ECC of a Mode 1 sector whose sync, header and 2048 bytes are in place (ECMA-130, 14.3 to 14.6 and annex A).
static void mode1Parity(uint8_t* sector) {
	pthread_once(&eccedcOnce, eccedcInit);
	memset(sector + 0x814, 0, 8);
	edcBlock(sector, 0x810, sector + 0x810);
	eccMake(sector, false);
}

struct Reader {
	FILE* f;
	uint8_t buf[65536];
	size_t len, pos;
	int64_t at;  // the file offset of buf[pos]
};

static int readerByte(struct Reader* r) {
	if (r->pos == r->len) {
		r->len = fread(r->buf, 1, sizeof r->buf, r->f);
		r->pos = 0;
		if (!r->len) return -1;
	}
	r->at++;
	return r->buf[r->pos++];
}

static void readerSkip(struct Reader* r, int64_t n) {
	int64_t here = (int64_t) (r->len - r->pos);
	if (n <= here) {
		r->pos += (size_t) n;
	} else {
		fseek(r->f, r->at + n, SEEK_SET);
		r->len = r->pos = 0;
	}
	r->at += n;
}

static struct Ecm* ecmIndex(FILE* f) {
	pthread_once(&eccedcOnce, eccedcInit);
	struct Ecm* e = calloc(1, sizeof *e);
	struct Reader* r = malloc(sizeof *r);
	if (!e || !r) goto fail;
	e->f = f;
	fseek(f, 4, SEEK_SET);
	r->f = f;
	r->len = r->pos = 0;
	r->at = 4;
	int capacity = 0;
	for (;;) {
		int c = readerByte(r);
		if (c < 0) goto fail;
		uint8_t type = c & 3;
		uint64_t num = (c >> 2) & 0x1F;
		int bits = 5;
		while (c & 0x80) {
			if (bits > 26 || (c = readerByte(r)) < 0) goto fail;
			num |= (uint64_t) (c & 0x7F) << bits;
			bits += 7;
		}
		num &= 0xFFFFFFFF;
		if (num == 0xFFFFFFFF) break;
		if (++num >= 0x80000000) goto fail;
		if (e->count == capacity) {
			capacity = capacity ? capacity * 2 : 4096;
			struct EcmRecord* more = realloc(e->records, (size_t) capacity * sizeof *more);
			if (!more) goto fail;
			e->records = more;
		}
		e->records[e->count++] = (struct EcmRecord) { e->size, r->at, (uint32_t) num, type };
		readerSkip(r, (int64_t) num * ecmIn[type]);
		e->size += (int64_t) num * ecmOut[type];
	}
	// (then the EDC of all of it, 4 bytes)
	fseek(f, 0, SEEK_END);
	if (!e->count || ftell(f) < r->at + 4) goto fail;
	free(r);
	return e;
fail:
	free(r);
	if (e) free(e->records);
	free(e);
	return NULL;
}

// A whole sector of a record of sectors, with its sync, header, EDC and ECC.
static bool ecmSector(const struct Ecm* e, const struct EcmRecord* r, int64_t index, uint8_t* sector) {
	memset(sector, 0, 2352);
	memset(sector + 1, 0xFF, 10);
	if (fseek(e->f, r->in + index * ecmIn[r->type], SEEK_SET)) return false;
	if (r->type == 1) {
		sector[0x0F] = 1;
		if (fread(sector + 0x0C, 1, 3, e->f) != 3 || fread(sector + 0x10, 1, 0x800, e->f) != 0x800) return false;
		mode1Parity(sector);
		return true;
	}
	sector[0x0F] = 2;
	if (fread(sector + 0x14, 1, ecmIn[r->type], e->f) != ecmIn[r->type]) return false;
	memcpy(sector + 0x10, sector + 0x14, 4);
	if (r->type == 2) {
		edcBlock(sector + 0x10, 0x808, sector + 0x818);
		eccMake(sector, true);
	} else {
		edcBlock(sector + 0x10, 0x91C, sector + 0x92C);
	}
	return true;
}

// n bytes of the image from offset.
static bool ecmRead(const struct Ecm* e, int64_t offset, uint8_t* buf, size_t n) {
	if (offset < 0 || offset + (int64_t) n > e->size) return false;
	while (n) {
		int lo = 0, hi = e->count - 1;
		while (lo < hi) {
			int mid = (lo + hi + 1) / 2;
			if (e->records[mid].out <= offset) lo = mid;
			else hi = mid - 1;
		}
		const struct EcmRecord* r = &e->records[lo];
		int64_t within = offset - r->out;
		size_t take;
		if (!r->type) {
			take = (size_t) (r->count - within) < n ? (size_t) (r->count - within) : n;
			if (fseek(e->f, r->in + within, SEEK_SET) || fread(buf, 1, take, e->f) != take) return false;
		} else {
			uint8_t sector[2352];
			int64_t skip = within % ecmOut[r->type];
			if (!ecmSector(e, r, within / ecmOut[r->type], sector)) return false;
			take = (size_t) (ecmOut[r->type] - skip) < n ? (size_t) (ecmOut[r->type] - skip) : n;
			memcpy(buf, sector + (r->type == 1 ? 0 : 0x10) + skip, take);
		}
		buf += take;
		offset += (int64_t) take;
		n -= take;
	}
	return true;
}

// An image file: name, or name.ecm when that's all there is; its size is the image's.
static FILE* openImage(struct Disc* d, const char* name, int64_t* size) {
	FILE* f = discFopen(name, "rb");
	if (!f) {
		char ecm[1040];
		snprintf(ecm, sizeof ecm, "%s.ecm", name);
		f = discFopen(ecm, "rb");
	}
	if (!f) return NULL;
	int i = d->fileCount++;
	d->files[i] = f;
	uint8_t head[4];
	if (fread(head, 1, 4, f) == 4 && !memcmp(head, "ECM", 4)) {
		d->ecm[i] = ecmIndex(f);
		if (!d->ecm[i]) return NULL;
		*size = d->ecm[i]->size;
	} else {
		fseek(f, 0, SEEK_END);
		*size = ftell(f);
	}
	return f;
}

// A WAVE file's samples: where its data chunk starts and how long it is. 16-bit stereo PCM at 44100 Hz only.
static bool wavData(FILE* file, int64_t* offset, int64_t* size) {
	uint8_t head[12], chunk[8], format[16];
	if (fseek(file, 0, SEEK_SET) || fread(head, 1, 12, file) != 12 || memcmp(head, "RIFF", 4) || memcmp(head + 8, "WAVE", 4)) {
		return false;
	}
	bool known = false;
	while (fread(chunk, 1, 8, file) == 8) {
		uint32_t length = (uint32_t) chunk[4] | chunk[5] << 8 | chunk[6] << 16 | (uint32_t) chunk[7] << 24;
		if (!memcmp(chunk, "fmt ", 4)) {
			if (length < 16 || fread(format, 1, 16, file) != 16) {
				return false;
			}
			known = format[0] == 1 && format[1] == 0 && format[2] == 2 && (format[4] | format[5] << 8 | format[6] << 16) == 44100 && format[14] == 16;
			fseek(file, (long) (length - 16 + (length & 1)), SEEK_CUR);
		} else if (!memcmp(chunk, "data", 4)) {
			*offset = ftell(file);
			*size = length;
			return known;
		} else {
			fseek(file, (long) (length + (length & 1)), SEEK_CUR);
		}
	}
	return false;
}

// A cue sheet read from f (closed here); its files are named from path.
static struct Disc* openCueFile(FILE* f, const char* path) {
	if (!f) return NULL;
	struct Disc* d = newDisc();
	struct { FILE* file; struct DiscAudio* audio; int64_t base, size; int32_t index0, index1; int pregap, postgap; } info[100];
	memset(info, 0, sizeof info);
	FILE* current = NULL;
	struct DiscAudio* currentAudio = NULL;
	int64_t currentSize = 0, currentBase = 0;
	int track = 0;
	char line[1024];
	while (fgets(line, sizeof line, f)) {
		char* p = line;
		char* key = nextToken(&p);
		if (!key) continue;
		for (char* k = key; *k; k++) *k = toupper((unsigned char) *k);
		if (!strcmp(key, "FILE")) {
			char* name = nextToken(&p);
			if (!name) continue;
			char* type = nextToken(&p);
			char full[1024];
			pathNextTo(full, sizeof full, path, name);
			current = openImage(d, full, &currentSize);
			if (!current) {
				fclose(f);
				discClose(d);
				return NULL;
			}
			// A compressed audio file, whatever the sheet calls it (often WAVE), is decoded as it's read; a
			// WAVE file's samples are its data chunk.
			uint64_t bytes = 0;
			currentAudio = discAudioOpen(full, &bytes);
			currentBase = 0;
			if (currentAudio) {
				d->audio[d->fileCount - 1] = currentAudio;
				currentSize = (int64_t) bytes;
			} else if (type && !strcasecmp(type, "WAVE") && !wavData(current, &currentBase, &currentSize)) {
				fclose(f);
				discClose(d);
				return NULL;
			}
		} else if (!strcmp(key, "TRACK")) {
			char* number = nextToken(&p);
			char* type = nextToken(&p);
			if (!number || !type) continue;
			track = atoi(number);
			if (track < 1 || track > 99) continue;
			struct Track* t = &d->tracks[track];
			for (int k = 0; k < 100; k++) t->index[k] = -1;
			if (!d->first) d->first = track;
			d->last = track;
			info[track].file = current;
			info[track].audio = currentAudio;
			info[track].base = currentBase;
			info[track].size = currentSize;
			info[track].index0 = -1;
			info[track].index1 = -1;
			if (!strcmp(type, "AUDIO")) {
				t->format = FORMAT_AUDIO;
				t->sectorSize = 2352;
				t->control = 0;
			} else if (!strcmp(type, "MODE1/2048")) {
				t->format = FORMAT_MODE1;
				t->sectorSize = 2048;
				t->control = SUBQ_CTRLF_DATA;
			} else if (!strncmp(type, "MODE1", 5)) {
				t->format = FORMAT_MODE1_RAW;
				t->sectorSize = 2352;
				t->control = SUBQ_CTRLF_DATA;
			} else {
				t->format = FORMAT_MODE2_RAW;
				t->sectorSize = 2352;
				t->control = SUBQ_CTRLF_DATA;
			}
		} else if (!strcmp(key, "INDEX") && track) {
			char* number = nextToken(&p);
			char* at = nextToken(&p);
			if (!number || !at) continue;
			int n = atoi(number);
			if (n == 0) info[track].index0 = msf(at);
			if (n == 1) info[track].index1 = msf(at);
			if (n >= 0 && n < 100) d->tracks[track].index[n] = msf(at);
		} else if (!strcmp(key, "PREGAP") && track) {
			char* at = nextToken(&p);
			if (at) info[track].pregap = msf(at);
		} else if (!strcmp(key, "POSTGAP") && track) {
			char* at = nextToken(&p);
			if (at) info[track].postgap = msf(at);
		} else if (!strcmp(key, "REM") && track) {
			// MD+ and MSU-MD's loop points (arqGEN's MegaSD)
			char* what = nextToken(&p);
			if (what && !strcasecmp(what, "LOOP")) {
				char* at = nextToken(&p);
				if (at) d->tracks[track].loop = atoi(at);
			} else if (what && !strcasecmp(what, "NOLOOP")) {
				d->tracks[track].noLoop = true;
			}
		} else if (!strcmp(key, "FLAGS") && track) {
			char* flag;
			while ((flag = nextToken(&p))) {
				if (!strcmp(flag, "DCP")) d->tracks[track].control |= SUBQ_CTRLF_DCP;
				if (!strcmp(flag, "PRE")) d->tracks[track].control |= SUBQ_CTRLF_PRE;
				if (!strcmp(flag, "4CH")) d->tracks[track].control |= SUBQ_CTRLF_4CH;
			}
		}
	}
	fclose(f);
	if (!d->last) {
		discClose(d);
		return NULL;
	}
	int32_t lba = 0;
	const struct Track* prev = NULL;
	for (int i = d->first; i <= d->last; i++) {
		struct Track* t = &d->tracks[i];
		if (!t->sectorSize) {
			t->absent = true;
			continue;
		}
		t->file = info[i].file;
		t->audio = info[i].audio;
		if (info[i].index1 < 0) info[i].index1 = info[i].index0 < 0 ? 0 : info[i].index0;
		t->pregap = info[i].pregap + (i == d->first ? 150 : 0);
		t->pregapDv = info[i].index0 >= 0 ? info[i].index1 - info[i].index0 : 0;
		t->postgap = info[i].postgap;
		t->fileOffset = info[i].base + (int64_t) info[i].index1 * t->sectorSize;
		int32_t end;
		int next = i + 1;
		while (next <= d->last && !d->tracks[next].sectorSize) next++;
		if (next <= d->last && info[next].file == info[i].file) {
			end = info[next].index0 >= 0 ? info[next].index0 : info[next].index1;
		} else {
			end = (int32_t) (info[i].size / t->sectorSize);
		}
		t->sectors = end - info[i].index1;
		if (next <= d->last && info[next].file != info[i].file) {
			int32_t first = info[next].index0 >= 0 ? info[next].index0 : info[next].index1 >= 0 ? info[next].index1 : 0;
			if (first > 0) {
				t->runOn = first;
				t->runOnFile = info[next].file;
				t->runOnAudio = info[next].audio;
				t->runOnBase = info[next].base;
				t->sectors += first;
			}
		}
		if (prev) {
			lba += prev->sectors + prev->postgap + t->pregap + t->pregapDv;
		}
		t->lba = lba;
		prev = t;
		t->index[1] = info[i].index1;
		if (t->index[0] >= 0) t->index[0] = -1;
	}
	d->total = d->tracks[d->last].lba + d->tracks[d->last].sectors + d->tracks[d->last].postgap;
	finishIndexes(d);
	makeToc(d);
	return d;
}

static struct Disc* openCue(const char* path) {
	return openCueFile(discFopen(path, "r"), path);
}

// A sheet made here (freed here), its files named from path.
static struct Disc* openCueText(char* text, const char* path) {
	if (!text) return NULL;
	FILE* f = fmemopen(text, strlen(text), "r");
	struct Disc* d = openCueFile(f, path);
	free(text);
	return d;
}

// A file's name without its folder, or without its archive ("Game.zip#Game.iso" is "Game.iso")
static const char* fileName(const char* path) {
	const char* slash = strrchr(path, '/');
	const char* hash = strrchr(path, '#');
	const char* from = hash && (!slash || hash > slash) ? hash : slash;
	return from ? from + 1 : path;
}

// An .iso: one track of 2048-byte sectors.
static struct Disc* openIso(const char* path) {
	char* text = malloc(strlen(path) + 64);
	if (!text) return NULL;
	sprintf(text, "FILE \"%s\" BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:00\n", fileName(path));
	return openCueText(text, path);
}

static bool textLine(const char** at, char* line, size_t size) {
	const char* s = *at;
	if (!*s) return false;
	size_t n = strcspn(s, "\n");
	snprintf(line, size, "%.*s", (int) n, s);
	*at = s + n + (s[n] == '\n');
	return true;
}

// A .ccd without the .sub openCcd needs, as the sheet it amounts to: its .img, each track's mode and its
// indexes 0 and 1, with the subchannel made as for a .cue.
static struct Disc* openCcdSheet(const char* path) {
	size_t size = 0;
	FILE* f = discFopen(path, "rb");
	if (!f) return NULL;
	fseek(f, 0, SEEK_END);
	long n0 = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* text = n0 >= 0 && n0 < (16 << 20) ? malloc((size_t) n0 + 1) : NULL;
	if (text && fread(text, 1, (size_t) n0, f) == (size_t) n0) {
		text[n0] = 0;
		size = (size_t) n0;
	} else {
		free(text);
		text = NULL;
	}
	fclose(f);
	if (!text) return NULL;
	(void) size;
	char* out = malloc(100 * 96 + strlen(path) + 64);
	char img[1024];
	snprintf(img, sizeof img, "%s", fileName(path));
	char* dot = strrchr(img, '.');
	if (dot) memcpy(dot, ".img", 5);
	int n = sprintf(out, "FILE \"%s\" BINARY\n", img);
	int track = 0, mode = -1;
	long index0 = -1, index1 = -1;
	char line[1024];
	const char* at = text;
	for (;;) {
		const bool more = textLine(&at, line, sizeof line);
		int v;
		long l;
		if (!more || sscanf(line, " [TRACK %d]", &v) == 1 || sscanf(line, " [Track %d]", &v) == 1) {
			if (track >= 1 && track <= 99 && index1 >= 0) {
				n += sprintf(out + n, "TRACK %02d %s\n", track, mode == 0 ? "AUDIO" : mode == 1 ? "MODE1/2352" : "MODE2/2352");
				if (index0 >= 0 && index0 < index1) n += sprintf(out + n, "INDEX 00 %02ld:%02ld:%02ld\n", index0 / 4500, index0 / 75 % 60, index0 % 75);
				n += sprintf(out + n, "INDEX 01 %02ld:%02ld:%02ld\n", index1 / 4500, index1 / 75 % 60, index1 % 75);
			}
			if (!more) break;
			track = v;
			mode = -1;
			index0 = index1 = -1;
		} else if (sscanf(line, " MODE=%d", &v) == 1 || sscanf(line, " Mode=%d", &v) == 1) {
			mode = v;
		} else if (sscanf(line, " INDEX 0=%ld", &l) == 1 || sscanf(line, " Index 0=%ld", &l) == 1) {
			index0 = l;
		} else if (sscanf(line, " INDEX 1=%ld", &l) == 1 || sscanf(line, " Index 1=%ld", &l) == 1) {
			index1 = l;
		}
	}
	free(text);
	return openCueText(out, path);
}

// .m3u

static bool m3uEntry(const char* path, int index, char* out, size_t size) {
	FILE* f = discFopen(path, "r");
	if (!f) return false;
	char line[1024];
	int n = 0;
	bool found = false;
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!line[0] || line[0] == '#') continue;
		if (n++ == index) {
			pathNextTo(out, size, path, line);
			found = true;
			break;
		}
	}
	fclose(f);
	return found;
}

static bool hasExtension(const char* path, const char* ext) {
	size_t n = strlen(path), e = strlen(ext);
	return n > e && !strcasecmp(path + n - e, ext);
}

// A folder named like a list file holds that list file and its discs.
static const char* folderList(const char* path, char* out, size_t size) {
	struct stat st;
	if (stat(path, &st) || !S_ISDIR(st.st_mode)) return path;
	const char* slash = strrchr(path, '/');
	snprintf(out, size, "%s/%s", path, slash ? slash + 1 : path);
	return out;
}

static int pbpCount(const char* path);

int discCount(const char* path) {
	char inner[1024];
	path = folderList(path, inner, sizeof inner);
	// (a .7z unpacked just to count its discs would be unpacked twice: it's taken as one)
	if (archiveIs(path) && !hasExtension(path, ".7z")) {
		char error[256];
		struct Archive* archive = archiveOpen(path, ARCHIVE_IN_PLACE, NULL, error, sizeof error);
		int count = archive ? discCount(archiveImage(archive)) : 0;
		archiveClose(archive);
		return count;
	}
	if (hasExtension(path, ".pbp")) return pbpCount(path);
	if (!hasExtension(path, ".m3u")) return 1;
	int n = 0;
	char entry[1024];
	while (m3uEntry(path, n, entry, sizeof entry)) n++;
	return n;
}

// path with its extension (if any) replaced.
static void sibling(const char* path, const char* ext, char* out, size_t size) {
	const char* dot = strrchr(path, '.');
	const char* slash = strrchr(path, '/');
	size_t n = dot && (!slash || dot > slash) ? (size_t) (dot - path) : strlen(path);
	snprintf(out, size, "%.*s%s", (int) n, path, ext);
}

static uint8_t* readAll(const char* path, size_t* size) {
	FILE* f = discFopen(path, "rb");
	if (!f) return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t* data = n > 0 ? malloc((size_t) n) : NULL;
	if (data && fread(data, 1, (size_t) n, f) != (size_t) n) {
		free(data);
		data = NULL;
	}
	fclose(f);
	*size = (size_t) n;
	return data;
}

static int bySector(const void* a, const void* b) {
	int32_t x = ((const struct SubQ*) a)->lba, y = ((const struct SubQ*) b)->lba;
	return (x > y) - (x < y);
}

static int byOffset(const void* a, const void* b) {
	uint64_t x = ((const struct Patch*) a)->offset, y = ((const struct Patch*) b)->offset;
	return (x > y) - (x < y);
}

// name.sbi: "SBI", then for each sector its MSF (BCD) and type 1 with Q's first 10 bytes; the
// checksum made bad, as on the disc (Mednafen's LoadSBI).
static void loadSbi(struct Disc* d, const char* path) {
	char name[1024];
	sibling(path, ".sbi", name, sizeof name);
	size_t size;
	uint8_t* sbi = readAll(name, &size);
	if (!sbi) return;
	if (size >= 4 && !memcmp(sbi, "SBI", 4)) {
		d->subq = malloc((size - 4) / 14 * sizeof *d->subq + 1);
		for (size_t at = 4; d->subq && at + 14 <= size && sbi[at + 3] == 1; at += 14) {
			struct SubQ* r = &d->subq[d->subqCount++];
			r->lba = (BCD_to_U8(sbi[at]) * 60 + BCD_to_U8(sbi[at + 1])) * 75 + BCD_to_U8(sbi[at + 2]) - 150;
			memcpy(r->q, sbi + at + 4, 10);
			subq_generate_checksum(r->q);
			r->q[10] ^= 0xFF;
			r->q[11] ^= 0xFF;
		}
		if (d->subqCount) qsort(d->subq, (size_t) d->subqCount, sizeof *d->subq, bySector);
	}
	free(sbi);
}

// name.ppf, versions 1-3: records of an image offset, a length and the bytes (PPF3's undo bytes after
// them), up to a FILE_ID.DIZ if there's one.
static void loadPpf(struct Disc* d, const char* path) {
	char name[1024];
	sibling(path, ".ppf", name, sizeof name);
	size_t size;
	uint8_t* ppf = readAll(name, &size);
	if (!ppf) return;
	int version = size >= 60 && !memcmp(ppf, "PPF", 3) ? ppf[3] - '0' : 0;
	size_t at = version == 1 ? 56 : version == 2 ? 1084 : version == 3 ? (ppf[57] ? 1084 : 60) : size;
	bool undo = version == 3 && ppf[58];
	size_t end = size;
	for (size_t i = at; i + 18 <= size; i++) {
		if (!memcmp(ppf + i, "@BEGIN_FILE_ID.DIZ", 18)) {
			end = i;
			break;
		}
	}
	int offsetBytes = version == 3 ? 8 : 4;
	size_t capacity = 0;
	while (at + (size_t) offsetBytes + 1 <= end) {
		uint64_t offset = 0;
		for (int k = 0; k < offsetBytes; k++) offset |= (uint64_t) ppf[at + k] << (8 * k);
		uint32_t length = ppf[at + offsetBytes];
		at += (size_t) offsetBytes + 1;
		if (at + length > end) break;
		if (d->patchCount == (int) capacity) {
			capacity = capacity ? capacity * 2 : 256;
			struct Patch* more = realloc(d->patches, capacity * sizeof *more);
			if (!more) break;
			d->patches = more;
		}
		d->patches[d->patchCount++] = (struct Patch) { offset, length, ppf + at };
		at += length * (undo ? 2 : 1);
	}
	if (d->patchCount) {
		qsort(d->patches, (size_t) d->patchCount, sizeof *d->patches, byOffset);
		d->ppf = ppf;
	} else {
		free(ppf);
	}
}

// .ccd (CloneCD): an .img of raw sectors from LBA 0, a .sub of their subchannel (deinterleaved, 96
// bytes a sector) and the TOC from the .ccd's entries; one session, unscrambled (Mednafen's CDAccess_CCD).
static struct Disc* openCcd(const char* path) {
	FILE* f = discFopen(path, "r");
	if (!f) return NULL;
	struct { bool seen; int session, point, control, pmin, psec, plba; } entries[128];
	memset(entries, 0, sizeof entries);
	int sessions = 1, scrambled = 0, entry = -1;
	char line[512], section[64] = "";
	while (fgets(line, sizeof line, f)) {
		char* p = line;
		while (isspace((unsigned char) *p)) p++;
		char* end = p + strlen(p);
		while (end > p && isspace((unsigned char) end[-1])) *--end = 0;
		if (!*p) continue;
		if (*p == '[') {
			snprintf(section, sizeof section, "%s", p + 1);
			section[strcspn(section, "]")] = 0;
			for (char* c = section; *c; c++) *c = toupper((unsigned char) *c);
			entry = !strncmp(section, "ENTRY ", 6) ? atoi(section + 6) : -1;
			if (entry >= 128) entry = -1;
			continue;
		}
		char* eq = strchr(p, '=');
		if (!eq) continue;
		*eq = 0;
		char key[64];
		snprintf(key, sizeof key, "%.63s", p);
		for (char* c = key + strlen(key); c > key && isspace((unsigned char) c[-1]);) *--c = 0;
		for (char* c = key; *c; c++) *c = toupper((unsigned char) *c);
		char* value = eq + 1;
		while (isspace((unsigned char) *value)) value++;
		int v = (int) strtol(value, NULL, 0);
		if (!strcmp(section, "DISC")) {
			if (!strcmp(key, "SESSIONS")) sessions = v;
			if (!strcmp(key, "DATATRACKSSCRAMBLED")) scrambled = v;
		} else if (entry >= 0) {
			entries[entry].seen = true;
			if (!strcmp(key, "SESSION")) entries[entry].session = v;
			if (!strcmp(key, "POINT")) entries[entry].point = v;
			if (!strcmp(key, "CONTROL")) entries[entry].control = v;
			if (!strcmp(key, "PMIN")) entries[entry].pmin = v;
			if (!strcmp(key, "PSEC")) entries[entry].psec = v;
			if (!strcmp(key, "PLBA")) entries[entry].plba = v;
		}
	}
	fclose(f);
	if (sessions != 1 || scrambled) return NULL;
	struct Disc* d = newDisc();
	int32_t trackLba[101];
	bool have[101] = { false };
	int discType = DISC_TYPE_CD_XA;
	for (int i = 0; i < 128; i++) {
		if (!entries[i].seen) continue;
		int point = entries[i].point;
		if (entries[i].session != 1) {
			discClose(d);
			return NULL;
		}
		if (point >= 1 && point <= 99) {
			d->tracks[point].control = (uint8_t) entries[i].control;
			trackLba[point] = entries[i].plba;
			have[point] = true;
		} else if (point == 0xA0) {
			d->first = entries[i].pmin;
			discType = entries[i].psec;
		} else if (point == 0xA1) {
			d->last = entries[i].pmin;
		} else if (point == 0xA2) {
			trackLba[100] = entries[i].plba;
			have[100] = true;
		}
	}
	char name[1024];
	sibling(path, ".img", name, sizeof name);
	FILE* img = discFopen(name, "rb");
	if (!img) {
		sibling(path, ".IMG", name, sizeof name);
		img = discFopen(name, "rb");
	}
	if (img) d->files[d->fileCount++] = img;
	int64_t imgSize = 0;
	if (img) {
		fseek(img, 0, SEEK_END);
		imgSize = ftell(img);
	}
	size_t subSize = 0;
	sibling(path, ".sub", name, sizeof name);
	d->sub = readAll(name, &subSize);
	if (!d->sub) {
		sibling(path, ".SUB", name, sizeof name);
		d->sub = readAll(name, &subSize);
	}
	d->subSectors = (int32_t) (imgSize / 2352);
	bool ok = img && imgSize > 0 && imgSize % 2352 == 0 && d->sub && subSize == (size_t) d->subSectors * 96 && have[100] &&
	          d->first >= 1 && d->first <= d->last && d->last <= 99;
	for (int x = d->first; ok && x <= d->last; x++) ok = have[x];
	if (!ok) {
		discClose(d);
		return NULL;
	}
	for (int x = d->first; x <= d->last; x++) {
		struct Track* t = &d->tracks[x];
		int32_t next = x < d->last ? trackLba[x + 1] : trackLba[100];
		t->format = (t->control & SUBQ_CTRLF_DATA) ? FORMAT_MODE2_RAW : FORMAT_AUDIO;
		t->lba = trackLba[x];
		t->pregap = x == d->first ? t->lba + 150 : 0;
		t->sectors = next - t->lba;
		t->file = img;
		t->fileOffset = (int64_t) t->lba * 2352;
		t->subMode = SUB_RW;
		for (int k = 0; k < 100; k++) t->index[k] = -1;
		t->index[1] = 0;
	}
	d->total = trackLba[100];
	finishIndexes(d);
	makeToc(d);
	d->toc.disc_type = (uint8_t) discType;
	return d;
}

// .pbp (a PSP eboot, unencrypted): DATA.PSAR is a PSISOIMG0000 disc, or PSTITLEIMG000000 with the
// offsets of up to 5 of them at +0x200. A disc has its TOC at +0x800 (10-byte entries: type, 0,
// point, the track's image position, 0, that plus 2 seconds), its table of blocks at +0x4000 (32
// bytes each: offset from +0x100000, size; a size of 0 ends it) and blocks of 16 raw sectors, raw
// deflate unless 16 * 2352 bytes. After Beetle PSX's CDAccess_PBP and PSXPackager's TOC: tracks start
// at their absolute address less the lead-in, audio ones with 2 seconds of pregap before.
static uint32_t le32(const uint8_t* b) {
	return (uint32_t) b[0] | (uint32_t) b[1] << 8 | (uint32_t) b[2] << 16 | (uint32_t) b[3] << 24;
}

static bool pbpDiscs(FILE* f, int64_t* psar, int64_t offsets[5], int* count) {
	uint8_t head[0x28];
	char sig[16];
	fseek(f, 0, SEEK_SET);
	if (fread(head, 1, sizeof head, f) != sizeof head || memcmp(head, "\0PBP", 4)) return false;
	*psar = le32(head + 8 + 7 * 4);
	fseek(f, *psar, SEEK_SET);
	if (fread(sig, 1, 16, f) != 16) return false;
	*count = 0;
	if (!memcmp(sig, "PSISOIMG0000", 12)) {
		offsets[(*count)++] = *psar;
		return true;
	}
	if (memcmp(sig, "PSTITLEIMG00", 12)) return false;
	uint8_t map[20];
	fseek(f, *psar + 0x200, SEEK_SET);
	if (fread(map, 1, sizeof map, f) != sizeof map || !memcmp(map, "\0PGD", 4)) return false;
	for (int i = 0; i < 5 && le32(map + i * 4); i++) offsets[(*count)++] = *psar + le32(map + i * 4);
	return *count > 0;
}

static bool readFile(struct Disc* d, FILE* f, int64_t offset, uint8_t* buf, size_t n);

static bool pbpSector(struct Disc* d, int32_t lba, uint8_t* buf) {
	int32_t block = lba >> 4;
	if (lba < 0 || block >= d->pbpBlocks) return false;
	if (block != d->pbpBlock) {
		uint32_t size = d->pbpSize[block];
		d->pbpBlock = -1;
		if (size > sizeof d->pbpIn) return false;
		uint8_t* in = size == sizeof d->pbpRaw ? d->pbpRaw : d->pbpIn;
		if (!readFile(d, d->pbp, d->pbpOffset[block], in, size)) return false;
		if (in == d->pbpIn && tinfl_decompress_mem_to_mem(d->pbpRaw, sizeof d->pbpRaw, d->pbpIn, size, 0) != sizeof d->pbpRaw) return false;
		d->pbpBlock = block;
	}
	memcpy(buf, d->pbpRaw + (lba & 15) * 2352, 2352);
	return true;
}

static int pbpCount(const char* path) {
	FILE* f = discFopen(path, "rb");
	if (!f) return 0;
	int64_t psar, offsets[5];
	int count = 0;
	if (!pbpDiscs(f, &psar, offsets, &count)) count = 0;
	fclose(f);
	return count;
}

static struct Disc* openPbp(const char* path, int index) {
	FILE* f = discFopen(path, "rb");
	if (!f) return NULL;
	struct Disc* d = newDisc();
	d->pbp = f;
	d->files[d->fileCount++] = f;
	d->pbpBlock = -1;
	int64_t psar, offsets[5];
	int count;
	static uint8_t head[0x4000 + 22500 * 32];
	if (!pbpDiscs(f, &psar, offsets, &count) || index >= count) goto fail;
	int64_t base = offsets[index];
	fseek(f, base, SEEK_SET);
	size_t got = fread(head, 1, sizeof head, f);
	if (got < 0x4000 + 32 || memcmp(head, "PSISOIMG0000", 12) || !memcmp(head + 0x400, "\0PGD", 4)) goto fail;
	// The TOC: A0, A1 (the last track), A2 (the image's length), then the tracks
	const uint8_t* toc = head + 0x800;
	int tracks = BCD_to_U8(toc[10 + 7]);
	if (tracks < 1 || tracks > 99) goto fail;
	d->first = 1;
	d->last = tracks;
	int32_t length = (BCD_to_U8(toc[20 + 7]) * 60 + BCD_to_U8(toc[20 + 8])) * 75 + BCD_to_U8(toc[20 + 9]);
	for (int i = 0; i < tracks; i++) {
		const uint8_t* e = toc + 30 + i * 10;
		int number = BCD_to_U8(e[2]);
		if (number != i + 1) goto fail;
		struct Track* t = &d->tracks[number];
		bool audio = e[0] == 0x01;
		t->format = audio ? FORMAT_AUDIO : FORMAT_MODE2_RAW;
		t->control = audio ? 0 : SUBQ_CTRLF_DATA;
		t->lba = (BCD_to_U8(e[7]) * 60 + BCD_to_U8(e[8])) * 75 + BCD_to_U8(e[9]) - 150;
		if (t->lba < 0 || (i && t->lba <= d->tracks[number - 1].lba)) goto fail;
		for (int k = 0; k < 100; k++) t->index[k] = -1;
		t->index[1] = 0;
	}
	for (int x = 1; x <= tracks; x++) {
		struct Track* t = &d->tracks[x];
		int32_t next = x < tracks ? d->tracks[x + 1].lba : length;
		t->sectors = next - t->lba;
		if (t->sectors <= 0) goto fail;
		if (x == 1) {
			t->pregap = t->lba + 150;
		} else if (t->format == FORMAT_AUDIO && d->tracks[x - 1].sectors > 150) {
			// (its 2 seconds of pregap come off the track before)
			t->pregapDv = 150;
			d->tracks[x - 1].sectors -= 150;
		}
	}
	d->total = length;
	// The blocks
	d->pbpOffset = malloc(22500 * sizeof *d->pbpOffset);
	d->pbpSize = malloc(22500 * sizeof *d->pbpSize);
	if (!d->pbpOffset || !d->pbpSize) goto fail;
	for (int i = 0; i < 22500 && 0x4000 + (size_t) i * 32 + 32 <= got; i++) {
		const uint8_t* e = head + 0x4000 + i * 32;
		uint32_t size = (uint32_t) e[4] | (uint32_t) e[5] << 8;
		if (!size) break;
		d->pbpOffset[i] = base + 0x100000 + le32(e);
		d->pbpSize[i] = size;
		d->pbpBlocks = i + 1;
	}
	if (!d->pbpBlocks) goto fail;
	finishIndexes(d);
	makeToc(d);
	d->toc.disc_type = DISC_TYPE_CD_XA;
	return d;
fail:
	discClose(d);
	return NULL;
}

// .mds (Alcohol 120%, version 1) and its .mdf, after libmirage's MDS parser (GPL-2.0-or-later): a
// header, session blocks of 24 bytes, track blocks of 80 (mode, subchannel, adr/ctl, tno, point,
// MSF, 0, PMSF, extra block offset, sector size, ..., start sector, start offset, file count, footer
// offset), extra blocks of pregap and length, and footers naming the .mdf ("*.mdf": the .mds's name).
// A track's pregap is read from the .mdf when the file holds it before the track (as Aaru reads
// them), and made up when it doesn't (as libmirage does).
static uint16_t le16(const uint8_t* b) {
	return (uint16_t) (b[0] | b[1] << 8);
}

static struct Disc* openMds(const char* path) {
	size_t size;
	uint8_t* mds = readAll(path, &size);
	struct Disc* d = newDisc();
	if (!mds || size < 0x58 || memcmp(mds, "MEDIA DESCRIPTOR\x01", 17) || le16(mds + 0x12) > 2 || le16(mds + 0x14) != 1) goto fail;
	uint32_t session = le32(mds + 0x50);
	if (session > size || size - session < 24) goto fail;
	const uint8_t* sb = mds + session;
	int blocks = sb[10];
	uint32_t tracksAt = le32(sb + 20);
	d->first = le16(sb + 12);
	d->last = le16(sb + 14);
	if (d->first < 1 || d->first > d->last || d->last > 99 || tracksAt > size || (size - tracksAt) / 80 < (size_t) blocks) goto fail;
	int64_t offset[100], length[100];
	uint32_t pregap[100];
	bool have[100] = { false };
	int discType = -1;
	char name[1024] = "";
	for (int i = 0; i < blocks; i++) {
		const uint8_t* b = mds + tracksAt + i * 80;
		int point = b[4];
		if (point == 0xA0) discType = b[10];
		if (point < d->first || point > d->last) continue;
		uint32_t extra = le32(b + 12), footer = le32(b + 52);
		int mode = b[0] & 7, sub = b[1], sectorSize = le16(b + 16);
		if (have[point] || mode == 6 || !(sub == 0 ? sectorSize == 2352 : sub == 8 && sectorSize == 2448) || le32(b + 48) != 1 ||
		    !extra || extra > size - 8 || !footer || footer > size - 16)
			goto fail;
		struct Track* t = &d->tracks[point];
		t->format = mode == 1 ? FORMAT_AUDIO : mode == 2 ? FORMAT_MODE1_RAW : FORMAT_MODE2_RAW;
		t->control = b[2] & 0x0F;
		t->lba = (int32_t) le32(b + 36);
		t->sectorSize = sectorSize;
		t->subMode = sub ? SUB_RW_RAW : SUB_NONE;
		for (int k = 0; k < 100; k++) t->index[k] = -1;
		t->index[1] = 0;
		offset[point] = (int64_t) (le32(b + 40) | (uint64_t) le32(b + 44) << 32);
		pregap[point] = le32(mds + extra);
		length[point] = le32(mds + extra + 4);
		have[point] = true;
		// The file's name, from the first track's footer (8-bit, or UTF-16 as UTF-8)
		uint32_t at = le32(mds + footer);
		if (name[0] || at >= size) continue;
		size_t n = 0;
		if (le32(mds + footer + 4)) {
			for (; at + 1 < size && le16(mds + at) && n + 4 < sizeof name; at += 2) {
				uint32_t c = le16(mds + at);
				if (c >= 0xD800 && c < 0xDC00 && at + 3 < size && le16(mds + at + 2) >= 0xDC00 && le16(mds + at + 2) < 0xE000) {
					c = 0x10000 + ((c - 0xD800) << 10) + (le16(mds + at + 2) - 0xDC00);
					at += 2;
				}
				if (c < 0x80) {
					name[n++] = (char) c;
				} else if (c < 0x800) {
					name[n++] = (char) (0xC0 | c >> 6);
					name[n++] = (char) (0x80 | (c & 0x3F));
				} else if (c < 0x10000) {
					name[n++] = (char) (0xE0 | c >> 12);
					name[n++] = (char) (0x80 | ((c >> 6) & 0x3F));
					name[n++] = (char) (0x80 | (c & 0x3F));
				} else {
					name[n++] = (char) (0xF0 | c >> 18);
					name[n++] = (char) (0x80 | ((c >> 12) & 0x3F));
					name[n++] = (char) (0x80 | ((c >> 6) & 0x3F));
					name[n++] = (char) (0x80 | (c & 0x3F));
				}
			}
		} else {
			for (; at < size && mds[at] && n + 1 < sizeof name; at++) name[n++] = (char) mds[at];
		}
		name[n] = 0;
	}
	for (int x = d->first; x <= d->last; x++) {
		if (!have[x]) goto fail;
	}
	if (!name[0]) goto fail;
	char full[1024];
	int64_t fileSize;
	FILE* f;
	if (name[0] == '*' && name[1] == '.') {
		sibling(path, name + 1, full, sizeof full);
		f = openImage(d, full, &fileSize);
		if (!f) {
			for (char* c = name + 2; *c; c++) *c = (char) toupper((unsigned char) *c);
			sibling(path, name + 1, full, sizeof full);
			f = openImage(d, full, &fileSize);
		}
	} else {
		pathNextTo(full, sizeof full, path, name);
		f = openImage(d, full, &fileSize);
	}
	if (!f) goto fail;
	for (int x = d->first; x <= d->last; x++) {
		struct Track* t = &d->tracks[x];
		t->file = f;
		t->fileOffset = offset[x];
		if (x == d->first) {
			t->pregap = t->lba + 150;
		} else {
			struct Track* prev = &d->tracks[x - 1];
			prev->sectors = t->lba - (int32_t) pregap[x] - prev->lba;
			if (pregap[x] > 150 * 75 || prev->sectors < 1) goto fail;
			if (offset[x] - (int64_t) pregap[x] * t->sectorSize == offset[x - 1] + (int64_t) prev->sectors * prev->sectorSize) {
				t->pregapDv = (int32_t) pregap[x];
			} else {
				t->pregap = (int32_t) pregap[x];
			}
		}
	}
	d->tracks[d->last].sectors = (int32_t) length[d->last];
	if (d->tracks[d->last].sectors < 1) goto fail;
	d->total = d->tracks[d->last].lba + d->tracks[d->last].sectors;
	free(mds);
	finishIndexes(d);
	makeToc(d);
	if (discType >= 0) d->toc.disc_type = (uint8_t) discType;
	return d;
fail:
	free(mds);
	discClose(d);
	return NULL;
}

// A .ecm by itself: one data track.
static struct Disc* openEcm(const char* path) {
	struct Disc* d = newDisc();
	int64_t size;
	uint8_t head[16];
	FILE* f = openImage(d, path, &size);
	if (!f || !d->ecm[0] || size < 2352 || size % 2352 || !readFile(d, f, 0, head, 16)) {
		discClose(d);
		return NULL;
	}
	d->first = d->last = 1;
	struct Track* t = &d->tracks[1];
	t->format = head[15] == 1 ? FORMAT_MODE1_RAW : FORMAT_MODE2_RAW;
	t->control = SUBQ_CTRLF_DATA;
	t->sectorSize = 2352;
	t->pregap = 150;
	t->sectors = (int32_t) (size / 2352);
	t->file = f;
	for (int k = 0; k < 100; k++) t->index[k] = -1;
	t->index[1] = 0;
	d->total = t->sectors;
	finishIndexes(d);
	makeToc(d);
	return d;
}

// An image by its kind; a .ccd without its .sub read as the sheet it amounts to.
static struct Disc* openImageFile(const char* path, int index) {
	if (hasExtension(path, ".chd")) return openChd(path);
	if (hasExtension(path, ".cue")) return openCue(path);
	if (hasExtension(path, ".iso")) return openIso(path);
	if (hasExtension(path, ".ccd")) {
		struct Disc* d = openCcd(path);
		return d ? d : openCcdSheet(path);
	}
	if (hasExtension(path, ".pbp")) return openPbp(path, index);
	if (hasExtension(path, ".ecm")) return openEcm(path);
	if (hasExtension(path, ".mds")) return openMds(path);
	return NULL;
}

struct Disc* discOpenIndex(const char* path, int index) {
	char inner[1024];
	path = folderList(path, inner, sizeof inner);
	if (archiveIs(path)) {
		// Read in place where it can be (a core that offers the other ways uses archive.h itself)
		char error[256];
		struct Archive* archive = archiveOpen(path, ARCHIVE_IN_PLACE, NULL, error, sizeof error);
		struct Disc* d = archive ? discOpenIndex(archiveImage(archive), index) : NULL;
		if (d) d->archive = archive;
		else archiveClose(archive);
		return d;
	}
	if (hasExtension(path, ".m3u")) {
		char entry[1024];
		if (!m3uEntry(path, index, entry, sizeof entry)) return NULL;
		return discOpenIndex(entry, 0);
	}
	struct Disc* d = openImageFile(path, index);
	if (d && playStation) {
		// (game.bin.ecm's are game.sbi and game.ppf)
		char base[1024];
		snprintf(base, sizeof base, "%.*s", hasExtension(path, ".ecm") ? (int) strlen(path) - 4 : (int) strlen(path), path);
		loadSbi(d, base);
		loadPpf(d, base);
	}
	return d;
}

struct Disc* discOpen(const char* path) {
	return discOpenIndex(path, 0);
}

void discClose(struct Disc* d) {
	if (!d) return;
	if (d->threaded) {
		pthread_mutex_lock(&d->lock);
		d->quit = true;
		pthread_cond_broadcast(&d->changed);
		pthread_mutex_unlock(&d->lock);
		pthread_join(d->thread, NULL);
	}
	if (d->chd) {
		pthread_mutex_destroy(&d->lock);
		pthread_cond_destroy(&d->changed);
	}
	free(d->subq);
	free(d->patches);
	free(d->ppf);
	free(d->preloaded);
	free(d->sub);
	free(d->pbpOffset);
	free(d->pbpSize);
	for (int i = 0; i < d->fileCount; i++) {
		free(d->fileData[i]);
		if (d->audio[i]) discAudioClose(d->audio[i]);
		if (d->ecm[i]) free(d->ecm[i]->records);
		free(d->ecm[i]);
		fclose(d->files[i]);
	}
	archiveClose(d->archive);
	if (d->chd) chd_close(d->chd);
	if (d->chd) {
		for (int i = 0; i < HUNK_SLOTS; i++) free(d->slots[i]);
	} else {
		free(d->hunk);
	}
	free(d);
}

bool discPreload(struct Disc* d) {
	if (d->chd) {
		if (d->preloaded) return true;
		// (with the read-ahead thread idle, the chd is this thread's)
		if (d->threaded) {
			pthread_mutex_lock(&d->lock);
			while (d->busy) pthread_cond_wait(&d->changed, &d->lock);
			pthread_mutex_unlock(&d->lock);
		}
		uint8_t* all = malloc((size_t) d->hunks * d->hunkBytes);
		if (!all) return false;
		for (uint32_t h = 0; h < d->hunks; h++) {
			if (chd_read(d->chd, h, all + (size_t) h * d->hunkBytes) != CHDERR_NONE) memset(all + (size_t) h * d->hunkBytes, 0, d->hunkBytes);
		}
		d->preloaded = all;
		return true;
	}
	for (int i = 0; i < d->fileCount; i++) {
		if (d->fileData[i]) continue;
		FILE* f = d->files[i];
		fseek(f, 0, SEEK_END);
		long n = d->ecm[i] ? (long) d->ecm[i]->size : ftell(f);
		uint8_t* data = n > 0 ? malloc((size_t) n) : NULL;
		fseek(f, 0, SEEK_SET);
		if (!data || !(d->ecm[i] ? ecmRead(d->ecm[i], 0, data, (size_t) n) : fread(data, 1, (size_t) n, f) == (size_t) n)) {
			free(data);
			return false;
		}
		d->fileData[i] = data;
		d->fileSize[i] = (size_t) n;
	}
	return true;
}

void discToc(struct Disc* d, struct Toc* toc) {
	*toc = d->toc;
}

static const struct SubQ* findSubQ(const struct Disc* d, int32_t lba) {
	int lo = 0, hi = d->subqCount - 1;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		if (d->subq[mid].lba == lba) return &d->subq[mid];
		if (d->subq[mid].lba < lba) lo = mid + 1;
		else hi = mid - 1;
	}
	return NULL;
}

// Subchannel Q for the user data area (MakeSubPQ); the lead-in and lead-out are made separately.
static int makeSubPq(struct Disc* d, int32_t lba, uint8_t* pw) {
	uint8_t q[12];
	int track;
	for (track = d->first; track <= d->last; track++) {
		const struct Track* t = &d->tracks[track];
		if (lba >= t->lba - t->pregapDv - t->pregap && lba < t->lba + t->sectors + t->postgap) break;
	}
	if (track > d->last) track = d->last;
	const struct Track* t = &d->tracks[track];
	uint32_t relative = lba < t->lba ? (uint32_t) (t->lba - 1 - lba) : (uint32_t) (lba - t->lba);
	uint8_t control = t->control, pause = 0;
	if (lba < t->lba || lba >= t->lba + t->sectors) pause = 0x80;
	if (lba - t->lba < -150 && (t->control & SUBQ_CTRLF_DATA) && d->first < track && !(d->tracks[track - 1].control & SUBQ_CTRLF_DATA)) {
		control = d->tracks[track - 1].control;
	}
	memset(q, 0, sizeof q);
	q[0] = 1 | control << 4;
	q[1] = U8_to_BCD(track);
	int index = 0;
	for (int i = 0; i < 100; i++) {
		if (lba >= t->index[i]) index = i;
	}
	q[2] = U8_to_BCD(index);
	q[3] = U8_to_BCD(relative / 75 / 60);
	q[4] = U8_to_BCD((relative / 75) % 60);
	q[5] = U8_to_BCD(relative % 75);
	uint32_t aba = (uint32_t) (lba + 150);
	q[7] = U8_to_BCD(aba / 75 / 60);
	q[8] = U8_to_BCD((aba / 75) % 60);
	q[9] = U8_to_BCD(aba % 75);
	subq_generate_checksum(q);
	const struct SubQ* r = findSubQ(d, lba);
	if (r) memcpy(q, r->q, sizeof q);
	for (int i = 0; i < 96; i++) {
		pw[i] |= ((q[i >> 3] >> (7 - (i & 7))) & 1 ? 0x40 : 0) | pause;
	}
	return track;
}

static void makeLeadoutPq(struct Disc* d, int32_t lba, uint8_t* pw) {
	uint8_t q[12];
	uint32_t relative = (uint32_t) lba - d->toc.tracks[100].lba, aba = (uint32_t) (lba + 150);
	uint8_t control = d->toc.tracks[100].control | (d->tracks[d->last].control & 4);
	memset(q, 0, sizeof q);
	q[0] = 1 | control << 4;
	q[1] = 0xAA;
	q[2] = 0x01;
	q[3] = U8_to_BCD(relative / 75 / 60);
	q[4] = U8_to_BCD((relative / 75) % 60);
	q[5] = U8_to_BCD(relative % 75);
	q[7] = U8_to_BCD(aba / 75 / 60);
	q[8] = U8_to_BCD((aba / 75) % 60);
	q[9] = U8_to_BCD(aba % 75);
	subq_generate_checksum(q);
	for (int i = 0; i < 96; i++) {
		pw[i] = ((q[i >> 3] >> (7 - (i & 7))) & 1 ? 0x40 : 0) | 0x80;
	}
}

// Sync and header for a synthesized data sector (pregap, lead-out); ECC and EDC are left at zero.
static void synthHeader(uint8_t* buf, int32_t lba, int format) {
	memset(buf, 0, 2352);
	if (format == FORMAT_AUDIO) return;
	memset(buf + 1, 0xFF, 10);
	uint32_t aba = (uint32_t) (lba + 150);
	buf[12] = U8_to_BCD(aba / 75 / 60);
	buf[13] = U8_to_BCD((aba / 75) % 60);
	buf[14] = U8_to_BCD(aba % 75);
	if (format == FORMAT_MODE2_RAW) {
		buf[15] = 2;
		buf[16 + 2] = buf[16 + 6] = 0x20;
	} else {
		buf[15] = 1;
		mode1Parity(buf);
	}
}

// A PlayStation disc's data is Mode 2 Form 1. A Mode 1 sector (an image made from the disc's 2048-byte
// data) reads as that: the subheader of a data sector, then the data. EDC and ECC are left at zero.
static void asForm1(uint8_t* buf) {
	if (!playStation || buf[15] != 1) return;
	memmove(buf + 24, buf + 16, 2048);
	buf[15] = 2;
	memset(buf + 16, 0, 8);
	buf[16 + 2] = buf[16 + 6] = 0x08;
	memset(buf + 24 + 2048, 0, 2352 - 24 - 2048);
}

// A .bin file's bytes at offset, from memory when it's preloaded, from its .ecm records (false past its end).
static bool readFile(struct Disc* d, FILE* f, int64_t offset, uint8_t* buf, size_t n) {
	for (int i = 0; i < d->fileCount; i++) {
		if (d->files[i] != f) continue;
		if (d->fileData[i]) {
			if (offset < 0 || (size_t) offset + n > d->fileSize[i]) return false;
			memcpy(buf, d->fileData[i] + offset, n);
			return true;
		}
		if (d->ecm[i]) return ecmRead(d->ecm[i], offset, buf, n);
		break;
	}
	fseek(f, offset, SEEK_SET);
	return fread(buf, 1, n, f) == n;
}

// The sector's data; for an image that records its subchannel, that too, interleaved, at buf + 2352.
static bool pbpSector(struct Disc* d, int32_t lba, uint8_t* buf);

static void readData(struct Disc* d, const struct Track* t, int32_t lba, uint8_t* buf) {
	int64_t sector = lba - t->lba;
	if (d->pbp) {
		if (!pbpSector(d, lba, buf)) memset(buf, 0, 2352);
		if (t->format != FORMAT_AUDIO) asForm1(buf);
		return;
	}
	if (d->chd) {
		int64_t frame = t->fileOffset + sector;
		uint32_t perHunk = d->hunkBytes / 2448;
		const uint8_t* s;
		if (d->preloaded) {
			if (frame < 0 || frame / perHunk >= d->hunks) {
				memset(buf, 0, 2352);
				return;
			}
			s = d->preloaded + (size_t) (frame / perHunk) * d->hunkBytes + (frame % perHunk) * 2448;
		} else {
			if (!loadHunk(d, frame / perHunk)) {
				memset(buf, 0, 2352);
				return;
			}
			s = d->hunk + (frame % perHunk) * 2448;
		}
		if (t->format == FORMAT_AUDIO) {
			for (int i = 0; i < 2352; i += 2) {
				buf[i] = s[i + 1];
				buf[i + 1] = s[i];
			}
		} else if (t->format == FORMAT_MODE1) {
			synthHeader(buf, lba, FORMAT_MODE1_RAW);
			memcpy(buf + 16, s, 2048);
			mode1Parity(buf);
			asForm1(buf);
		} else {
			memcpy(buf, s, 2352);
			asForm1(buf);
		}
		if (t->subMode == SUB_RW_RAW) memcpy(buf + 2352, s + 2352, 96);
		else if (t->subMode == SUB_RW) subpwInterleave(s + 2352, buf + 2352);
		return;
	}
	if (t->runOn && sector >= t->sectors - t->runOn) {
		struct Track part = *t;
		part.file = t->runOnFile;
		part.audio = t->runOnAudio;
		part.fileOffset = t->runOnBase - (t->sectors - t->runOn) * (int64_t) t->sectorSize;
		part.runOn = 0;
		readData(d, &part, lba, buf);
		return;
	}
	if (t->audio) {
		discAudioRead(t->audio, (uint64_t) (t->fileOffset + sector * 2352), buf, 2352);
		return;
	}
	if (t->format == FORMAT_MODE1) {
		synthHeader(buf, lba, FORMAT_MODE1_RAW);
		if (!readFile(d, t->file, t->fileOffset + sector * 2048, buf + 16, 2048)) memset(buf + 16, 0, 2048);
		mode1Parity(buf);
		asForm1(buf);
		return;
	}
	size_t bytes = t->subMode == SUB_RW_RAW ? 2448 : 2352;
	if (!readFile(d, t->file, t->fileOffset + sector * (int64_t) bytes, buf, bytes)) memset(buf, 0, bytes);
	if (d->sub && lba >= 0 && lba < d->subSectors) subpwInterleave(d->sub + (size_t) lba * 96, buf + 2352);
	if (t->format != FORMAT_AUDIO) asForm1(buf);
}

// The image's bytes the PPF patches in sector lba (offsets are the image's, 2352 bytes a sector).
static void patch(const struct Disc* d, int32_t lba, uint8_t* buf) {
	uint64_t start = (uint64_t) lba * 2352, end = start + 2352;
	int lo = 0, hi = d->patchCount;
	while (lo < hi) {
		int mid = (lo + hi) / 2;
		if (d->patches[mid].offset + 255 < start) lo = mid + 1;
		else hi = mid;
	}
	for (int i = lo; i < d->patchCount && d->patches[i].offset < end; i++) {
		const struct Patch* p = &d->patches[i];
		for (uint32_t k = 0; k < p->length; k++) {
			if (p->offset + k >= start && p->offset + k < end) buf[p->offset + k - start] = p->data[k];
		}
	}
}

void discReadRaw(struct Disc* d, int32_t lba, uint8_t* buf) {
	if (lba >= d->total) {
		synthHeader(buf, lba, d->tracks[d->last].format);
		makeLeadoutPq(d, lba, buf + 2352);
		return;
	}
	memset(buf + 2352, 0, 96);
	int track = makeSubPq(d, lba, buf + 2352);
	const struct Track* t = &d->tracks[track];
	if (lba < t->lba - t->pregapDv || lba >= t->lba + t->sectors) {
		const struct Track* e = t;
		if (lba - t->lba < -150 && (t->control & SUBQ_CTRLF_DATA) && d->first < track && !(d->tracks[track - 1].control & SUBQ_CTRLF_DATA)) {
			e = &d->tracks[track - 1];
		}
		synthHeader(buf, lba, e->format);
		return;
	}
	readData(d, t, lba, buf);
	if (d->patchCount) patch(d, lba, buf);
}

void discReadPw(struct Disc* d, int32_t lba, uint8_t* pw) {
	if (lba >= d->total) {
		makeLeadoutPq(d, lba, pw);
		return;
	}
	memset(pw, 0, 96);
	int track = makeSubPq(d, lba, pw);
	// An image that records its subchannel gives it as recorded (Mednafen's CCD reader does too)
	if (d->tracks[track].subMode != SUB_NONE) {
		uint8_t raw[2352 + 96];
		discReadRaw(d, lba, raw);
		memcpy(pw, raw + 2352, 96);
	}
}

// The region in the licence text of sector 4: 'A' America, 'E' Europe, 'I' Japan, 0 when not found.
char discRegion(struct Disc* d) {
	uint8_t raw[2352 + 96];
	discReadRaw(d, 4, raw);
	const char* text = (const char*) raw + 24;
	for (int i = 0; i + 4 <= 2048; i++) {
		if (!memcmp(text + i, "Amer", 4)) return 'A';
		if (!memcmp(text + i, "Euro", 4)) return 'E';
		if (!memcmp(text + i, "Inc.", 4)) return 'I';
	}
	return 0;
}

bool discHasSubq(struct Disc* d) {
	if (d->subqCount || d->sub) return true;
	for (int i = 0; i < 100; i++) {
		if (d->tracks[i].subMode != SUB_NONE) return true;
	}
	return false;
}

bool discTrackLayout(struct Disc* d, int track, struct DiscTrackLayout* layout) {
	if (track < d->first || track > d->last || d->tracks[track].absent) {
		return false;
	}
	const struct Track* t = &d->tracks[track];
	*layout = (struct DiscTrackLayout) {
		.format = t->format, .control = t->control, .lba = t->lba, .gap = t->pregap, .gapInImage = t->pregapDv,
		.sectors = t->sectors, .postgap = t->postgap, .loop = t->loop, .noLoop = t->noLoop,
	};
	return true;
}
