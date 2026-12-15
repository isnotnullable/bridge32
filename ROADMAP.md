# Roadmap

## Done

* **M1: repository, licence, CI and the instruction test harness.** MIT licence, CMake/C11 build, CI on Linux x64 (GCC, Clang, ASan+UBSan) and Windows x64 (MSVC). The hardware-differential harness: `b32_refgen` records single-instruction cases on the real CPU with the trap flag; `b32_insntest` replays them through the emulator. A golden vector set is checked in, and every CI run also records a fresh set on the runner's own CPU. So far that has covered an Intel Xeon (Linux) and an AMD EPYC 7763 (Windows).
* **M2: integer interpreter with flags.** A cached threaded interpreter covering the user-mode integer ISA: ALU, shifts and rotates (including through carry and double-precision), multiply and divide, bit tests and scans, string instructions with `rep`, the stack instructions (including `pusha`, `enter` and `leave`), BCD adjusts, `cmpxchg`/`cmpxchg8b`, `cpuid` and `rdtsc`. It also handles 16-bit operand and address sizes and FS/GS segment bases. Flags are lazy, faults are precise and restartable, and translated code is invalidated when guest pages are written. A cmp/jcc-heavy loop runs at about 345 million guest instructions per second on a 2.3 GHz Xeon.
* **M3: PE loader and HLE imports.** A process layer: guest stack, TEB and PEB (FS points at the TEB), and a host-to-guest call (`b32_process_call`, cdecl or stdcall) that can nest inside host callbacks. Host functions are reached through an HLE trap (`0F 3F` plus an index), registered per import by DLL and name or ordinal. The loader maps PE32 sections with their protections, relocates (HIGHLOW, HIGH, LOW, HIGHADJ) when the preferred base is taken, binds imports and delay-load imports (both descriptor versions) eagerly, follows forwarded exports, loads dependencies through a host callback, sets up static TLS with callbacks, and calls `DllMain`. An import nobody provides becomes a stub that names itself and stops the run. Tested on hand-built images and on two DLLs built from source in CI (MinGW i686 on Linux, MSVC Win32 on Windows).
* **M4: x87, MMX, SSE and SSE2.** The x87 runs on a software 80-bit float core (`src/cpu/f80.c`) with precision and rounding control and the x87's exception rules; SSE and SSE2 use the same core in IEEE single and double format, with MXCSR rounding, denormals-are-zero, flush-to-zero and exception masks. MMX shares the x87 registers. The hardware harness records and compares the whole x87/SSE state (`fxsave` image), and every instruction matches a real Intel CPU over several million random cases, including behaviour the SDM leaves open (the partial-remainder step of `fprem`, the 66-bit pi used to reduce `fsin`/`fcos`/`fptan` arguments, `fyl2xp1` outside its domain, and which flags an unmasked SSE underflow or overflow reports). x87 transcendentals use the host's libm and agree to about 50 bits. `rcpps`/`rsqrtps` follow the host CPU, or Intel's or AMD's recorded tables (`b32_cpu_set_fp_model`).

## In progress

* **M5: CRT/kernel32 HLE and the call bridge** is next (see Planned).

## Planned

* **M5: CRT/kernel32 HLE and the call bridge.** The msvcrt and kernel32 subset that mods import, with logging stubs for anything else. Signature descriptors for host-to-guest and guest-to-host calls (cdecl and stdcall, ints, floats, doubles, pointers, structs), callbacks both ways, and varargs (`printf`-style) formatting.
* **Real-world DLL suite.** Beyond Quake 2 mods: unmodified 32-bit DLLs built from open-source libraries (zlib, Lua, SQLite and similar, with MSVC and MinGW), plus other plugin-style DLLs, run through bridge32 and compared against the same calls made natively in a 32-bit process. The open-source ones are built from source in CI; anything copyrighted is read from a local path and never committed. Most of these need the CRT and kernel32 layer, so the suite grows alongside M5.
* **M6 and M7: Quake 2 bring-up and full support, in the GPL consumer repository.** The library side only provides what those need.
* **M8: mods smoke suite, profiling, and a JIT decision.**
* **Cleanup pass, once feature complete.** Remove code that nothing needs (dead paths, unused helpers, API that no consumer uses) and make the coding style consistent across the tree, then write the style down so later changes follow it.

## Backlog

* Older and unusual hardware, as edge cases. **v1 (for game dependencies) does what suits them best:** a guest sees a plain SSE2-era Intel CPU. CPUID reports GenuineIntel, family 6 model 13, with FPU, TSC, CX8, CMOV, MMX, FXSR, SSE and SSE2, no SSE3, and no extended leaves, so no 3DNow!. Code that picks a path by CPUID therefore takes its x87, MMX or SSE path. v1 matches modern Intel and AMD CPUs and does not emulate the x87 quirks of Cyrix, VIA and IDT CPUs, the Pentium FDIV bug, or the lower `fsin`/`fcos` precision of older CPUs. In v1, 3DNow! would only be added if a real mod needs it and has no fallback. **Later, for broad compatibility:** offer these as opt-in options (3DNow! and extended CPUID leaves, vendor-specific x87 behaviour, CPUID profiles of older CPUs), next to `b32_cpu_set_fp_model`.
* Extend `b32_cpu_set_fp_model` beyond `rcpps`/`rsqrtps`: AMD's own answers where the SDM leaves results or flags undefined (integer flags such as AF after `mul`, `bsf`/`bsr` with a zero source, x87 transcendental rounding, `fprem`'s partial step), and more tables if CI ever finds a CPU generation that differs (Zen 3 to Zen 5 and two Xeon generations agree today).
* Spin the software 80-bit float core (`src/cpu/f80.c`) out as a small
  standalone C library, so that 64-bit programs can get x87-exact results
  without an x87 unit. Future CPUs may drop x87, so the x87 tests must not
  depend on a host x87 either: keep recorded golden vectors for them.
* x86-64 and ARM64 JIT backends that consume the decoded `b32_insn` records.
* ARM64 hosts in CI (Linux and Windows on ARM).
* `lock` semantics for guests that share memory between threads (not needed while guests are single-threaded), and `#UD` for `lock` on forms that don't allow it.
* Segment descriptor tables. For now, loading a segment register only changes its selector.
* Page-fault and `#GP` cases in the hardware harness. Divide errors are already compared against hardware.
* Unloading modules (`FreeLibrary`, `DLL_PROCESS_DETACH`) and dynamic TLS for modules loaded after start-up by `LoadLibrary`; both arrive with the kernel32 layer in M5.
* An MSVC-linked forwarded export in the test DLLs. LINK fails on it with LNK2001, so for now only the MinGW builds cover forwarders with a real linker.
* Running the test DLLs natively on Windows in CI as a cross-check of the loader's results.
