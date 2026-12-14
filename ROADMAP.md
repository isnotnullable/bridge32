# Roadmap

## Done

* **M1: repository, licence, CI and the instruction test harness.** MIT licence, CMake/C11 build, CI on Linux x64 (GCC, Clang, ASan+UBSan) and Windows x64 (MSVC). The hardware-differential harness: `b32_refgen` records single-instruction cases on the real CPU with the trap flag; `b32_insntest` replays them through the emulator. A golden vector set is checked in, and every CI run also records a fresh set on the runner's own CPU. So far that has covered an Intel Xeon (Linux) and an AMD EPYC 7763 (Windows).
* **M2: integer interpreter with flags.** A cached threaded interpreter covering the user-mode integer ISA: ALU, shifts and rotates (including through carry and double-precision), multiply and divide, bit tests and scans, string instructions with `rep`, the stack instructions (including `pusha`, `enter` and `leave`), BCD adjusts, `cmpxchg`/`cmpxchg8b`, `cpuid` and `rdtsc`. It also handles 16-bit operand and address sizes and FS/GS segment bases. Flags are lazy, faults are precise and restartable, and translated code is invalidated when guest pages are written. A cmp/jcc-heavy loop runs at about 345 million guest instructions per second on a 2.3 GHz Xeon.

## In progress

Nothing yet.

## Planned

* **M3: PE loader.** Map sections, apply base relocations, resolve imports through HLE stubs, run TLS callbacks and `DllMain`, and look up exports by name and ordinal. Handle delay-load imports and forwarded exports. Done when a purpose-built test DLL's exports run.
* **M4: x87, MMX, SSE and SSE2.** An 80-bit x87 stack with precision and rounding control, plus FPU conformance tests (`fsin`/`fcos` ranges and precision modes).
* **M5: CRT/kernel32 HLE and the call bridge.** The msvcrt and kernel32 subset that mods import, with logging stubs for anything else. Signature descriptors for host-to-guest and guest-to-host calls (cdecl and stdcall, ints, floats, doubles, pointers, structs), callbacks both ways, and varargs (`printf`-style) formatting.
* **M6 and M7: Quake 2 bring-up and full support, in the GPL consumer repository.** The library side only provides what those need.
* **M8: mods smoke suite, profiling, and a JIT decision.**

## Backlog

* x86-64 and ARM64 JIT backends that consume the decoded `b32_insn` records.
* ARM64 hosts in CI (Linux and Windows on ARM).
* `lock` semantics for guests that share memory between threads (not needed while guests are single-threaded), and `#UD` for `lock` on forms that don't allow it.
* Segment descriptor tables. For now, loading a segment register only changes its selector.
* Page-fault and `#GP` cases in the hardware harness. Divide errors are already compared against hardware.
