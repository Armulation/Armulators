/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The flags set outside the ALU: the ARM7TDMI multiplier's carry, and MSR. Included after
// arm-psr.inc.

#if !ARM_V5TE
// Returns the carry a flag-setting multiply leaves, from the multiplier's Booth stages and
// carry-save adder. After zaydlang and calc84maniac's analysis (2024, zlib licence), as
// NanoBoyAdvance applies it.

// The multiplier ran all four stages: the last Booth addend is negative only for top bits 10.
bool ARM(cpuMultiplyCarryFull)(uint32_t multiplier) {
	return (multiplier >> 30) == 2;
}

// It stopped early, or this is a long multiply's low half.
bool ARM(cpuMultiplyCarryLow)(uint32_t multiplicand, uint32_t multiplier, uint32_t accum) {
	// A set low bit makes negating invert the upper bits; it never reaches the carry.
	multiplicand |= 1;
	uint32_t booth = (int32_t) (multiplier << 31) >> 31;
	uint32_t carry = multiplicand * booth;
	uint32_t sum = carry + accum;
	int shift = 29;
	do {
		// Eight multiplier bits per stage, two per Booth step.
		for (int i = 0; i < 4; ++i, shift -= 2) {
			uint32_t next = (int32_t) (multiplier << shift) >> shift;
			uint32_t addend = multiplicand * (next - booth);
			booth = next;
			accum ^= carry ^ addend;
			sum += addend;
			carry = sum - accum;
		}
	} while (booth != multiplier);
	return carry >> 31;
}

// A long multiply that ran all four stages: only the last three Booth steps reach bit 63.
bool ARM(cpuMultiplyCarryHigh)(uint32_t multiplicand, uint32_t multiplier, uint32_t accumHi, bool sign) {
	if (sign) {
		multiplicand = (int32_t) multiplicand >> 6;
		multiplier = (int32_t) multiplier >> 26;
	} else {
		multiplicand >>= 6;
		multiplier >>= 26;
	}
	multiplicand |= 1;
	uint32_t carry = ~accumHi & 0x20000000;
	uint32_t accum = accumHi - 0x08000000;
	uint32_t booth0 = (int32_t) (multiplier << 27) >> 27;
	uint32_t booth1 = (int32_t) (multiplier << 29) >> 29;
	uint32_t booth2 = (int32_t) (multiplier << 31) >> 31;
	uint32_t addend = multiplicand * (booth1 - booth2);
	accum -= addend & 0x10000000;
	addend = multiplicand * (booth0 - booth1);
	accum -= addend & 0x40000000;
	uint32_t sum = accum + (addend & 0x20000000);
	accum -= carry;
	addend = multiplicand * (multiplier - booth0);
	sum += addend & 0x40000000;
	return (sum ^ accum) >> 31;
}
#endif

enum {
#if ARM_V5TE
	ARM_PSR_USER_MASK = 0xF8000000,
#else
	ARM_PSR_USER_MASK = 0xF0000000,
#endif
	ARM_PSR_PRIV_MASK = 0x000000CF,
	ARM_PSR_STATE_MASK = 0x00000020,
};

// MSR: writes the fields named in the mask, leaving alone the bits a mode may not change; a change
// of mode switches the banked registers. packed is the field mask (0xFF for the control field,
// 0xFF000000 for the flags), with 0x100 for the SPSR.
void ARM(cpuMsr)(ARM_CTX ctx, uint32_t value, uint32_t packed) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	uint32_t mask = packed & 0xFF0000FF;
	if (packed & 0x100) {
		mask &= ARM_PSR_USER_MASK | ARM_PSR_PRIV_MASK | ARM_PSR_STATE_MASK;
		cpu->spsr = (cpu->spsr & ~mask) | (value & mask) | 0x10;
		return;
	}
	uint32_t cpsr = cpu->cpsr;
	if (mask & ARM_PSR_USER_MASK) {
		cpsr = (cpsr & ~ARM_PSR_USER_MASK) | (value & ARM_PSR_USER_MASK);
	}
	if (mask & ARM_PSR_STATE_MASK) {
		cpsr = (cpsr & ~ARM_PSR_STATE_MASK) | (value & ARM_PSR_STATE_MASK);
	}
	if (cpu->mode != MODE_USER && (mask & ARM_PSR_PRIV_MASK)) {
		cpsr = (cpsr & ~ARM_PSR_PRIV_MASK) | (value & ARM_PSR_PRIV_MASK);
	}
	ARM(cpuWriteCpsr)(ctx, cpsr);
}
