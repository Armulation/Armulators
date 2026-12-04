/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The exact CPU: one instruction at a time, with its bus accesses in the order the ARM7TDMI makes
// them. Each access moves the clock on by its own cycles, and events due by then happen before it
// reads or writes, so I/O sees what the hardware would. IRQs are taken between instructions.
// ARM(stepExecute) runs a decoded instruction; arm-run.inc steps through the code with it.
//
// Included by the emulator after arm-psr.inc and arm-decode.inc (or declarations of their
// functions), with ARM_CTX, ARM_CPU_TYPE, ARM_CPU(ctx) and ARM(name) defined (see arm.h), and its
// bus as macros:
//   ARM_READ(ctx, address, size, seq)          a data read of 1, 2 or 4 bytes; seq for the S cycles
//                                              of LDM after the first
//   ARM_WRITE(ctx, address, value, size, seq)  a data write
//   ARM_FETCH(ctx, address, thumb)             a code fetch, sequential unless fetchSeq is clear
//   ARM_IDLE(ctx)                              an internal cycle
//   ARM_CODE16(ctx, address), ARM_CODE32(...)  memory as it stands, read at no cost (a refetch)
//   ARM_JUMPED(ctx, pc)                        the PC was written, before its pipeline refill
//   ARM_FETCH_NEEDED(ctx, pc, thumb)           false when the emulator refilled the pipeline itself
//   ARM_BLOCK_ADDRESS(ctx, address)            the address LDM and STM access for a register
//   ARM_IRQ_TAKEN(ctx, returnPc)               an IRQ is being taken; the code carries on at returnPc
// and, where the emulator needs them:
//   ARM_VECTOR_BASE(ctx)                       where the exception vectors are (0 if not defined)
//   ARM_INTERWORK(ctx)                         ARMv5TE: whether loads into the PC switch to Thumb
//                                              on bit 0 (1 if not defined; CP15's control bit 15
//                                              turns it off on the ARM946E-S)
//   ARM_CP_READ(ctx, opcode, value)            ARM_COPROCESSOR: MRC; sets *value, false if undefined
//   ARM_CP_WRITE(ctx, opcode, value)           MCR; false if undefined

#ifndef ARM_V5TE
#define ARM_V5TE 0
#endif
#ifndef ARM_COPROCESSOR
#define ARM_COPROCESSOR 0
#endif
#ifndef ARM_INTERWORK
#define ARM_INTERWORK(ctx) 1
#endif

static uint32_t ARM(ror32)(uint32_t value, unsigned rotate) {
	rotate &= 31;
	return rotate ? (value >> rotate) | (value << (32 - rotate)) : value;
}

// After a PC write, the new PC's fetch is nonsequential and the next one sequential.
void ARM(stepReload)(ARM_CTX ctx) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	bool thumb = cpu->cpsr & PSR_T;
	int width = thumb ? 2 : 4;
	// As in mGBA, an ARM-state PC keeps bit 1: fetches ignore it, but PC reads see it.
	uint32_t pc = cpu->r[15] & ~1u;
	ARM_JUMPED(ctx, pc);
	cpu->fetchSeq = false;
	if (ARM_FETCH_NEEDED(ctx, pc, thumb)) {
		cpu->prefetch[0] = ARM_FETCH(ctx, pc, thumb);
		cpu->prefetch[1] = ARM_FETCH(ctx, pc + width, thumb);
	}
	cpu->r[15] = pc + width;
	cpu->irqMasked = cpu->cpsr & PSR_I;
}

// Refills the prefetch from memory as it stands, at no cost
static void ARM(stepRefetch)(ARM_CTX ctx) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	if (cpu->cpsr & PSR_T) {
		cpu->prefetch[0] = ARM_CODE16(ctx, cpu->r[15] - 2);
		cpu->prefetch[1] = ARM_CODE16(ctx, cpu->r[15]);
	} else {
		cpu->prefetch[0] = ARM_CODE32(ctx, cpu->r[15] - 4);
		cpu->prefetch[1] = ARM_CODE32(ctx, cpu->r[15]);
	}
}

