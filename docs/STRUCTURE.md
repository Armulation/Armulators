# How the Arqulation emulators are put together

The emulators (arqATR, arqGBA, arqGEN, arqN64, arqNES, arqPSX, arqSAT, arqSNES) are separate
repositories. Each takes Arqulators as a git submodule, `arqulators/`, pinned to one commit. This file
is about what goes where and the rules the code is held to; the README lists what each folder holds and
how an emulator builds with it.

## What lives in Arqulators

Code goes in Arqulators when two emulators need it, or when it is a chip or a format any of them could
need. The rest stays in the emulator.

| Here | In each emulator |
| --- | --- |
| A chip that more than one emulator has (a CPU, a sound chip): `cpu/<chip>`, `snd/<chip>`, and the Game Boy as a whole in `gb/` | The machine: its memory map, buses, timing between chips, video, the frontend glue |
| What every core needs beside its emulator: libretro helpers (`libretro/`), the app (`app/`), packaging (`package/`) | The core's options, controls and anything only it offers |
| File formats: discs and archives (`disc/`), hashes (`common/`) | The game databases and the board or mapper code that reads them |
| Code generators for recompilers (`emit/`) and the GPU layer (`gfx/`) | The recompilers' and renderers' own code, unless a shared core brings them |
| Third-party code an emulator builds with (`deps/`) | Nothing third-party that Arqulators already has |

A second copy of something already here is a bug: remove it and use this one. A copy that has drifted
from the shared one is folded back after comparing the two (see Changing shared code).

## How a shared chip is written

- **One include file for the core, macros for the machine.** The emulator defines its bus, its timing
  hooks and its prefixes, then includes the core (as `gb/`, arqGEN's SH-2 and arqATR's 6502 do). The
  compiler inlines the bus, so a shared core runs as fast as a private copy.
- **The chip in the core, the machine outside it.** Instructions, registers, flags, exceptions and the
  chip's own timing (cycles, pipeline, cache, on-chip peripherals) are the core's. Memory maps, wait
  states, interrupt and DMA lines from the rest of the machine, and when the CPU yields to other chips
  are the emulator's.
- **Variants are compile-time switches** (NMOS or CMOS 6502, decimal mode, ARMv4T or ARMv5TE, an OPLL's
  instrument ROM), set by the emulator before it includes the core.
- **State is one flat struct**, saved and loaded as it stands, with nothing in it that points outside.
  The emulator decides where it sits in its save state.
- **Stopping partway through an instruction** (for a bus another chip holds) is one documented way per
  core: the instruction restarts later with nothing done, or a wait callback runs the other chips before
  the access goes ahead.
- **A recompiler belongs to its core.** It is shared only together with the core it compiles for, and
  written with `emit/`'s generators, so it runs on AArch64 and x86-64 (and ARMv7 where there is a
  backend). The interpreter stays, and a recompiled block does what the interpreter's units would.
- **Generated files are made by their generator.** A file that says "made by tools/x.py" is changed by
  changing the generator and running it again, never by hand.

## Modes

Emulators with modes offer them under the core option Mode, named the same in each:

- **Exact**: what the hardware does, step by step, as far as it is known. It may be slow.
- **Balanced**: the same output as Exact wherever a player could see or hear it, at the speed of the
  common accurate emulators.
- **Fast**: as fast as the fastest emulators of the system, with differences only where they can't be
  noticed. It is still deterministic: the same inputs give the same frames, run-ahead and netplay work,
  and a state saved in one mode loads in the others.

Each mode is checked against Exact frame by frame (a lockstep runner such as arqGEN's `genrun LOCK=1`):
Balanced should match it, Fast should stay close to it.

## Deciding how the hardware behaves

1. The manufacturer's manuals come first.
2. An objective hardware test result overrides a manual, rarely, when the two disagree or the manual
   leaves the case open.
3. Other emulators and FPGA cores are not evidence. They show where to look, and two of them disagreeing
   is a reason to go to the manual or a test. FPGA cores (MiSTer and others) may be read for their
   behaviour and noted; their code is never copied or translated, whatever its license.
4. Every disagreement between sources, or between two implementations, is reported to Jake, who
   decides. None is settled quietly.

## Changing shared code

- **Folding two copies together**: run both on the same inputs and list every difference before choosing.
  For a CPU, a lockstep fuzz (both cores on the same random code and memory, compared after each
  instruction) finds them quickly. Settle each difference by the rules above, then keep one copy.
- **Moving code without meaning to change it**: show the output didn't change. Compare outputs before
  and after on the inputs it handles: hashes of every frame and sound, every sector of every disc image,
  or every request a core makes to the frontend. Random inputs too where the code takes data in (a hash,
  a zip reader).
- **Every emulator pins its own Arqulators commit** and moves to a newer one only when its own checks
  pass: its games, its hardware tests, its modes' lockstep and determinism checks. A change here can't
  break an emulator until that emulator updates.
- **Checks run on real game files.** A runner given a .zip it doesn't unpack runs the zip's bytes as a
  game, and passes everything for the wrong reason.
- **Recompilers are checked against their interpreter** block by block, and their output is checked to be
  the same on AArch64 and x86-64.
- **Speed is measured with counted instructions or cycles** (`perf stat`) when other work shares the
  machine; wall-clock times only on an idle one, best of several.

## Conventions

- C (C11), not C++, except where a dependency needs it.
- Names: shared functions and types carry `arq` (`arqSha256`, `arqCrc32`); a core's libretro
  identifiers and options carry its own (`arq_gen_libretro`, `arq_gba_lcd_grid`), constants
  `ARQ_GEN_...`; a system's name as shown keeps its capitals (arqGEN).
- Comments say what the code does and why, in plain sentences; a port says what it was ported from.
  Public text (comments, option help, READMEs, commit messages) names no games.
- Licenses: GPL-2.0-or-later, with each third-party part's own license kept and listed in the README.
  Code under a license that can't join GPL-2.0-or-later (GPL-3.0-only, for example) doesn't come in.
- Libraries are CMake targets named `arqulators-<part>`, built only for an emulator that links them.
