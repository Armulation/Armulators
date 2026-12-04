/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The ARM's modes and banked registers, and CPSR writes. Included by the emulator with ARM_CTX (its machine pointer type), ARM_CPU_TYPE, ARM_CPU(ctx) and
// ARM(name) defined (see arm.h).

#include "arm.h"

enum {
	ARM_BANK_NONE,
	ARM_BANK_FIQ,
	ARM_BANK_IRQ,
	ARM_BANK_SUPERVISOR,
	ARM_BANK_ABORT,
	ARM_BANK_UNDEFINED,
};

// Returns which set of banked r13 and r14 a mode uses.
static int ARM(selectBank)(unsigned mode) {
	switch (mode) {
	case MODE_FIQ:
		return ARM_BANK_FIQ;
	case MODE_IRQ:
		return ARM_BANK_IRQ;
	case MODE_SUPERVISOR:
		return ARM_BANK_SUPERVISOR;
	case MODE_ABORT:
		return ARM_BANK_ABORT;
	case MODE_UNDEFINED:
		return ARM_BANK_UNDEFINED;
	default:
		return ARM_BANK_NONE;
	}
}

// User and System mode have no saved status register.
bool ARM(cpuModeHasSpsr)(unsigned mode) {
	return mode != MODE_SYSTEM && mode != MODE_USER;
}

// Changes mode: the registers the old mode banks are put away and the new mode's are brought in.
// FIQ also banks r8 to r12.
void ARM(cpuSetPrivilegeMode)(ARM_CTX ctx, unsigned mode) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	if (mode == cpu->mode) {
		return;
	}
	int newBank = ARM(selectBank)(mode);
	int oldBank = ARM(selectBank)(cpu->mode);
	if (newBank != oldBank) {
		if (mode == MODE_FIQ || cpu->mode == MODE_FIQ) {
			int oldFiq = oldBank == ARM_BANK_FIQ;
			int newFiq = newBank == ARM_BANK_FIQ;
			for (int i = 0; i < 5; ++i) {
				cpu->bank[oldFiq][2 + i] = cpu->r[8 + i];
				cpu->r[8 + i] = cpu->bank[newFiq][2 + i];
			}
		}
		cpu->bank[oldBank][0] = cpu->r[13];
		cpu->bank[oldBank][1] = cpu->r[14];
		cpu->r[13] = cpu->bank[newBank][0];
		cpu->r[14] = cpu->bank[newBank][1];
		cpu->bankSpsr[oldBank] = cpu->spsr;
		cpu->spsr = cpu->bankSpsr[newBank];
	}
	cpu->mode = mode;
}

// After the whole CPSR changes, switches the instruction set and register bank.
void ARM(cpuWriteCpsr)(ARM_CTX ctx, uint32_t cpsr) {
	ARM_CPU(ctx)->cpsr = cpsr;
	ARM(cpuSetPrivilegeMode)(ctx, cpsr & 0x1F);
}