// Enters an exception: the mode's banked registers come in, the old CPSR goes to its SPSR, IRQs are
// masked, ARM state is entered, and the PC goes to the vector.
static void ARM(exception)(ARM_CTX ctx, unsigned mode, uint32_t vector, uint32_t lr) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	uint32_t cpsr = cpu->cpsr;
	ARM(cpuSetPrivilegeMode)(ctx, mode);
	cpu->cpsr = (cpsr & ~(0x1Fu | PSR_T)) | mode | PSR_I;
	cpu->spsr = cpsr;
	cpu->r[14] = lr;
#ifdef ARM_VECTOR_BASE
	cpu->r[15] = ARM_VECTOR_BASE(ctx) + vector;
#else
	cpu->r[15] = vector;
#endif
	ARM(stepReload)(ctx);
}

void ARM(stepException)(ARM_CTX ctx, unsigned mode, uint32_t vector, uint32_t lr) {
	ARM(exception)(ctx, mode, vector, lr);
}

// At an instruction boundary, r15 points past the next instruction.
static void ARM(takeIrq)(ARM_CTX ctx) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	bool thumb = cpu->cpsr & PSR_T;
	int width = thumb ? 2 : 4;
	// The fetch already under way is thrown away.
	ARM_FETCH(ctx, cpu->r[15] + width, thumb);
	ARM_IRQ_TAKEN(ctx, cpu->r[15] - width);
	ARM(exception)(ctx, MODE_IRQ, 0x18, cpu->r[15] - width + 4);
}

void ARM(stepTakeIrq)(ARM_CTX ctx) {
	ARM(takeIrq)(ctx);
}

// Whether the flags satisfy an instruction's condition field
static bool ARM(passes)(uint32_t cpsr, int cond) {
	bool n = cpsr & PSR_N;
	bool z = cpsr & PSR_Z;
	bool c = cpsr & PSR_C;
	bool v = cpsr & PSR_V;
	switch (cond) {
	case 0x0:
		return z;
	case 0x1:
		return !z;
	case 0x2:
		return c;
	case 0x3:
		return !c;
	case 0x4:
		return n;
	case 0x5:
		return !n;
	case 0x6:
		return v;
	case 0x7:
		return !v;
	case 0x8:
		return c && !z;
	case 0x9:
		return !c || z;
	case 0xA:
		return n == v;
	case 0xB:
		return n != v;
	case 0xC:
		return !z && n == v;
	case 0xD:
		return z || n != v;
	case 0xE:
		return true;
	default:
		return false;
	}
}

// Addressing mode 1.
static uint32_t ARM(shifter)(ARM_CTX ctx, const struct Operand* op, bool* carry) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	bool c = cpu->cpsr & PSR_C;
	if (op->isImm) {
		*carry = op->immRotated ? op->imm >> 31 : c;
		return op->imm;
	}
	uint32_t v = cpu->r[op->rm];
	if (op->byReg) {
		// The shift takes a cycle, by which time the PC has moved on.
		if (op->rm == 15) {
			v += 4;
		}
		unsigned s = cpu->r[op->rs] & 0xFF;
		if (!s) {
			*carry = c;
			return v;
		}
		switch (op->type) {
		case SHIFT_LSL:
			if (s < 32) {
				*carry = (v >> (32 - s)) & 1;
				return v << s;
			}
			*carry = s == 32 ? v & 1 : 0;
			return 0;
		case SHIFT_LSR:
			if (s < 32) {
				*carry = (v >> (s - 1)) & 1;
				return v >> s;
			}
			*carry = s == 32 ? v >> 31 : 0;
			return 0;
		case SHIFT_ASR:
			if (s < 32) {
				*carry = (v >> (s - 1)) & 1;
				return (int32_t) v >> s;
			}
			*carry = v >> 31;
			return (int32_t) v >> 31;
		default:
			if (s & 31) {
				*carry = (v >> ((s & 31) - 1)) & 1;
				return ARM(ror32)(v, s);
			}
			*carry = v >> 31;
			return v;
		}
	}
	unsigned a = op->amount;
	switch (op->type) {
	case SHIFT_LSL:
		if (!a) {
			*carry = c;
			return v;
		}
		*carry = (v >> (32 - a)) & 1;
		return v << a;
	case SHIFT_LSR:
		if (!a) {
			*carry = v >> 31;
			return 0;
		}
		*carry = (v >> (a - 1)) & 1;
		return v >> a;
	case SHIFT_ASR:
		if (!a) {
			*carry = v >> 31;
			return (int32_t) v >> 31;
		}
		*carry = (v >> (a - 1)) & 1;
		return (int32_t) v >> a;
	default:
		if (!a) {
			*carry = v & 1;
			return ((uint32_t) c << 31) | (v >> 1);
		}
		*carry = (v >> (a - 1)) & 1;
		return ARM(ror32)(v, a);
	}
}

