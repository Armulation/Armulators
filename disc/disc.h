/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DISC_H
#define DISC_H

#include "cdutil.h"

struct Disc;

// A disc image (disc.c lists the kinds), an .m3u (its first disc), or a .zip or .7z holding one (read
// in place where it can be; archive.h has the other ways); NULL when it can't be read.
struct Disc* discOpen(const char* path);
void discClose(struct Disc* d);
// The PlayStation's handling of the discs opened after: Mode 1 sectors read as Mode 2 Form 1, and a
// LibCrypt disc's .sbi and a .ppf patch beside the image applied (arqPSX turns it on).
void discSetPlayStation(bool on);
int discCount(const char* path);
struct Disc* discOpenIndex(const char* path, int index);
// The whole image read into memory (false when it can't be: it's read from the file as before).
bool discPreload(struct Disc* d);
void discToc(struct Disc* d, struct Toc* toc);
// 2352 bytes of sector and 96 of interleaved subchannel P-W.
void discReadRaw(struct Disc* d, int32_t lba, uint8_t* buf);
void discReadPw(struct Disc* d, int32_t lba, uint8_t* pw);
char discRegion(struct Disc* d);
// Whether the image gives its own subchannel Q (a .sbi beside it, or recorded subchannel).
bool discHasSubq(struct Disc* d);

// A track as the image lays it out, for an emulator that builds its own model of the disc (arqGEN's,
// ares's). Sectors are numbered with the first track's INDEX 01 at 0.
enum { DISC_FORMAT_AUDIO, DISC_FORMAT_MODE1_2048, DISC_FORMAT_MODE1, DISC_FORMAT_MODE2 };
struct DiscTrackLayout {
	int format;            // DISC_FORMAT_*: audio, Mode 1 sectors of 2048 bytes in the image, or 2352
	uint8_t control;       // subchannel Q's control bits (SUBQ_CTRLF_*)
	int32_t lba;           // INDEX 01's sector
	int32_t gap;           // silence before the track that the image doesn't hold (a PREGAP, the first track's 150)
	int32_t gapInImage;    // INDEX 00 to INDEX 01, which the image holds
	int32_t sectors;       // from INDEX 01 on
	int32_t postgap;       // silence after it
	int32_t loop;          // a cue sheet's REM LOOP, sectors into the track (-1: none)
	bool noLoop;           // its REM NOLOOP
};
// false when the disc has no such track.
bool discTrackLayout(struct Disc* d, int track, struct DiscTrackLayout* layout);

#endif
