/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#ifndef ARQULATORS_ARM_H
#define ARQULATORS_ARM_H

#include <stdbool.h>
#include <stdint.h>

// The ARM CPU shared by the emulators: the ARM7TDMI (ARMv4T) and, with ARM_V5TE, the ARMv5TE of the
// ARM946E-S. This header has the types; the code is in include files the emulator includes after
// defining its bus (see arm-step.inc), so the compiler inlines the bus into the CPU:
//   arm-psr.inc     modes, banked registers and CPSR writes
//   arm-flags.inc   the ARM7TDMI multiplier's carry, and MSR
//   arm-decode.inc  ARM and Thumb instructions decoded into struct Inst
//   arm-step.inc    the exact interpreter's instructions, their bus accesses in order
//   arm-run.inc     stepping through the code with it, one instruction at a time
// Each names its functions through ARM(name), which the emulator defines (to the name itself for one
// CPU, or with a prefix for two).
//
// The CPU's state is the emulator's own struct, ARM_CPU_TYPE, reached through ARM_CPU(ctx). It has
// these fields:
//   uint32_t r[16], cpsr, spsr;      the registers as the current mode sees them
//   uint32_t bank[6][7];             per bank (none, FIQ, IRQ, SVC, abort, undefined): r13, r14,
//                                    then r8-r12 (only the first two banks use those)
//   uint32_t bankSpsr[6];
//   uint32_t prefetch[2];            the two instructions fetched ahead of the one running
//   uint32_t mode;                   the mode the banked registers are set up for
//   bool irqMasked;                  the I flag as the IRQ check sees it
//   bool fetchSeq;                   whether the next code fetch is sequential
//
// Compile-time switches, 0 unless defined:
//   ARM_V5TE         the ARMv5TE instructions and behaviour (ARM946E-S) instead of ARMv4T
//   ARM_COPROCESSOR  MCR and MRC go to the emulator (ARM_CP_READ, ARM_CP_WRITE in arm-step.inc)
//                    instead of being undefined
//   ARM_VC_CALLS     the Wii U Virtual Console's calls to its emulator go by (arqGBA)

enum {
	MODE_USER = 0x10,
	MODE_FIQ = 0x11,
	MODE_IRQ = 0x12,
	MODE_SUPERVISOR = 0x13,
	MODE_ABORT = 0x17,
	MODE_UNDEFINED = 0x1B,
	MODE_SYSTEM = 0x1F,
};

enum {
	PSR_N = 1u << 31,
	PSR_Z = 1u << 30,
	PSR_C = 1u << 29,
	PSR_V = 1u << 28,
	PSR_Q = 1u << 27,
	PSR_I = 1u << 7,
	PSR_F = 1u << 6,
	PSR_T = 1u << 5,
};

// What an instruction is after decoding; ARM and Thumb both come down to these.
enum InstKind {
	// Data processing: the sixteen operations of enum AluOp.
	I_ALU,
	// The 32-bit and the 64-bit multiplies.
	I_MUL,
	I_MULL,
	// A single load or store, and LDM/STM.
	I_MEM,
	I_BLOCK,
	// A branch, the two halves of Thumb's BL, and BX.
	I_B,
	I_BL1,
	I_BL2,
	I_BX,
	// SWP, and the status register moves.
	I_SWP,
	I_MRS,
	I_MSR,
	// A software interrupt, an undefined instruction, and one that does nothing and is never run.
	I_SWI,
	I_UNDEFINED,
	I_STUB,
	// ARMv5TE (ARM_V5TE): ARM's BLX to a label (to Thumb) and the second half of Thumb's BLX (to ARM;
	// BLX to a register is I_BX with link set), CLZ, the saturating QADD, QSUB, QDADD and QDSUB (op 0
	// to 3), the halfword multiplies (op is bits 24-21 of the opcode, the halves its bits 5 and 6),
	// BKPT, and PLD, which does nothing. LDRD and STRD are I_MEM with size 8.
	I_BLX,
	I_BLX2,
	I_CLZ,
	I_QALU,
	I_SMUL,
	I_BKPT,
	I_NOP,
	// MCR and MRC (ARM_COPROCESSOR), load set for MRC; the coprocessor's fields are in the opcode.
	I_COPROC,
};

// In ARM's opcode order, so the field is the value.
enum AluOp {
	ALU_AND,
	ALU_EOR,
	ALU_SUB,
	ALU_RSB,
	ALU_ADD,
	ALU_ADC,
	ALU_SBC,
	ALU_RSC,
	ALU_TST,
	ALU_TEQ,
	ALU_CMP,
	ALU_CMN,
	ALU_ORR,
	ALU_MOV,
	ALU_BIC,
	ALU_MVN,
};

// Likewise the shift types.
enum ShiftType {
	SHIFT_LSL,
	SHIFT_LSR,
	SHIFT_ASR,
	SHIFT_ROR,
};

enum {
	// Always.
	COND_AL = 0xE,
};

// A shifter operand: either a constant (with its carry-out if rotated) or a register shifted by a
// constant or by another register. For loads and stores, it is the offset.
struct Operand {
	// A constant, and whether it came from a rotation (which sets the carry).
	bool isImm;
	bool immRotated;
	uint32_t imm;
	// Or a register, how it is shifted, and by how much.
	uint8_t rm;
	uint8_t type;
	uint8_t amount;
	// The amount is another register's low byte.
	bool byReg;
	uint8_t rs;
};

struct Poly;

// One decoded instruction. Each kind uses the fields in its group and leaves the rest alone.
struct Inst {
	uint32_t address;
	uint32_t opcode;
	// enum InstKind, the condition field, and which instruction set it was decoded from.
	uint8_t kind;
	uint8_t cond;
	bool thumb;

	// Data processing and multiplies: the operation, whether flags are set, and the registers. rn
	// is the first operand or a load's base; op2 the second operand or a load's offset.
	uint8_t op;
	bool setFlags;
	uint8_t rd;
	uint8_t rn;
	uint8_t rm;
	uint8_t rs;
	uint8_t rdHi;
	struct Operand op2;

	// Multiplies: MLA-style, and signed for the long ones.
	bool accumulate;
	bool signedMul;

	// Loads and stores: direction, bytes moved, and the addressing mode (offset applied before or
	// after, added or subtracted, base written back).
	bool load;
	uint8_t size;
	bool signExtend;
	bool pre;
	bool up;
	bool writeback;

	// LDM and STM: one bit per register, and the S bit, which moves the user-mode registers.
	uint16_t list;
	bool userBank;

	// Branches: the address, and whether LR is set.
	uint32_t target;
	bool link;

	// MRS and MSR: which status register, and for MSR the bits its field mask lets through.
	bool spsr;
	uint32_t fieldMask;

	// For a recompiler: the 12-bit offset is read from the instruction word at run time, since the
	// game rewrites it.
	bool patchable;
	// The forms the game has written to this word, picked from when it runs; NULL for a word that
	// stays the same.
	const struct Poly* poly;
};

#endif