// Addressing mode 2: an offset register shifted by a constant.
static uint32_t ARM(offsetOf)(ARM_CTX ctx, const struct Operand* op) {
	if (op->isImm) {
		return op->imm;
	}
	uint32_t v = ARM_CPU(ctx)->r[op->rm];
	unsigned a = op->amount;
	switch (op->type) {
	case SHIFT_LSL:
		return v << a;
	case SHIFT_LSR:
		return a ? v >> a : 0;
	case SHIFT_ASR:
		return (int32_t) v >> (a ? a : 31);
	default:
		return a ? ARM(ror32)(v, a) : ((uint32_t) !!(ARM_CPU(ctx)->cpsr & PSR_C) << 31) | (v >> 1);
	}
}

// TST, TEQ, CMP and CMN set flags and write no register.
static bool ARM(isTest)(int op) {
	return op >= ALU_TST && op <= ALU_CMN;
}

// Sets N and Z from a result; C and V are left for the operation to set.
static void ARM(setNz)(ARM_CPU_TYPE* cpu, uint32_t d) {
	cpu->cpsr = (cpu->cpsr & ~(PSR_N | PSR_Z)) | (d & PSR_N) | (d ? 0 : PSR_Z);
}

// Runs a data-processing instruction. A shift by a register takes an internal cycle, and the fetch
// after it is then nonsequential.
static void ARM(alu)(ARM_CTX ctx, const struct Inst* in) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	bool byReg = !in->op2.isImm && in->op2.byReg;
	if (byReg) {
		ARM_IDLE(ctx);
		cpu->fetchSeq = false;
	}
	bool carry;
	uint32_t m = ARM(shifter)(ctx, &in->op2, &carry);
	uint32_t n = cpu->r[in->rn];
	// With a register shift, the PC is read a cycle later, so it is 12 ahead instead of 8.
	if (!in->thumb && in->rn == 15 && byReg) {
		n += 4;
	}
	uint32_t c = !!(cpu->cpsr & PSR_C);
	bool arithmetic = true;
	bool cf = false;
	bool vf = false;
	uint32_t d;
	switch (in->op) {
	case ALU_AND:
	case ALU_TST:
		d = n & m;
		arithmetic = false;
		break;
	case ALU_EOR:
	case ALU_TEQ:
		d = n ^ m;
		arithmetic = false;
		break;
	case ALU_SUB:
	case ALU_CMP:
		d = n - m;
		cf = n >= m;
		vf = ((n ^ m) & (n ^ d)) >> 31;
		break;
	case ALU_RSB:
		d = m - n;
		cf = m >= n;
		vf = ((m ^ n) & (m ^ d)) >> 31;
		break;
	case ALU_ADD:
	case ALU_CMN:
		d = n + m;
		cf = d < n;
		vf = (~(n ^ m) & (n ^ d)) >> 31;
		break;
	case ALU_ADC:
		d = n + m + c;
		cf = (uint64_t) n + m + c > 0xFFFFFFFFu;
		vf = (~(n ^ m) & (n ^ d)) >> 31;
		break;
	case ALU_SBC:
		d = n - m - !c;
		cf = (uint64_t) n >= (uint64_t) m + !c;
		vf = ((n ^ m) & (n ^ d)) >> 31;
		break;
	case ALU_RSC:
		d = m - n - !c;
		cf = (uint64_t) m >= (uint64_t) n + !c;
		vf = ((m ^ n) & (m ^ d)) >> 31;
		break;
	case ALU_ORR:
		d = n | m;
		arithmetic = false;
		break;
	case ALU_MOV:
		d = m;
		arithmetic = false;
		break;
	case ALU_BIC:
		d = n & ~m;
		arithmetic = false;
		break;
	default:
		d = ~m;
		arithmetic = false;
		break;
	}
	bool test = ARM(isTest)(in->op);
	if (!test) {
		cpu->r[in->rd] = d;
	}
	if (in->setFlags) {
		if (in->rd == 15 && !in->thumb && ARM(cpuModeHasSpsr)(cpu->cpsr & 0x1F)) {
			ARM(cpuWriteCpsr)(ctx, cpu->spsr);
		} else {
			ARM(setNz)(cpu, d);
			if (arithmetic) {
				cpu->cpsr = (cpu->cpsr & ~(PSR_C | PSR_V)) | (cf ? PSR_C : 0) | (vf ? PSR_V : 0);
			} else {
				cpu->cpsr = (cpu->cpsr & ~PSR_C) | (carry ? PSR_C : 0);
			}
		}
	}
	if (in->rd != 15) {
		return;
	}
	if (!test) {
		ARM(stepReload)(ctx);
	} else if (!in->thumb) {
		// The next instruction runs in whatever state the SPSR gave, without a refill.
		cpu->r[15] = in->address + 4 + ((cpu->cpsr & PSR_T) ? 2 : 4);
		ARM(stepRefetch)(ctx);
	}
}

