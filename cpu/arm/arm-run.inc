/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// Steps through the code one instruction at a time: the IRQ check, the pipeline moving on a place,
// decoding, and ARM(stepExecute). Included after arm-step.inc, with these macros as well:
//   ARM_IRQ_LINE(ctx)                          whether an IRQ is waiting
//   ARM_STEP_HOOK(ctx)                         before each instruction (tracing)
//   ARM_STEP_TRAP(ctx, pc)                     then, with the address of the instruction about to
//                                              run (a cheat cartridge's trigger); it may change
//                                              memory there and call ARM(stepRefetch)(ctx)

// Runs one instruction: an IRQ is taken first if one is waiting, then the pipeline moves on a place
// (the fetch for two instructions ahead goes out on the bus now), and the instruction at its head
// runs.
static void ARM(step)(ARM_CTX ctx) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	if (ARM_IRQ_LINE(ctx) && !cpu->irqMasked) {
		ARM(takeIrq)(ctx);
	}
	ARM_STEP_HOOK(ctx);
	bool thumb = cpu->cpsr & PSR_T;
	ARM_STEP_TRAP(ctx, cpu->r[15] - (thumb ? 2 : 4));
	uint32_t opcode = cpu->prefetch[0];
	// The I flag as it is before the instruction decides whether an IRQ is taken after it.
	cpu->irqMasked = cpu->cpsr & PSR_I;
	cpu->prefetch[0] = cpu->prefetch[1];
	struct Inst in;
	if (thumb) {
		cpu->r[15] += 2;
		cpu->prefetch[1] = ARM_FETCH(ctx, cpu->r[15], true);
		ARM(decodeThumb)(&in, cpu->r[15] - 4, (uint16_t) opcode);
	} else {
		cpu->r[15] += 4;
		cpu->prefetch[1] = ARM_FETCH(ctx, cpu->r[15], false);
		ARM(decodeArm)(&in, cpu->r[15] - 8, opcode);
	}
	if (in.cond == COND_AL || ARM(passes)(cpu->cpsr, in.cond)) {
		ARM(stepExecute)(ctx, &in);
	}
}

// After a reset or a loaded state, fills the pipeline from memory at no cost.
void ARM(stepReset)(ARM_CTX ctx) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	ARM(stepRefetch)(ctx);
	cpu->fetchSeq = true;
	cpu->irqMasked = cpu->cpsr & PSR_I;
}

// Steps one instruction
void ARM(stepInstruction)(ARM_CTX ctx) {
	ARM(step)(ctx);
}