// The multiplier stops early once the rest of the operand is all zeros (or all ones, when signed).
static int ARM(multiplyCycles)(uint32_t value, bool sign) {
	if (sign) {
		value ^= (uint32_t) ((int32_t) value >> 31);
	}
	return (31 - __builtin_clz(value | 1)) / 8 + 1;
}

// MUL and MLA: one internal cycle for each byte of the multiplier the early-out doesn't skip, and
// one more to accumulate. The carry flag comes out as the hardware's multiplier leaves it.
static void ARM(mul)(ARM_CTX ctx, const struct Inst* in) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	cpu->fetchSeq = false;
	if (in->rd == 15 || (in->accumulate && in->rn == 15)) {
		return;
	}
	// Thumb's MUL multiplies by the destination's old value; ARM's by Rs.
	uint32_t multiplier = in->thumb ? cpu->r[in->rd] : cpu->r[in->rs];
	uint32_t multiplicand = in->thumb ? cpu->r[in->rs] : cpu->r[in->rm];
	uint32_t accum = in->accumulate ? cpu->r[in->rn] : 0;
	int stages = ARM(multiplyCycles)(multiplier, true);
	uint32_t d = multiplicand * multiplier + accum;
	for (int i = 0; i < stages + in->accumulate; ++i) {
		ARM_IDLE(ctx);
	}
	cpu->r[in->rd] = d;
	if (in->setFlags) {
		ARM(setNz)(cpu, d);
#if !ARM_V5TE
		bool carry = stages == 4 ? ARM(cpuMultiplyCarryFull)(multiplier) : ARM(cpuMultiplyCarryLow)(multiplicand, multiplier, accum);
		cpu->cpsr = (cpu->cpsr & ~PSR_C) | (carry ? PSR_C : 0);
#endif
	}
}

// The 64-bit multiplies, which take one cycle more than the 32-bit ones.
static void ARM(mulLong)(ARM_CTX ctx, const struct Inst* in) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	cpu->fetchSeq = false;
	if (in->rd == 15 || in->rdHi == 15) {
		return;
	}
	uint32_t multiplicand = cpu->r[in->rm];
	uint32_t multiplier = cpu->r[in->rs];
	uint32_t accumLo = in->accumulate ? cpu->r[in->rd] : 0;
	uint32_t accumHi = in->accumulate ? cpu->r[in->rdHi] : 0;
	int stages = ARM(multiplyCycles)(multiplier, in->signedMul);
	uint64_t d;
	if (in->signedMul) {
		d = (uint64_t) ((int64_t) (int32_t) multiplicand * (int32_t) multiplier);
	} else {
		d = (uint64_t) multiplicand * multiplier;
	}
	d += ((uint64_t) accumHi << 32) | accumLo;
	for (int i = 0; i < stages + 1 + in->accumulate; ++i) {
		ARM_IDLE(ctx);
	}
	cpu->r[in->rd] = d;
	cpu->r[in->rdHi] = d >> 32;
	if (in->setFlags) {
#if ARM_V5TE
		// ARMv5 leaves C and V alone.
		cpu->cpsr = (cpu->cpsr & ~(PSR_N | PSR_Z)) | ((d >> 32) & PSR_N) | (d ? 0 : PSR_Z);
#else
		bool carry = stages == 4 ? ARM(cpuMultiplyCarryHigh)(multiplicand, multiplier, accumHi, in->signedMul) : ARM(cpuMultiplyCarryLow)(multiplicand, multiplier, accumLo);
		cpu->cpsr = (cpu->cpsr & ~(PSR_N | PSR_Z | PSR_C)) | ((d >> 32) & PSR_N) | (d ? 0 : PSR_Z) | (carry ? PSR_C : 0);
#endif
	}
}

#if ARM_V5TE
// A loaded PC picks the instruction set from its bit 0, unless CP15 has that turned off.
static void ARM(interwork)(ARM_CTX ctx) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	if (ARM_INTERWORK(ctx)) {
		if (cpu->r[15] & 1) {
			cpu->cpsr |= PSR_T;
		} else {
			cpu->cpsr &= ~PSR_T;
		}
	}
}

// LDRD and STRD: two words at the word-aligned address and the one after it, the base written back
// after both.
static void ARM(memDouble)(ARM_CTX ctx, const struct Inst* in, uint32_t address, uint32_t moved) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	address &= ~3u;
	if (in->load) {
		uint32_t lo = ARM_READ(ctx, address, 4, false);
		uint32_t hi = ARM_READ(ctx, address + 4, 4, true);
		if (in->writeback) {
			cpu->r[in->rn] = moved;
		}
		ARM_IDLE(ctx);
		cpu->r[in->rd] = lo;
		cpu->r[in->rd + 1] = hi;
		if (in->rd + 1 == 15) {
			ARM(interwork)(ctx);
			ARM(stepReload)(ctx);
		}
		return;
	}
	uint32_t hi = cpu->r[in->rd + 1];
	if (in->rd + 1 == 15) {
		hi += 4;
	}
	ARM_WRITE(ctx, address, cpu->r[in->rd], 4, false);
	ARM_WRITE(ctx, address + 4, hi, 4, true);
	if (in->writeback) {
		cpu->r[in->rn] = moved;
	}
}
#endif

// Runs a single load or store. The base is written back after the access; a load then takes an
// internal cycle before the register is written, which is when a loaded PC takes effect.
static void ARM(mem)(ARM_CTX ctx, const struct Inst* in) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	uint32_t base = cpu->r[in->rn];
	if (in->thumb && in->rn == 15) {
		base &= ~3u;
	}
	uint32_t offset = ARM(offsetOf)(ctx, &in->op2);
	uint32_t moved = in->up ? base + offset : base - offset;
	uint32_t address = in->pre ? moved : base;
	cpu->fetchSeq = false;
#if ARM_V5TE
	if (in->size == 8) {
		ARM(memDouble)(ctx, in, address, moved);
		return;
	}
#endif
	if (in->load) {
		uint32_t value = ARM_READ(ctx, address, in->size, false);
		if (in->signExtend) {
#if ARM_V5TE
			// The bus reads a halfword from the aligned address.
			if (in->size == 1) {
#else
			// A signed halfword load from an odd address reads the byte there, sign-extended.
			if (in->size == 1 || (address & 1)) {
#endif
				value = (uint32_t) (int8_t) value;
			} else {
				value = (uint32_t) (int16_t) value;
			}
		}
		if (in->writeback) {
			cpu->r[in->rn] = moved;
		}
		ARM_IDLE(ctx);
		cpu->r[in->rd] = value;
		if (in->rd == 15) {
#if ARM_V5TE
			ARM(interwork)(ctx);
#endif
			ARM(stepReload)(ctx);
		}
		return;
	}
	uint32_t value = cpu->r[in->rd];
	if (in->rd == 15) {
		// A stored PC is 12 ahead of the instruction.
		value += 4;
	}
	ARM_WRITE(ctx, address, value, in->size, false);
	if (in->writeback) {
		cpu->r[in->rn] = moved;
	}
}

// SWP: a read and a write of the same address with nothing able to come between them, then an
// internal cycle.
static void ARM(swap)(ARM_CTX ctx, const struct Inst* in) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	uint32_t address = cpu->r[in->rn];
	cpu->fetchSeq = false;
	uint32_t value = ARM_READ(ctx, address, in->size, false);
	ARM_WRITE(ctx, address, cpu->r[in->rm], in->size, false);
	ARM_IDLE(ctx);
	cpu->r[in->rd] = value;
}

// LDM and STM transfer upward from the lowest address. The base is written back after the first
// register, so a later STM sees it moved and a loaded base wins.
static void ARM(block)(ARM_CTX ctx, const struct Inst* in) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	uint16_t list = in->list;
#if ARM_V5TE
	// ARMv5 transfers nothing for an empty list, but still moves the base as sixteen registers would.
	if (!list) {
		if (in->writeback) {
			cpu->r[in->rn] += in->up ? 0x40 : -0x40;
		}
		return;
	}
#endif
	// An empty list moves the base as sixteen registers would, and transfers r15.
	int count = list ? __builtin_popcount(list) : 16;
	if (!list) {
		list = 0x8000;
	}
	uint32_t base = cpu->r[in->rn];
	uint32_t moved = in->up ? base + 4 * count : base - 4 * count;
	uint32_t address = in->up ? base : moved;
	bool pre = in->up ? in->pre : !in->pre;
	unsigned mode = cpu->mode;
	bool userBank = in->userBank && !(in->load && (list & 0x8000)) && ARM(cpuModeHasSpsr)(mode);
	if (userBank) {
		ARM(cpuSetPrivilegeMode)(ctx, MODE_SYSTEM);
	}
	cpu->fetchSeq = false;
	bool seq = false;
	for (int i = 0; i < 16; ++i) {
		if (!(list & (1 << i))) {
			continue;
		}
		if (pre) {
			address += 4;
		}
		uint32_t at = ARM_BLOCK_ADDRESS(ctx, address);
		if (in->load) {
			uint32_t value = ARM_READ(ctx, at, 4, seq);
#if !ARM_V5TE
			if (in->writeback && !seq) {
				cpu->r[in->rn] = moved;
			}
#endif
			cpu->r[i] = value;
		} else {
			uint32_t value = cpu->r[i];
			if (i == 15) {
				value += in->thumb ? 2 : 4;
			}
			ARM_WRITE(ctx, at, value, 4, seq);
#if !ARM_V5TE
			if (in->writeback && !seq) {
				cpu->r[in->rn] = moved;
			}
#endif
		}
		if (!pre) {
			address += 4;
		}
		seq = true;
	}
	if (in->load) {
		ARM_IDLE(ctx);
	}
	if (userBank) {
		ARM(cpuSetPrivilegeMode)(ctx, mode);
	}
#if ARM_V5TE
	// ARMv5 writes the base back after the transfers: a stored base is the old one, and a loaded base
	// is kept only when it is the last of several registers.
	uint32_t const self = 1u << in->rn;
	if (in->writeback && !(in->load && (list & self) && list != self && (list >> in->rn) == 1)) {
		cpu->r[in->rn] = moved;
	}
#endif
	if (in->load && (list & 0x8000)) {
		if (in->userBank && ARM(cpuModeHasSpsr)(cpu->cpsr & 0x1F)) {
			ARM(cpuWriteCpsr)(ctx, cpu->spsr);
		}
#if ARM_V5TE
		else {
			ARM(interwork)(ctx);
		}
#endif
		ARM(stepReload)(ctx);
	}
}

// BX: bit 0 of the target picks ARM or Thumb.
static void ARM(bx)(ARM_CTX ctx, const struct Inst* in) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	uint32_t target = cpu->r[in->rm];
#if ARM_V5TE
	// BLX: the return address, read after the target so BLX R14 works.
	if (in->link) {
		cpu->r[14] = in->thumb ? (in->address + 2) | 1 : in->address + 4;
	}
#endif
	if (target & 1) {
		cpu->cpsr |= PSR_T;
	} else {
		cpu->cpsr &= ~PSR_T;
	}
	cpu->r[15] = target & ~1u;
	ARM(stepReload)(ctx);
}

// MSR writes the CPSR or the SPSR, in the fields its mask names.
static void ARM(msr)(ARM_CTX ctx, const struct Inst* in) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	uint32_t value = in->op2.isImm ? in->op2.imm : cpu->r[in->op2.rm];
	ARM(cpuMsr)(ctx, value, in->fieldMask | (in->spsr ? 0x100 : 0));
	if (in->spsr) {
		return;
	}
	// mGBA refetches after writing the CPSR; after switching to Thumb, a NOP fills the gap.
	if (cpu->cpsr & PSR_T) {
		cpu->prefetch[0] = 0x46C0;
		cpu->prefetch[1] &= 0xFFFF;
		cpu->r[15] += 2;
	} else {
		ARM(stepRefetch)(ctx);
	}
}

#if ARM_V5TE
// Clamps to the signed 32-bit range, setting Q when it had to.
static uint32_t ARM(saturate)(ARM_CPU_TYPE* cpu, int64_t value) {
	if (value > INT32_MAX) {
		cpu->cpsr |= PSR_Q;
		return INT32_MAX;
	}
	if (value < INT32_MIN) {
		cpu->cpsr |= PSR_Q;
		return (uint32_t) INT32_MIN;
	}
	return (uint32_t) value;
}

// QADD, QSUB, QDADD and QDSUB: Rm plus or minus Rn (doubled first, and saturated on its own, for the
// D forms), saturated.
static void ARM(qalu)(ARM_CTX ctx, const struct Inst* in) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	int64_t n = (int32_t) cpu->r[in->rn];
	if (in->op & 2) {
		n = (int32_t) ARM(saturate)(cpu, n * 2);
	}
	int64_t m = (int32_t) cpu->r[in->rm];
	cpu->r[in->rd] = ARM(saturate)(cpu, (in->op & 1) ? m - n : m + n);
}

// The halfword multiplies, which leave NZCV alone. Bit 5 of the opcode picks Rm's top half, bit 6
// Rs's. SMLAxy and SMLAWy set Q when their addition overflows, without saturating.
static void ARM(smul)(ARM_CTX ctx, const struct Inst* in) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	uint32_t const m = cpu->r[in->rm];
	uint32_t const sv = cpu->r[in->rs];
	int32_t const x = (int16_t) ((in->opcode & 0x20) ? m >> 16 : m);
	int32_t const y = (int16_t) ((in->opcode & 0x40) ? sv >> 16 : sv);
	switch (in->op) {
	case 0x8: {
		uint32_t const product = (uint32_t) (x * y);
		uint32_t const accum = cpu->r[in->rn];
		uint32_t const sum = product + accum;
		if (~(product ^ accum) & (product ^ sum) & 0x80000000u) {
			cpu->cpsr |= PSR_Q;
		}
		cpu->r[in->rd] = sum;
		break;
	}
	case 0x9: {
		uint32_t const product = (uint32_t) (((int64_t) (int32_t) m * y) >> 16);
		if (in->opcode & 0x20) {
			cpu->r[in->rd] = product;
			break;
		}
		uint32_t const accum = cpu->r[in->rn];
		uint32_t const sum = product + accum;
		if (~(product ^ accum) & (product ^ sum) & 0x80000000u) {
			cpu->cpsr |= PSR_Q;
		}
		cpu->r[in->rd] = sum;
		break;
	}
	case 0xA: {
		// RdHi is in the Rd field, RdLo in the accumulator's.
		uint64_t sum = ((uint64_t) cpu->r[in->rd] << 32 | cpu->r[in->rn]) + (uint64_t) (int64_t) (x * y);
		cpu->r[in->rn] = (uint32_t) sum;
		cpu->r[in->rd] = (uint32_t) (sum >> 32);
		ARM_IDLE(ctx);
		break;
	}
	default:
		cpu->r[in->rd] = (uint32_t) (x * y);
		break;
	}
}
#endif

#if ARM_COPROCESSOR
// MRC and MCR. MRC to r15 sets the flags from the value's top four bits; MCR from r15 sends the PC
// 12 ahead.
static void ARM(coproc)(ARM_CTX ctx, const struct Inst* in) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	if (in->load) {
		uint32_t value;
		if (!ARM_CP_READ(ctx, in->opcode, &value)) {
			ARM(exception)(ctx, MODE_UNDEFINED, 0x04, in->address + 4);
			return;
		}
		if (in->rd == 15) {
			cpu->cpsr = (cpu->cpsr & 0x0FFFFFFF) | (value & 0xF0000000);
		} else {
			cpu->r[in->rd] = value;
		}
		return;
	}
	uint32_t value = cpu->r[in->rd];
	if (in->rd == 15) {
		value += 4;
	}
	if (!ARM_CP_WRITE(ctx, in->opcode, value)) {
		ARM(exception)(ctx, MODE_UNDEFINED, 0x04, in->address + 4);
	}
}
#endif

// Runs one decoded instruction whose fetch has been done and whose condition passed. Also called
// straight from compiled code for the instructions it leaves to this CPU.
void ARM(stepExecute)(ARM_CTX ctx, const struct Inst* in) {
	ARM_CPU_TYPE* cpu = ARM_CPU(ctx);
	int width = in->thumb ? 2 : 4;
	switch (in->kind) {
	case I_ALU:
		ARM(alu)(ctx, in);
		break;
	case I_MUL:
		ARM(mul)(ctx, in);
		break;
	case I_MULL:
		ARM(mulLong)(ctx, in);
		break;
	case I_MEM:
		ARM(mem)(ctx, in);
		break;
	case I_BLOCK:
		ARM(block)(ctx, in);
		break;
	case I_SWP:
		ARM(swap)(ctx, in);
		break;
	case I_MRS:
		cpu->r[in->rd] = in->spsr ? cpu->spsr : cpu->cpsr;
		break;
	case I_MSR:
		ARM(msr)(ctx, in);
		break;
	case I_B:
		if (in->link) {
			cpu->r[14] = in->address + 4;
		}
		cpu->r[15] = in->target;
		ARM(stepReload)(ctx);
		break;
	case I_BL1:
		cpu->r[14] = in->target;
		break;
	case I_BL2: {
		uint32_t target = cpu->r[14] + in->target;
		cpu->r[14] = (in->address + 2) | 1;
		cpu->r[15] = target;
		ARM(stepReload)(ctx);
		break;
	}
	case I_BX:
		ARM(bx)(ctx, in);
		break;
	case I_SWI:
		ARM(exception)(ctx, MODE_SUPERVISOR, 0x08, in->address + width);
		break;
#if ARM_V5TE
	case I_BLX:
		cpu->r[14] = in->address + 4;
		cpu->cpsr |= PSR_T;
		cpu->r[15] = in->target;
		ARM(stepReload)(ctx);
		break;
	case I_BLX2: {
		uint32_t target = (cpu->r[14] + in->target) & ~3u;
		cpu->r[14] = (in->address + 2) | 1;
		cpu->cpsr &= ~PSR_T;
		cpu->r[15] = target;
		ARM(stepReload)(ctx);
		break;
	}
	case I_CLZ:
		cpu->r[in->rd] = cpu->r[in->rm] ? (uint32_t) __builtin_clz(cpu->r[in->rm]) : 32;
		break;
	case I_QALU:
		ARM(qalu)(ctx, in);
		break;
	case I_SMUL:
		ARM(smul)(ctx, in);
		break;
	case I_BKPT:
		ARM(exception)(ctx, MODE_ABORT, 0x0C, in->address + 4);
		break;
	case I_NOP:
		break;
#endif
#if ARM_COPROCESSOR
	case I_COPROC:
		ARM(coproc)(ctx, in);
		break;
#endif
	default:
		ARM(exception)(ctx, MODE_UNDEFINED, 0x04, in->address + width);
		break;
	}
}
