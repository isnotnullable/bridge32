# bridge32

> [!WARNING]
> **Work in progress.** bridge32 can load a DLL and run its integer, x87, MMX and SSE code, translated to host code on x86-64 hosts and interpreted elsewhere. The host and guest can call each other with typed signatures, and a built-in kernel32 and C runtime let unmodified DLLs run (unmodified zlib and Lua DLLs match native builds). Structured exceptions and C++ exceptions work within a call. Guests can have threads, which take turns and do not run in parallel. The API will change without notice, and nothing here is ready for production use.

bridge32 is a small C11 library that loads and runs 32-bit x86 Windows DLLs inside a 64-bit host process. The host and the guest code call each other through declared function signatures. It's MIT-licensed, so closed-source and GPL projects can both use it.

It is for DLLs you cannot change or rebuild: the licence doesn't allow it, the source is lost or was never yours, or any other reason. If you can recompile a DLL as 64-bit code, do that. bridge32 runs the 32-bit binary as it is, and its speed is measured against that same 32-bit code run natively.

The first consumer is a 64-bit Windows build of Quake 2 that needs to keep loading existing 32-bit `gamex86.dll` mods. The library itself has nothing game-specific in it: it ships a CPU core, guest memory, a PE loader, Win32/CRT import emulation and the call bridges. Code that bridges a particular game belongs in that game's own repository.

> **Status:** milestones 1 to 5 are done: the integer interpreter, guest memory, the hardware-checked test harness, the PE loader, x87, MMX, SSE and SSE2, the typed call bridge, the built-in kernel32 and C runtime, and structured and C++ exceptions. The real-world suite runs unmodified zlib and Lua DLLs and matches native builds. The performance work is in progress: a translator (JIT) for x86-64 hosts, with a target of at most 2x slower than the same 32-bit code run natively (see [Performance](#performance)). Its end state becomes version 1.0. Milestones 6 and 7 (Quake 2) happen in the consumer's repository. See [ROADMAP.md](ROADMAP.md).

## Feature status

What is ready to use today. Every pull request keeps this table current. Status is one of **ready** (implemented and tested), **partial** (usable, with the limits listed) or **planned** (not started).

| Feature | Status | Since | Notes |
|---|---|---|---|
| Guest memory (4 GiB space, page protections, precise faults) | ready | M2 | |
| Integer CPU (user-mode IA-32 integer ISA, 16-bit operand/address sizes, FS/GS bases) | ready | M2 | Checked against real Intel and AMD CPUs. The `lock` prefix is accepted and ignored: guest threads take turns, so every instruction is atomic already. Segment descriptor tables not modelled. |
| Host functions called from the guest (HLE traps) | ready | M3 | `b32_cpu_add_hle`, `b32_process_add_import`. Arguments are read by hand with `b32_hle_arg`. |
| Host-to-guest calls | ready | M3 | `b32_process_call` for plain integer calls; `b32_process_call_sig` for every signature type (see the typed call bridge). Calls nest inside host callbacks. |
| PE32 DLL loading | ready | M3 | Relocations, imports, delay-load imports, exports by name, ordinal and forwarder, static TLS, DllMain, dependencies via a callback. Missing imports stop the run with their name. No unloading (`DLL_PROCESS_DETACH`). Forwarders are tested with MinGW-built DLLs only. |
| x87 floating point | ready | M4 | Every x87 instruction, including `fsave`/`fxsave`, precision and rounding control, and exceptions (an unmasked one stops the run with `B32_EXIT_FPU` at the next x87 instruction, like `#MF`). Arithmetic is bit-exact with real CPUs. In the interpreter, `fsin`, `fcos`, `fptan`, `fpatan`, `f2xm1`, `fyl2x` and `fyl2xp1` agree with them to about 50 bits. Translated code runs them on the host's x87, so there they give the host CPU's own answer. |
| MMX | ready | M4 | Shares the x87 registers as on real CPUs (`emms` included). |
| SSE and SSE2 | ready | M4 | All of SSE and SSE2 except SSE3 and later. MXCSR rounding, DAZ, FTZ and exception flags are exact; an unmasked exception stops the run with `B32_EXIT_SIMD` (like `#XM`), and misaligned 16-byte operands with `B32_EXIT_GP`. `rcpps`/`rsqrtps` differ between Intel and AMD: see the next row. |
| Vendor differences (`b32_cpu_set_fp_model`) | ready | M4 | Where Intel and AMD give different results, bridge32 follows the CPU it runs on by default; `B32_FPMODEL_INTEL` or `B32_FPMODEL_AMD` give one vendor's results on any host. Covers `rcpps`/`rcpss`/`rsqrtps`/`rsqrtss`, from tables recorded on real CPUs and checked on all 2^32 inputs against two Intel Xeon generations and AMD EPYC Zen 3, Zen 4 and Zen 5 (all agree within each vendor); non-x86 hosts default to Intel. CI checks each runner's CPU. Undefined flags and results elsewhere follow Intel. |
| msvcrt / kernel32 imports | partial | M5 | `b32_process_add_win32`: kernel32, msvcrt (also as msvcrtd, msvcr70, msvcr71 and crtdll), ntdll, user32, winmm and advapi32 basics. Heaps, virtual memory, files confined to a host directory (with msvcrt's text mode), `printf`/`scanf` families, strings, time with host-supplied clocks, math with `_CI*` and `_ftol`, `_controlfp`, `setjmp`/`longjmp`, TLS, threads and the objects they wait for (see the threads row), `LoadLibraryA`/`GetProcAddress`. Not yet: `FreeLibrary` unloading, msvcrt's own C++ frame handler (`__CxxFrameHandler`; DLLs built with the static CRT bring theirs). Anything else becomes a stub that names itself. |
| Structured and C++ exceptions | ready | M5 | Guest faults (access violations, divide errors, illegal instructions, x87 and SSE errors) and `RaiseException` go to the handlers on the guest's `fs:[0]` chain with Windows' `EXCEPTION_RECORD` and `CONTEXT`. `RtlUnwind`, msvcrt's `_except_handler3` and unwind helpers, and `_CxxThrowException` are built in. Only frames inside the current host-to-guest call are searched: with no handler there, a fault ends the run as before, and an exception never unwinds through host code. Checked with an MSVC-built DLL (static CRT) using `__try`/`__except`, `__finally` and C++ `try`/`catch`. |
| Real-world DLL check | partial | M5 | Built from source by MinGW (msvcrt) and by MSVC (static CRT), run unmodified and compared with native builds of the same sources: zlib 1.3.1 (913 transcript lines) and Lua 5.4.7 (scripts covering arithmetic, strings, tables, coroutines and errors). More libraries can follow the same pattern. |
| Typed call bridge (signatures, floats, structs, varargs, callbacks both ways) | ready | M5 | Signature strings such as `"d(dfi)"` or `"i(p.)"`: int8 to int64, float, double, pointers and structs by value; cdecl, stdcall, thiscall and fastcall with MSVC's result rules. `b32_process_call_sig` calls the guest; `b32_process_add_import_sig` and `b32_process_host_callback` give the guest typed host functions. Varargs: `b32_format` formats with msvcrt.dll's rules. |
| Guest heap | ready | M5 | `b32_process_malloc`, `calloc`, `realloc`, `free`, `strdup`, and `b32_process_str` to read guest strings safely. Bookkeeping lives on the host. |
| Threads in the guest | partial | | Threads work, one at a time. `CreateThread`, `_beginthread(ex)`, `ExitThread`, events, mutexes, semaphores, critical sections, `WaitForSingleObject`/`WaitForMultipleObjects`, `Sleep`, per-thread TLS (static and `TlsAlloc`), last error and `errno`, and `DLL_THREAD_ATTACH`/`DETACH`. A host can also call one process from several of its own threads (`b32_process_thread_attach`). Each thread has its own CPU state, stack and translated code, and the threads take turns, so they never run in parallel and code that needs two cores at once gains nothing. A process that never gets a second thread runs exactly as before, at the same speed. Not yet: suspending a running thread, named objects shared by name, APCs. True parallel threads are on the [roadmap](ROADMAP.md). |
| Performance | partial | | On x86-64 hosts a JIT translates integer, x87 and SSE code, and calls the built-in C runtime directly. Against the same 32-bit code run natively, integer code runs about 1.2x slower, x87 and SSE game-style frames 1.2x, and Lua 1.6x; the interpreter, before any performance work, ran these 33x to 68x slower. Those are figures from a Linux machine with a recent Intel CPU. CI times the same DLL files natively and through bridge32 on Windows (MSVC builds, AMD EPYC) in every run: 1.1x to 2.0x there. On an older AMD desktop CPU (Zen+, Windows, MinGW builds) the same files give 1.3x for integer code, 1.6x and 1.9x for the frames and 2.0x for Lua (at #30). Other hosts interpret, with a software float core. The target is at most 2x; see [Performance](#performance) for the history step by step and [PERFORMANCE.md](PERFORMANCE.md) for the benchmark, the profile and the next steps. |
| Host platforms | partial | | Windows x64 (MSVC) and Linux x64 (GCC, Clang) are built and tested in CI. Windows x64 with MinGW-w64 GCC 16 is built and tested by hand, not in CI. Other 64-bit hosts are untested. |

## Why bridge32: other projects and the gap

Several open-source projects run Windows or x86 code somewhere it doesn't run natively. None of them is a small, permissively licensed library that a 64-bit program can embed to load and call a 32-bit Windows DLL. That gap is what bridge32 fills.

| Project | What it does | Licence | Why it doesn't fit |
|---|---|---|---|
| [Wine](https://www.winehq.org/) (WoW64 mode) | A full Windows compatibility layer for Unix, which can run 32-bit Windows programs on 64-bit hosts | LGPL-2.1 | It's a whole OS layer for running programs, not a library to embed in a 64-bit Windows program. The LGPL is also a burden for closed-source hosts. |
| [Hangover](https://github.com/AndreRH/hangover) | Wine plus an x86 emulator (FEX, Box64 and others), so x86 Windows apps run on ARM64 Linux | LGPL-2.1 | Runs whole applications on top of Wine; not embeddable. |
| [loadlibrary](https://github.com/taviso/loadlibrary) | Loads a Windows DLL into a Linux process and calls it natively | GPL-2.0 | No emulation: the host must have the DLL's architecture, so a 32-bit DLL needs a 32-bit process. Linux only, and GPL. |
| [box86](https://github.com/ptitSeb/box86) / [Box64](https://github.com/ptitSeb/box64) | Run x86 Linux programs on ARM and other hosts, calling native host libraries through wrappers | MIT | Built for Linux ELF programs, not Windows DLLs. Its wrapped-library idea is the model for bridge32's host imports. |
| [FEX](https://github.com/FEX-Emu/FEX) | Runs x86 and x86-64 Linux programs on ARM64 Linux | MIT | Linux programs on ARM64 hosts, not Windows DLLs in a 64-bit x86 process. |
| [Blink](https://github.com/jart/blink) | A small x86-64 Linux emulator | ISC | Linux user-mode programs only. |
| [Speakeasy](https://github.com/mandiant/speakeasy) | Emulates Windows binaries and shellcode in a modelled Windows runtime, for malware analysis | MIT | A Python framework built on Unicorn (GPL-2.0), made for analysis rather than speed or embedding. |
| [Qiling](https://github.com/qilingframework/qiling) | A Python binary emulation framework for many OSes and CPUs, also built on Unicorn | GPL-2.0 | Analysis-oriented, Python and GPL. |

bridge32 aims at the space between these: a C11 library with no dependencies, MIT-licensed, which a 64-bit host (Windows first) links in to load a 32-bit DLL and call it through declared signatures. On x86-64 hosts the CPU is a translator (JIT) from x86-32 to x86-64, with an interpreter as its reference and as the fallback on other hosts. The target is at most 2x slower than the same 32-bit code run natively (see [Performance](#performance)), and the hardware-differential tests check both against real CPUs. None of the projects above contributed code. THIRD_PARTY.md lists which ones may be studied.

## How it works

* **Guest memory** is a 4 GiB host reservation. A guest address `a` lives at `base + a`, so guest pointers stay plain 32-bit values. Pages are committed on demand, and guest permissions are kept in software, one flag byte per 4 KiB page, which the interpreter checks on every access. On Windows and Linux x86-64 hosts the same memory is mapped a second time with the guest's permissions as host page protection. Translated code reads and writes through that second view with no check, and a host fault there (caught by a vectored exception handler on Windows, a `SIGSEGV`/`SIGBUS` handler on Linux, both of which pass on faults that are not theirs) becomes the same precise guest fault. `BRIDGE32_FASTMEM=0` in the environment leaves the second view and the handlers out, and translated code then tests the flag bytes. Page 0 is never mapped.
* **The CPU** decodes guest code once into blocks of `b32_insn` records, each pointing at a specialised handler, and caches the blocks by address. On x86-64 hosts a JIT translates each block to host code. Integer, x87 and SSE instructions become the same host instructions with their operands mapped: the guest's integer registers, flags, `xmm` registers and x87 state live in the host's while translated code runs, and blocks jump straight to each other. Everything else is a call to the record's handler. Elsewhere, or with `b32_cpu_set_jit(cpu, 0)` or `BRIDGE32_JIT=0` in the environment, the handlers run as a threaded interpreter. A write to a page that holds translated code invalidates the cache, so code the guest patches is decoded again.
* **Flags** are evaluated lazily in the interpreter: arithmetic records its operands and the six status flags are worked out only when something reads them. In translated code the guest's status flags are the host's flags, and they are written to the lazy state only when a handler or the host may look.
* **Faults** (page faults, divide errors, invalid opcodes) stop the run with the guest state as it was before the faulting instruction, so the host can fix the cause and resume.
* **Host functions** are reached through a trap: `0F 3F` and a 32-bit index, an opcode no x86 CPU defines, followed by `ret` or `ret n`. The loader points each import the host provides at such a thunk. A host function can call back into the guest, to any depth.
* **Typed calls** cross between host and guest through signature strings such as `"d(dfi)"` (returns a double, takes a double, a float and an int). The bridge lays arguments out the way 32-bit MSVC code expects them and returns results in eax, edx:eax or st(0). A host function can be handed to the guest as a plain function pointer, and variadic functions get the guest address of their arguments, which `b32_format` turns into text with msvcrt's `printf` rules.
* **The Windows layer** (`b32_process_add_win32`) implements the kernel32 and C runtime functions DLLs of the msvcrt.dll era import, on top of the typed bridge and a guest heap whose bookkeeping lives on the host. Files are confined to one host directory, the guest sees it as `C:\bridge32`, and clocks and console output can come from the host for reproducible runs.
* **Threads** start when they are needed. A process has one thread until the guest calls `CreateThread` (or `_beginthread`), or a second host thread attaches. Until then nothing about threads runs: no locks, no checks in translated code. From then on every guest thread is a host thread with its own `b32_cpu` (registers and translated code), guest stack, TEB and TLS blocks, and one thread at a time holds the process. It gives the process up when it waits (`Sleep`, `WaitForSingleObject`, a critical section another thread holds), when its time slice of about two million guest instructions ends and another thread wants to run, and when its call returns to the host. Because only the holder runs guest code or the library's own code, guest memory, the heap and the Windows layer need no locks of their own, and every guest instruction is atomic whether or not it has a `lock` prefix. The price is that guest threads never run in parallel.
* **The loader** maps a PE32 DLL from memory: sections and protections, base relocations, imports and delay-load imports (bound at load time), forwarded exports, static TLS and `DllMain`. Dependencies the host doesn't provide are asked for through a callback. An import nobody provides becomes a stub that stops the run with its name, so a missing API shows up as a clear error instead of a crash.

## Change of direction: from an interpreter to a translator

bridge32 began as an interpreter and is now a dynamic binary translator with an interpreter beside it. This is why.

* **The original plan** was a cached threaded interpreter. The reasoning was that Quake 2 game code is light, so the goal was a server frame under 2 ms, with a JIT as an optional last step to be decided after profiling.
* **The target changed.** A native server frame takes microseconds, so 2 ms allowed a slowdown of a hundred times or more. The owner replaced it with: at most 2x slower than the same 32-bit code run natively.
* **The measurements settled it.** The interpreter ran integer code about 33x slower than the same code run natively, Lua 45x, and the float game frames 42x to 68x (the baseline row in the table below). About 7 host cycles per guest instruction is normal for a threaded interpreter, and tuning one does not bring 30x down to 2x.
* **So the main path is now translation**, from x86-32 to x86-64 (`src/cpu/jit.c`). A 32-bit DLL differs from 64-bit code mostly in pointer size and instruction encoding. Nearly every guest instruction has a host instruction that does the same thing, so translating a block should be close to encoding it again. The cost is in the glue around those instructions: a permission check for each memory access, the lookup for indirect jumps and returns, and guest registers and flags stored to memory at block ends.
* **Most of that glue is gone** ([#21](https://github.com/isnotnullable/bridge32/pull/21)). The guest's 4 GiB is mapped with host page protection, so loads and stores need no check. Guest flags are the host's flags, so `cmp` and `jcc` are `cmp` and `jcc`. Guest integer and `xmm` registers and the x87 state are held in the host's, and instructions use their operands in place. A block ends in a jump straight to the next block, and returns and indirect jumps go through a short table lookup. The translated inner loops of the integer benchmark are close to the guest's own instructions with other register names.
* **Then the costs at the edges** ([#26](https://github.com/isnotnullable/bridge32/pull/26)). A memory operand at a register plus a constant is addressed in place, with reserved address space at both ends of the guest's 4 GiB standing in for the wrap-around. Calls to host functions no longer leave translated code. The guest's x87 state stays in the host's x87 across the C runtime's functions, and a math function that returns a float costs two short instructions in place of a whole state save and restore.
* **What is left** is the lookup at every return and indirect jump, and the calls out of translated code. Lua makes over a million calls into the built-in C runtime per run; since #30 translated code calls those functions itself, without the trap handler and the call bridge's dispatch in between, which took Lua from 1.9x to 1.6x. A call to a function the host registered (18 ns) still takes the general path. Pairing guest `call` and `ret` with host `call` and `ret`, so that the CPU's return predictor works, was built and measured: it was 2% to 4% slower on the Intel machine and made no difference to Lua on the older AMD one, so it is not in.
* **What to expect.** Published figures for mature translators vary a lot by workload and by how far apart the two CPUs are. Rosetta 2 is reported at about 1.3x of native. [Box86's own comparison](https://box86.org/2022/03/box86-box64-vs-qemu-vs-fex-vs-rosetta2/) from 2022 puts Box64 at 1.9x to 3.7x and FEX at 3.9x to 6.8x on CPU-bound tests; both have improved since. Those translate between different CPU families, which is harder than x86 to x86. The nearest published analogue to bridge32 is MAMBO-X64, which translates 32-bit ARM code to 64-bit ARM within 7.5% of native on SPEC CPU2006 ([d'Antras et al., PLDI 2017](https://pldi17.sigplan.org/details/pldi-2017-papers/28/Low-Overhead-Dynamic-Binary-Translation-on-ARM)). bridge32 is at 1.2x on integer code today, 1.6x and 1.7x on the small x87 and SSE game frames (1.6x and 1.55x on large ones), and 1.9x on Lua.

Why not run the 32-bit code natively, as Wine does on x86? The Windows loader won't do it: a 64-bit Windows process cannot load a 32-bit DLL. The CPU can, though. An x86-64 processor runs 32-bit code inside a 64-bit process after a far call to a 32-bit code segment, and Wine's WoW64 mode and [wibo](https://github.com/decompals/wibo) work this way on Linux and macOS. bridge32 doesn't, for now, because nothing shows it working in a native 64-bit Windows process, which is the first host; because the guest's code, data and stack would have to sit at their real addresses below 4 GiB inside someone else's process; because every call between host and guest becomes a far call and a far return; and because it only helps x86-64 hosts. It remains an open question, not a closed one.

What the interpreter is now:

* **The reference.** Every instruction has one definition, its interpreter handler, checked against real Intel and AMD CPUs. The translator is tested against it: `b32_jitdiff` runs random programs through both and compares the whole state, and the hardware vectors run in both modes.
* **The fallback.** Hosts without a JIT backend interpret: ARM64 today, and any platform that forbids generated code. `b32_cpu_set_jit(cpu, 0)` or `BRIDGE32_JIT=0` selects it anywhere. Expect about 30x and up.
* **The slow path.** Translated code calls the handler for any instruction it does not translate inline, and for accesses that fault.

What this costs a general user:

* **x86-64 hosts only, for speed.** An ARM64 backend is on the roadmap for after 1.0.
* **Host fault handlers.** On Windows and Linux x86-64, bridge32 installs a vectored exception handler (Windows) or `SIGSEGV` and `SIGBUS` handlers (Linux) the first time a JIT is created, and reserves a second 4 GiB of address space per guest, with 256 MiB more at either end (reserved, never committed). The handlers act only on faults from translated code and pass every other fault on to whatever was installed before. A host that cannot have that sets `BRIDGE32_FASTMEM=0`, at a cost in speed. The JIT also reserves 8 GiB of address space per CPU for the shadow of the guest's jump tables (a few pages of it are ever committed); `BRIDGE32_JIT_SHADOW=0` does without it. Since #36 it reserves another 32 GiB per CPU for the eip map, through which returns and indirect jumps find their target (a host page of it is committed for every 512 guest code addresses that are returned or jumped to); `BRIDGE32_JIT_EIPMAP=0` does without that. Both show as virtual size only. `BRIDGE32_JIT_UNITS=0` makes the JIT translate one block at a time, as before #35, which is what a caller needs who runs single blocks with a budget of 1.
* **Self-modifying code is handled but not free.** A write to a page that holds translated code throws those blocks away, and they are translated again.
* **Float results follow the host CPU in translated code.** x87 and SSE instructions run on the host's own units, so where CPUs differ (transcendentals, `rcpps`/`rsqrtps`) the guest gets this CPU's answer. `b32_cpu_set_soft_fp` sends float instructions back to the exact software core, which gives the same results on any host.

## Performance

bridge32 is for DLLs that cannot be rebuilt, so the question it has to answer is: how much slower does this 32-bit binary run through bridge32 than it would run natively in a 32-bit process? That is the ratio in the table. 1x would mean no cost at all, and the target is at most 2x. When the performance work is finished, that state becomes version 1.0; the code style pass comes after it.

Three figures are tracked: integer code, a Lua script, and a floating-point game frame in its x87 and SSE builds. The table walks from the state before any performance work to today. Every row after the baseline is the merge commit of one pull request, or one of the steps inside #21 and #26, and all of them were built and timed on one machine by the same method, so the rows can be compared with each other. Each cell is the slowdown against the same 32-bit code run natively, with the time through bridge32 in brackets.

| State | Integer | Lua | Game frame, x87 | Game frame, SSE | Against a 64-bit rebuild |
|---|---:|---:|---:|---:|---:|
| The same 32-bit code run natively (the 1x reference) | 8.4 ms | 37 ms | 2.5 µs | 2.1 µs | |
| **Baseline:** interpreter with the exact software float core (`ec0476b`) | 33x (281 ms) | 45x (1660 ms) | 42x (105 µs) | 68x (142 µs) | 32x / 62x / 128x / 173x |
| Float fast paths: SSE and x87 arithmetic on the host's float units ([#13](https://github.com/isnotnullable/bridge32/pull/13)) | 33x (275 ms) | 45x (1650 ms) | 31x (79 µs) | 23x (49 µs) | 31x / 60x / 95x / 59x |
| JIT, integer core ([#14](https://github.com/isnotnullable/bridge32/pull/14)) | 7.1x (60 ms) | 9.0x (333 ms) | 31x (78 µs) | 23x (48 µs) | 6.9x / 12.3x / 95x / 58x |
| JIT, SSE inline ([#15](https://github.com/isnotnullable/bridge32/pull/15)) | 7.6x (64 ms) | 9.4x (346 ms) | 31x (79 µs) | 3.4x (7.1 µs) | 7.4x / 12.6x / 96x / 8.6x |
| JIT, x87 inline, plus `inc`/`dec` and `mov` immediate ([#16](https://github.com/isnotnullable/bridge32/pull/16)) | 3.2x (27 ms) | 6.4x (235 ms) | 4.0x (10.2 µs) | 4.8x (10.0 µs) | 3.1x / 8.5x / 12.4x / 12.1x |
| Direct C runtime calls, `mul`/`div` inline, x87 transcendentals on the host ([#17](https://github.com/isnotnullable/bridge32/pull/17)) | 3.2x (27 ms) | 5.6x (209 ms) | 2.9x (7.4 µs) | 3.7x (7.7 µs) | 3.2x / 7.6x / 9.0x / 9.3x |
| Lazy-flag stores left out when the next instruction overwrites them ([#18](https://github.com/isnotnullable/bridge32/pull/18)) | 1.9x (16 ms) | 5.4x (200 ms) | 3.0x (7.6 µs) | 3.5x (7.4 µs) | 1.9x / 7.2x / 9.3x / 9.0x |
| x87 and MXCSR state checked once per block, `fip`/`fop` stores deferred ([#19](https://github.com/isnotnullable/bridge32/pull/19)) | 1.9x (16 ms) | 5.5x (202 ms) | 2.6x (6.6 µs) | 3.5x (7.5 µs) | 1.9x / 7.3x / 8.1x / 9.1x |
| Guest memory through a host-protected view, no checks on loads and stores; the instruction count in a host register ([#21](https://github.com/isnotnullable/bridge32/pull/21), `18005b7`) | 1.8x (15 ms) | 3.6x (138 ms) | 2.3x (5.7 µs) | 3.3x (6.9 µs) | 1.8x / 5.1x / 7.0x / 8.5x |
| Guest flags in the host's flags, operands used in place, blocks jump straight to each other (#21, `98ead21`) | 1.2x (10 ms) | 2.8x (107 ms) | 2.1x (5.3 µs) | 2.9x (6.2 µs) | 1.2x / 3.8x / 6.4x / 7.5x |
| Guest `xmm` registers in host `xmm` registers, SSE instructions run as they are (#21, `b494595`) | 1.2x (10 ms) | 2.8x (107 ms) | 2.1x (5.3 µs) | 2.3x (4.8 µs) | 1.2x / 3.9x / 6.5x / 5.9x |
| More instructions inline, a second lookup table for indirect jumps, a cheaper call bridge (#21, `1583f57`) | 1.2x (9.9 ms) | 2.5x (95 ms) | 2.1x (5.2 µs) | 2.3x (4.8 µs) | 1.2x / 3.4x / 6.4x / 5.9x |
| Memory operands addressed in place, `fdp` stored once per run of x87 instructions ([#26](https://github.com/isnotnullable/bridge32/pull/26), `3fef056`) | 1.2x (9.9 ms) | 2.4x (88 ms) | 1.9x (4.9 µs) | 2.2x (4.6 µs) | 1.2x / 3.3x / 6.0x / 5.7x |
| Calls to host functions stay in translated code; the x87 state stays in the host's x87 across C runtime functions that do not use it (#26, `f00462d`) | 1.2x (10 ms) | 2.1x (76 ms) | 1.9x (4.9 µs) | 2.1x (4.5 µs) | 1.2x / 2.8x / 6.0x / 5.5x |
| Blocks start on a cache line, a shorter call bridge, `bt` with a register offset on memory and `fnstenv`/`fldenv` inline (#26, `87e9a16`) | 1.2x (9.9 ms) | 1.9x (70 ms) | 1.9x (4.9 µs) | 2.1x (4.5 µs) | 1.1x / 2.6x / 6.1x / 5.5x |
| Math functions of the C runtime without the x87 state save and restore (#26, `17ba346`) | 1.2x (9.9 ms) | 1.9x (70 ms) | 1.6x (4.0 µs) | 1.7x (3.6 µs) | 1.1x / 2.6x / 4.9x / 4.4x |
| Built-in C runtime functions called straight from translated code; the x87 state kept across heap calls and string instructions; single `movs` and `stos` inline ([#30](https://github.com/isnotnullable/bridge32/pull/30), `bda1519`) | 1.2x (9.9 ms) | 1.6x (59 ms) | 1.6x (4.0 µs) | 1.7x (3.6 µs) | 1.1x / 2.2x / 4.9x / 4.4x |
| Math functions of the C runtime called with no x87 state saved at all, where the host's math library works in SSE registers (#31, `08888a7`) | 1.2x (9.9 ms) | 1.6x (61 ms) | 1.2x (3.0 µs) | 1.2x (2.6 µs) | 1.2x / 2.2x / 3.6x / 3.1x |
| Jump tables (a `switch`, an interpreter's dispatch) through a shadow table of host code addresses; more character and number conversion functions of the C runtime called as leaves; 32-bit `idiv` after `cdq` (#33, `7c046e3`) | 1.2x (9.9 ms) | 1.5x (56 ms) | 1.2x (3.0 µs) | 1.2x (2.6 µs) | 1.2x / 2.1x / 3.6x / 3.1x |
| Loops test for the poll ahead of their compare, so the jump back is one `jcc`; a block is translated together with the blocks it leads to, with the x87 and MXCSR state checks once per loop; `fop` and `fdp` recorded as current CPUs do (#35, `b878632`) | 1.2x (9.8 ms) | 1.5x (56 ms) | 1.1x (2.8 µs) | 1.2x (2.4 µs) | 1.1x / 2.0x / 3.4x / 3.0x |
| Returns and indirect jumps through a map with a slot for every address; one instruction count per chain of blocks in floating-point code (#36, `01125dc`) | 1.2x (9.9 ms) | 1.4x (54 ms) | 1.1x (2.7 µs) | 1.1x (2.4 µs) | 1.1x / 2.0x / 3.3x / 2.9x |
| The shorter poll test of #36 taken out again; four experiments timed and dropped (#37, `d8019ad`; PERFORMANCE.md, part 15) | 1.2x (9.8 ms) | 1.4x (53 ms) | 1.1x (2.8 µs) | 1.1x (2.4 µs) | 1.1x / 1.9x / 3.3x / 2.9x |
| Integer loops test for the poll every other time round, by running a second copy of themselves; units twice the size (#38, `738448b`; PERFORMANCE.md, part 16) | 1.1x (9.5 ms) | 1.4x (52 ms) | 1.1x (2.8 µs) | 1.1x (2.4 µs) | 1.1x / 1.9x / 3.3x / 2.9x |
| **Latest measured** (#38, `738448b`) | **1.1x** | **1.4x** | **1.1x** | **1.1x** | |
| Target | 2x | 2x | 2x | 2x | |

<!-- Later performance pull requests each add a row above "Latest measured", measured with tools/perf_history.py (with --native32 and --cpu) on the machine described below, and update the "Latest measured" row. Include the previous row's commit in the run: if it does not reproduce its figures, the machine has changed, and every row is measured again. -->

The last column is a different question: how the same run compares with the source rebuilt as native 64-bit code, in the order integer / Lua / x87 frame / SSE frame. It is there for hosts that do have the source and are weighing a port. It is not bridge32's cost and not the target: a 64-bit compiler uses SSE registers and vectorises the frame, so the rebuilt frame (0.82 µs) is about 3x faster than the 32-bit x87 code before bridge32 is involved at all, and rebuilt Lua (28 ms) is 1.3x faster. Integer code runs at the same speed either way.

What the columns are:

* **Integer** is CRC-32, an insertion sort and a hash over a buffer (`bk_int` in `tests/bench/kernels.c`).
* **Lua** is an unmodified Lua 5.4.7 DLL running a script of recursive calls, string work, a table sort and math. It makes over a million calls into the C runtime per run. Taken apart, the recursive calls and the math loop run at 1.4x, an integer loop and the sort at 1.6x and string formatting at 1.7x; the last two are mostly C runtime calls, and were at 2.0x and 2.7x before #30. The parts are in `tests/bench/lua_parts`; `--lua-script FILE` on the benchmark programs runs one of them in place of the whole script.
* **Game frame** stands in for server-side game code with 16 entities: gravity, friction, a trace call into the host for every fourth entity, a nearest-neighbour scan, then `sqrt`, `atan2` and `asin`. The same source is compiled for the x87, as Quake 2-era mods were, and for SSE2. It is not a real Quake 2 frame; that measurement comes with the real game DLL.

Four things the table does not show on its own:

* **The 32-bit reference is the same source and flags, not the same file.** The machine is Linux, which cannot load the DLLs natively, so the reference is the kernels and Lua built as 32-bit Linux code by the same GCC version with the guest DLL's flags (`tests/bench/native32.c`). For Lua that also means glibc in place of the C runtime bridge32 provides. [On Windows](#on-windows-against-the-dll-files-themselves) the reference is the DLL files themselves.
* **Larger frames cost a little more.** With 64 entities the x87 and SSE frames are at 1.15x and 1.16x, and with 256 at 1.20x and 1.13x (1.4x to 1.5x before #35 and #36, whose changes are mostly about loops). The 16-entity frame spends more of its time in `sqrt`, `atan2` and `asin` calls, which was what made it the slowest before #26 and is what #31 made cheap.
* **The x87's last-opcode and last-operand pointers follow current CPUs.** Since #35, `fop` and `fdp` (as `fnstenv`, `fnsave` and `fxsave` show them) are recorded only while an x87 exception is unmasked, which is what Intel CPUs since Haswell and AMD's Zen do; the last instruction's address is always recorded. `BRIDGE32_X87_POINTERS=exact` records all three for every x87 instruction, as older CPUs do, at a cost of 3 to 6% on x87-heavy loops.
* **The SSE frame got slower in #16** (7.1 µs to 10.0 µs) and #17 took most of that back. The frame calls `atan2` and `asin`, which are x87 code in the guest's C runtime, so the SSE frame also depends on how x87 code is handled. The cause of the step in #16 was not investigated here.
* **zlib**, the other real-world library in the benchmark, has no 32-bit native reference on this machine; the Windows measurement below has one (1.2x compressing and 1.2x decompressing; 3.3x and 3.5x before #21). Against a 64-bit rebuild it went from 21x to 3.0x compressing and from 23x to 3.1x decompressing with the JIT's integer core in #14, and to 1.5x and 1.3x with #21.

Per-step detail, the profile, larger entity counts and the plan for the remaining steps are in [PERFORMANCE.md](PERFORMANCE.md). Its tables give the ratio against a 64-bit build first, as they were written.

### How these were measured

* **Machine:** a cloud VM with 4 vCPUs of an Intel Xeon at 2.3 GHz (family 6, model 173), Linux 6.18, GCC 13.3. It is a shared host, but the runs were steady: an earlier session on the same machine gave medians within 5% of these for every figure in the table. The rows up to #19 were timed in one session and the #21 rows in a later one, which timed the #19 commit again and got the same figures (16 ms, 204 ms, 6.8 µs, 7.6 µs). The #26 rows come from a third, which timed the last #21 commit again (9.9 ms, 93 ms, 5.2 µs, 4.7 µs), and the #30 and #31 rows from a fourth, which timed #26's last commit again (9.9 ms, 71 ms, 4.1 µs, 3.6 µs). The #35 row's session timed #33's commit again at 9.9 ms, 60 ms, 3.0 µs and 2.6 µs: Lua moves by a few milliseconds from session to session on this machine, so its 1.5x in the #33 and #35 rows is 56 ms against that session's 60 ms, not against the 56 ms of the row above. The #36 row comes from the same session as #35's and timed #35's commit again at 9.8 ms, 57 ms, 2.8 µs and 2.5 µs. The #37 row timed #36's last commit again at 9.9 ms, 53 ms, 2.7 µs and 2.4 µs.
* **Builds:** the library and benchmark with GCC in CMake's Release mode. The guest DLLs (`bench.dll`, zlib 1.3.1, Lua 5.4.7) were built once by MinGW GCC 13 (`-O2 -march=pentium3` for `bench.dll`) and used for every row, so every row runs the same guest code. The benchmark's kernels have not changed since they were added. The 32-bit native reference is the kernels built by GCC 13.3 with `-m32 -O2 -march=pentium3` (x87 or SSE2 as in the DLL), and Lua with `-m32 -O3`.
* **Runs:** `b32_bench` and the 32-bit native program pinned to one core. Each reports the best of three runs for each figure, and the table gives the median of seven such reports, with the commits interleaved in every round.
* **Baseline:** `ec0476b` is the commit that added the benchmark. Its library sources are those of the commit before it, which is the state before any performance work.
* **Windows:** measured separately, in the next section.

### On Windows, against the DLL files themselves

**In CI, with the current code.** Since #26 the Windows real-world job of every CI run loads the MSVC-built `bench.dll`, zlib and Lua DLLs natively in a 32-bit process (`tests/bench/native32_dll.c`) and then runs the same files through bridge32, on a GitHub-hosted runner (AMD EPYC 7763, MSVC host build). These are single runs on shared machines, so they move from run to run; two runs of #26's last commits and one each of #30 and #31 gave:

| | Integer | Lua | Game frame, x87 (16 / 64 / 256 entities) | Game frame, SSE (16 / 64 / 256) | zlib compress | zlib uncompress |
|---|---:|---:|---:|---:|---:|---:|
| `1ac1bed` | 1.3x | 1.8x | 1.3x / 1.5x / 1.6x | 1.3x / 1.4x / 1.5x | 1.1x | 1.1x |
| `17ba346` | 1.1x | 2.0x | 1.6x / 1.5x / 1.3x | 1.8x / 1.9x / 1.6x | 1.2x | 1.1x |
| `9821c79` (#30) | 1.2x | 1.7x | 1.5x / 1.4x / 1.3x | 1.8x / 1.8x / 1.6x | 1.1x | 1.1x |
| `189b879` (#31) | 1.2x | 1.5x | 1.4x / 1.5x / 1.6x | 1.4x / 1.4x / 1.2x | 1.1x | 1.2x |
| `6866fde` (#33) | 1.1x | 1.7x | 1.5x / 1.4x / 1.3x | 1.7x / 1.8x / 1.6x | 1.2x | 1.2x |
| `98fd6b7` (#35) | 1.2x | 1.5x | 1.3x / 1.4x / 1.4x | 1.3x / 1.3x / 1.2x | 1.1x | 1.1x |

The MSVC-built DLLs link the C runtime statically, so its code (the heap, `printf`, the math functions) runs as guest code here, where the MinGW-built DLLs of the Linux table call bridge32's own C runtime. MSVC's x87 build of the game frame is itself much slower natively than its SSE build (27 ms against 12 ms for 100 frames of 256 entities), so its ratio comes out lower than on Linux.

**On a desktop machine, with the current code.** A 32-bit process loads `bench.dll`, the zlib DLL and the Lua DLL with `LoadLibrary` and times them (`tests/bench/native32_dll.c`), and `b32_bench` runs the same files through bridge32 in a 64-bit process. These DLLs are MinGW builds, as in the Linux table, so they call bridge32's own C runtime. The library code is `8da48c6` (#27 merged). The same machine, DLL files and method measured `d8362c7` earlier, which is the library code of the #19 row above; that row is kept for comparison.

| | Integer | Lua | Game frame, x87 | Game frame, SSE | zlib compress | zlib uncompress |
|---|---:|---:|---:|---:|---:|---:|
| The DLL loaded natively by a 32-bit process (the 1x reference) | 9.5 ms | 79 ms | 3.8 µs | 3.1 µs | 64 ms | 4.2 ms |
| The same DLL through bridge32 (`8da48c6`) | **1.3x** (12.2 ms) | **2.3x** (180 ms) | **1.7x** (6.4 µs) | **1.9x** (5.9 µs) | **1.2x** (79 ms) | **1.2x** (4.8 ms) |
| At #30 (`21b3dd5`), a later session (native: 9.7 ms, 78 ms, 3.8 µs, 3.2 µs, 64 ms, 4.1 ms) | **1.25x** (12.1 ms) | **2.0x** (158 ms) | **1.6x** (6.1 µs) | **1.9x** (6.0 µs) | **1.2x** (79 ms) | **1.2x** (4.9 ms) |
| At #33 (`81b54cc`), a later session (native: 9.5 ms, 78 ms, 3.9 µs, 3.1 µs, 64 ms, 4.2 ms) | **1.26x** (12.0 ms) | **1.9x** (147 ms) | **1.6x** (6.3 µs) | **1.85x** (5.7 µs) | **1.2x** (79 ms) | **1.2x** (4.9 ms) |
| Part of #35 (`ef569ea`: the loops' poll test only), a later session (native: 9.5 ms, 79 ms, 3.8 µs, 3.1 µs, 65 ms, 4.2 ms) | **1.18x** (11.2 ms) | **1.9x** (149 ms) | **1.4x** (5.1 µs) | **1.5x** (4.5 µs) | **1.2x** (75 ms) | **1.1x** (4.6 ms) |
| At #35 (`68b76d2`), the same session (native: 9.6 ms, 81 ms, 3.8 µs, 3.1 µs, 64 ms, 4.2 ms) | **1.16x** (11.1 ms) | **1.6x** (130 ms) | **1.2x** (4.6 µs) | **1.35x** (4.2 µs) | **1.2x** (76 ms) | **1.1x** (4.6 ms) |
| The first commit of #36 (`76e126d`: the eip map), the same session, with less else running (native: 9.4 ms, 77 ms, 3.8 µs, 3.2 µs, 62 ms, 4.1 ms) | **1.16x** (10.9 ms) | **1.6x** (122 ms) | **1.2x** (4.4 µs) | **1.3x** (4.1 µs) | **1.2x** (73 ms) | **1.1x** (4.4 ms) |
| At #37 (`a1c127e`, the same code as `d8019ad`), the same session | **1.17x** (11.1 ms) | **1.6x** (126 ms) | **1.1x** (4.4 µs) | **1.3x** (4.1 µs) | **1.2x** (75 ms) | **1.1x** (4.6 ms) |
| At #38 as merged (`714853d`), a later session (native: 9.6 ms, 80 ms, 3.9 µs, 3.2 µs, 64 ms, 4.2 ms; medians of seven) | **1.15x** (11.0 ms) | **1.5x** (122 ms) | **1.1x** (4.2 µs) | **1.3x** (4.0 µs) | **1.1x** (73 ms) | **1.05x** (4.4 ms) |
| Before #21 (`d8362c7`), same machine | 3.5x (32 ms) | 5.3x (399 ms) | 2.6x (9.7 µs) | 4.1x (12.6 µs) | 3.3x (210 ms) | 3.5x (15.2 ms) |

* **The gap to the Linux figures has closed for integer code.** Before #21 this machine ran translated integer code at 3.5x where the Linux machine had 1.9x. Now it is 1.3x here against 1.2x there. At `8da48c6` Lua (2.3x against 1.9x) and the frames (1.7x and 1.9x against 1.6x and 1.7x) were a little higher here. #30 took Lua to 2.0x here (1.6x on the Linux machine). Taken apart with `--lua-script`, recursive calls (1.3x) and the integer loop (1.4x) are better here than on the Linux machine, and what remains is string formatting (2.4x against 1.8x there) and the `sqrt` loop (1.9x against 1.4x). #31, which is not timed here yet, addresses the second: on a MinGW host it applies to `sqrt` and `fabs` only, because MinGW's math library is x87 code.
* **At #33** Lua went from 2.07x to 1.88x here, and its parts with them (function calls 1.26x to 1.12x, sort 2.17x to 2.07x, `string.format` 2.45x to 2.27x), except the integer loop, which got slower on this CPU (1.38x to 1.71x, 82 ms to 101 ms on every run) while it got faster on the Linux machine. Its dispatch jump goes through the new shadow table; `BRIDGE32_JIT_SHADOW=0` (added in #34) switches that off so the cause can be measured. The 8 GiB reservation shows as virtual size only (12.8 GB to 20.8 GB per process; committed memory and working set unchanged).
* **At #34 and the first commit of #35** the small frames came down from 1.6x and 1.85x to 1.4x and 1.5x: on this MinGW-built host the math functions now call the Windows C runtime's, which do not use the x87 (#34; tested and timed here, the one place that has such a host). The poll test ahead of a loop's compare (#35) took integer code from 1.26x to 1.18x, zlib from 1.23x and 1.15x to 1.16x and 1.11x, and the 256-entity SSE frame from 1.50x to 1.39x. The Lua integer loop was timed three ways: 102 ms as it is, 78 ms (1.31x) with `BRIDGE32_JIT_SHADOW=0`, and 101 ms with the shadow's slot loaded into a register before the jump, so the form of the jump is not the cause; function calls are 28 ms with the shadow and 31 ms without. 
* **At #35 as merged** Lua is at 1.60x (1.87x before its second commit): its parts are function calls 1.14x, the integer loop 1.27x, math 1.46x, sort 1.74x and `string.format` 1.87x. Translating blocks together gave Lua 9% and the SSE frames 6 to 9% here, more than on the Linux machine; the 256-entity x87 frame is 4% slower with it (29.4 ms against 28.3 ms with `BRIDGE32_JIT_UNITS=0`, on every run), which is not understood. The x87 frames otherwise gained from the pointer default. The integer loop's slowdown since #33 is gone: with blocks translated together the shadow is the fastest setting for it (75.8 ms, against 84.6 ms with `BRIDGE32_JIT_SHADOW=0`).
* **The eip map of #36** makes every Lua part faster here (3 to 9%; the whole script 3%, Lua at 1.58x) and guest-to-host calls 6% cheaper, and leaves the rest within 1.5%. Virtual size grows by the 32 GiB per CPU (20.9 GB to 52.9 GB for the benchmark); committed memory and working set of the benchmark do not change.
* **At #36 as merged and #37** the frames are 2 to 5% faster again (one count per chain of blocks): x87 1.12x / 1.09x / 1.06x and SSE 1.29x / 1.28x / 1.25x for 16, 64 and 256 entities. The shorter poll test #36 brought made integer code 3.5% slower here and #37 takes it out (1.17x again). #37 also timed four ideas here that did not pay and were dropped: PERFORMANCE.md, part 15, has them, and why the SSE frames trail the x87 ones on this CPU (native SSE code runs near the core's full width, so every extra host instruction shows).
* **The experiment behind #38** (`3c5044d`, with switches, timed here in six settings; PERFORMANCE.md, part 16): with a second copy of every loop, Lua is 4 to 8% faster (1.48x, from 1.61x in the same session; its parts: integer loop 1.20x, math 1.31x, sort 1.63x, `string.format` 1.77x, calls 1.11x) and zlib 2 to 3% (1.14x and 1.06x), integer code is level (1.17x), and the 64- and 256-entity frames are 2 to 3% slower. With copies of x87 and SSE loops only, the frames are slower and Lua does not gain, so #38 as merged copies integer loops only. As merged (`714853d`, medians of seven): integer 1.15x, x87 frames 1.08x / 1.06x / 1.04x, SSE frames 1.27x / 1.24x / 1.22x, zlib 1.13x and 1.05x, Lua 1.53x (1.51x on minimums). Run interleaved with the experiment's copy-every-loop build, it is 2 to 3% faster on the x87 frames and the 256-entity SSE frame, level on zlib, and within the Lua row's spread.
* **Larger frames cost less,** where they used to cost more: at #35, 1.12x (x87) and 1.30x (SSE) with 64 entities, 1.10x and 1.27x with 256.
* **Results match native in every benchmark, and the test suite passes:** the unit tests, the golden vectors in every mode, the DLL loader and thread tests (translated and interpreted), and the zlib and Lua DLL checks. Of the longer checks run by hand, the `rcpps`/`rsqrtps` tables match over all inputs and 84,384 instruction cases recorded live on this CPU match in the software-float, run-loop and JIT modes. Two things did not pass there. Both are fixed since (#28), and the fixes were run on this machine: the 84,384 cases pass in the interpreter mode as well, and all 300,000 `b32_jitdiff` programs agree.
  * **`fyl2x` in the plain interpreter mode** (host float fast paths on) differed from the CPU beyond the allowed error in 17 of those cases, at about the 22nd to 32nd bit. It was not new: `d8362c7` fails the same vector file. The interpreter computes the logarithm with the host's math library, and it called the library with the guest's x87 control word still loaded. MinGW's library computes with the x87, so with 24-bit precision selected by the guest its result was good to about 24 bits. The host's control word is now put back first. Linux and MSVC hosts were not affected, as their libraries do not use the x87.
  * **One of 300,000 `b32_jitdiff` programs** (number 154199) left a different x87 state in the JIT than in the interpreter. That was a fault in the test, which came in with #26: its new `fnstenv` case writes 28 bytes across a page boundary, and the test put back only 16 bytes there between the interpreter's run and the JIT's, so the second run's `fldenv` read what the first had written. With the whole area put back and compared, all 300,000 programs agree.
* **Machine:** AMD Ryzen Threadripper 2990WX (Zen+, 32 cores), Windows 11. Host and guests built by MinGW-w64 GCC 16.2 (WinLibs, msvcrt), with the flags given above; the DLLs link libgcc statically (`-static-libgcc`). MSVC was not installed.
* **Runs:** both programs pinned to one idle core on a memory-attached NUMA node. Each reports the best of three runs, and the table gives the median of seven such reports, interleaved. Three Quake 2 processes, a video encode and other desktop programs were running on other cores; the seven reports of each figure stayed within about 10% of each other.

To reproduce on Linux (with `gcc-mingw-w64-i686` installed), build the guest DLLs once, then let `tools/perf_history.py` build and time each commit:

```sh
tc=$PWD/tests/dll/toolchain-mingw32.cmake
git clone -b v1.3.1 https://github.com/madler/zlib.git zlib-dll-src
git clone -b v1.3.1 https://github.com/madler/zlib.git zlib-native-src
git clone -b v5.4.7 https://github.com/lua/lua.git lua-src
cmake -S tests/bench/dll -B build-bench -DCMAKE_TOOLCHAIN_FILE=$tc -DCMAKE_BUILD_TYPE=Release
cmake --build build-bench
cmake -S zlib-dll-src -B build-zlib32 -DCMAKE_TOOLCHAIN_FILE=$tc -DCMAKE_BUILD_TYPE=Release
cmake --build build-zlib32 --target zlib
cmake -S tests/realworld/lua -B build-lua32 -DCMAKE_TOOLCHAIN_FILE=$tc -DCMAKE_BUILD_TYPE=Release -DLUA_SOURCE=$PWD/lua-src
cmake --build build-lua32

python3 tools/perf_history.py --cpu 2 \
    --bench-dll build-bench/bench.dll \
    --zlib-dll build-zlib32/libzlib.dll --zlib-source zlib-native-src \
    --lua-dll build-lua32/lua54.dll --lua-source lua-src \
    --native32 tests/bench/b32_bench_native32 \
    ec0476b bd93093 2fc5a3a 41d4389 c3dd4cc 6537904 41af043 bb916ad
```

The script prints two rows per commit, against 32-bit native code and against the 64-bit build, with every workload `b32_bench` has. `--native32` names the 32-bit native program built from `tests/bench/native32.c`; the commands to build it, with Lua, are at the top of that file and need `gcc-multilib`. For a single run of the current tree, and for Windows, see [PERFORMANCE.md](PERFORMANCE.md).

## Building

You need CMake 3.16 or newer and a C11 compiler: MSVC 2019 or newer, GCC or Clang. The host must be 64-bit.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

On Linux or macOS, leave out `-A x64` and `--config` / `-C`.

The build pins what the compiler and CPU really do where the C standard says "undefined", so the optimizer cannot assume it never happens and delete code on that account: on GCC and Clang `-fwrapv` and `-fwrapv-pointer` (signed and pointer overflow wrap), `-fno-strict-aliasing` (pointer casts and union punning read the bytes), `-fno-delete-null-pointer-checks` and `-fno-finite-loops`, plus `-fno-strict-overflow` on GCC; MSVC already does no type-based alias analysis and keeps null checks, but its optimizer may assume signed overflow can't happen, and the only switch against that is undocumented (`/d2UndefIntOverflow-`, earlier `/d2SSAOptimizerUndefinedIntOverflow-`): the build tries both, and the Visual Studio 2022 in CI rejects both, so MSVC builds get neither. Each flag is checked first and left out if the compiler lacks it. The guest test DLLs (`tests/dll`, `tests/bench/dll`, `tests/realworld`) keep their compilers' defaults: they stand in for third-party code. Measured on Linux x64 (4-core Xeon, five runs each): `b32_bench` with the JIT moved +0.9% (GCC 13) and -2.7% (Clang 18) in total, within noise; interpreter only, -1.3% (GCC) and +3.7% (Clang, mostly its x87 frames).

## Testing against real hardware

`tests/insn` holds a differential test harness. `b32_refgen` is a 32-bit program that generates random single-instruction cases and runs each one on the real CPU. It sets the trap flag right in front of the instruction and records the full register, flag and memory state the trap handler sees, and for x87 and SSE cases the whole `fxsave` image as well. `b32_insntest` replays the recorded cases through the emulator and compares the results. Flags and x87 condition codes that the Intel and AMD manuals leave undefined are excluded case by case, and the transcendental x87 results are compared to about 50 bits.

Those cases check each instruction on its own. `tests/jitdiff` checks what the JIT does across instructions. `b32_jitdiff` generates random programs of up to 40 instructions, with conditional jumps, flag reads, memory accesses, x87 code and loads that fault mid-block. It runs each program through the interpreter and through the JIT, and the two must end in the same state: exit, registers, flags, memory and the FXSAVE image. `-x HEX` reruns one program from a failure report.

```powershell
# 32-bit reference generator (runs on any x64 Windows)
cmake -S . -B build32 -A Win32 -DBRIDGE32_REFGEN_ONLY=ON
cmake --build build32 --config Release
.\build32\Release\b32_refgen.exe -per 128 -o live.b32v
.\build\tests\Release\b32_insntest.exe live.b32v
```

On Linux, build the generator with `CFLAGS=-m32` (this needs `gcc-multilib`). `tests/insn/vectors/golden.b32v` is a checked-in set recorded on real hardware, so hosts that can't run 32-bit code still get checked. CI records a fresh set on each runner's own CPU on every push.

`b32_insntest` checks the interpreter by default. With `-jit` each case runs as the first instruction of a translated block, with `-run` through the interpreter's run loop, and with `-soft` on the software float core only. `ctest` runs the golden set all four ways.

The unit tests (`b32_unit`) cover what single instructions can't: loops, recursion, long `rep` runs, segment bases, faults and restarts, self-modifying code, the run loop's exits, HLE calls, the loader (on images built byte by byte), the typed bridge and the Windows layer. Their guest programs are NASM sources in `tests/unit/progs`, assembled into the committed `tests/unit/progs.h` by `tools/mkprogs.py`.

## Testing the loader on real DLLs

`tests/dll` builds two small test DLLs from source, with no C runtime. It needs a 32-bit Windows compiler, so it's a separate CMake project. `b32_dlltest` then loads them.

```powershell
cmake -S tests/dll -B build-dll -A Win32
cmake --build build-dll --config Release
cmake -S . -B build -A x64 "-DBRIDGE32_TEST_DLL_DIR=$PWD/build-dll/out"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

On Linux, install `gcc-mingw-w64-i686` and configure `tests/dll` with `-DCMAKE_TOOLCHAIN_FILE=tests/dll/toolchain-mingw32.cmake` instead of `-A Win32`.

## Testing with real-world DLLs

`b32_zlibtest` runs an unmodified 32-bit zlib DLL through bridge32 with its built-in kernel32 and C runtime: checksums, `compress2` at every level, streaming `deflate`/`inflate` in every window and strategy, and a gzip file round trip. Given zlib's sources, it also builds zlib natively and the two transcripts must match. Nothing is committed: CI fetches zlib 1.3.1 and builds the DLL with MinGW and with MSVC.

```powershell
git clone -b v1.3.1 https://github.com/madler/zlib.git zlib-dll-src
git clone -b v1.3.1 https://github.com/madler/zlib.git zlib-native-src
cmake -S zlib-dll-src -B build-zlib32 -A Win32 -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
cmake --build build-zlib32 --config Release --target zlib
cmake -S . -B build -A x64 "-DBRIDGE32_ZLIB_DLL=$PWD/build-zlib32/Release/zlib.dll" "-DBRIDGE32_ZLIB_SOURCE=$PWD/zlib-native-src"
cmake --build build --config Release --target b32_zlibtest
ctest --test-dir build -C Release -R zlib_dll --output-on-failure
```

Two clones, because zlib's CMake build renames `zconf.h` in its source tree.

`b32_luatest` does the same for Lua: `tests/realworld/lua` builds Lua's own sources as `lua54.dll`, and four scripts (arithmetic and formatting, strings and patterns, tables, metatables and coroutines, and errors, which `longjmp` across Lua's C frames) must give the same results as native Lua.

```powershell
git clone -b v5.4.7 https://github.com/lua/lua.git lua-src
cmake -S tests/realworld/lua -B build-lua32 -A Win32 "-DLUA_SOURCE=$PWD/lua-src"
cmake --build build-lua32 --config Release
cmake -S . -B build -A x64 "-DBRIDGE32_LUA_DLL=$PWD/build-lua32/Release/lua54.dll" "-DBRIDGE32_LUA_SOURCE=$PWD/lua-src"
cmake --build build --config Release --target b32_luatest
ctest --test-dir build -C Release -R lua_dll --output-on-failure
```

`b32_ehtest` checks exceptions with a DLL built from `tests/realworld/eh` by 32-bit MSVC with the static CRT: `__try`/`__except` around access violations, division by zero and `RaiseException`, `__finally` blocks, a filter that continues execution, and C++ `throw`/`catch` through frames with destructors. The CRT's own frame handlers run in the guest. The DLL's C++ file is guest test input; the library stays C.

```powershell
cmake -S tests/realworld/eh -B build-eh -A Win32
cmake --build build-eh --config Release
cmake -S . -B build -A x64 "-DBRIDGE32_EH_DLL=$PWD/build-eh/Release/ehtest.dll"
cmake --build build --config Release --target b32_ehtest
ctest --test-dir build -C Release -R eh_dll --output-on-failure
```

## Embedding (so far)

Loading a DLL and calling one of its exports:

```c
#include <bridge32/bridge32.h>

static void my_get_tick_count(b32_cpu *cpu, void *user)
{
    b32_cpu_set_reg(cpu, B32_EAX, 12345);   /* the return value */
}

b32_process *p = b32_process_create(NULL);
/* stdcall with no arguments: the thunk pops 0 bytes */
b32_process_add_import(p, "kernel32.dll", "GetTickCount", my_get_tick_count, NULL, 0);

b32_module *mod;
if (b32_process_load(p, "mod.dll", dll_bytes, dll_size, 0, &mod) != B32_OK)
    puts(b32_process_last_error(p));

uint32_t args[2] = { 2, 3 }, ret;
if (b32_process_call(p, b32_module_export(mod, "add"), B32_CDECL, args, 2, &ret, NULL) != B32_EXIT_NONE)
    puts(b32_process_last_error(p));
b32_process_destroy(p);
```

Typed calls in both directions, with a host function the guest can call through a pointer:

```c
/* void (*print)(const char *fmt, ...), for the guest to call */
static void host_print(b32_process *p, void *user, const b32_val *args, b32_val *ret)
{
    char text[1024];
    b32_format(p, text, sizeof text, args[0].p, args[1].p);  /* fmt, first variadic argument */
    fputs(text, stdout);
}

uint32_t print_fn = b32_process_host_callback(p, B32_CDECL, "v(p.)", host_print, NULL);

/* double scale(double x, float k, int n), exported by the DLL */
b32_val a[3], r;
a[0].d = 1.5; a[1].f = 2.0f; a[2].i = 3;
if (b32_process_call_sig(p, b32_module_export(mod, "scale"), B32_CDECL, "d(dfi)", a, &r, NULL) == B32_EXIT_NONE)
    printf("%g\n", r.d);
```

With the built-in kernel32 and C runtime, a DLL needs no host imports at all. Register them before loading; host imports registered afterwards override them:

```c
b32_win32_config cfg = { 0 };
cfg.root = "mods/mymod";            /* the only host directory the guest can touch */
cfg.command_line = "game.exe";
b32_process_add_win32(p, &cfg);
b32_process_load(p, "mod.dll", dll_bytes, dll_size, 0, &mod);
```

Running raw code on the CPU without the loader:

```c

b32_mem *mem = b32_mem_create();
b32_mem_map(mem, 0x401000, 0x1000, B32_PROT_RX);
b32_mem_write(mem, 0x401000, code, code_size);
b32_mem_map(mem, 0x100000, 0x10000, B32_PROT_RW);

b32_cpu *cpu = b32_cpu_create(mem);
b32_cpu_set_reg(cpu, B32_ESP, 0x10F000);
b32_cpu_set_eip(cpu, 0x401000);

b32_exit_info info;
switch (b32_cpu_run(cpu, 0, &info)) {
case B32_EXIT_INT:        /* int n: info.vector */ break;
case B32_EXIT_PAGE_FAULT: /* info.fault_addr, info.write */ break;
default: break;
}
```

## Licence and support

MIT. See [LICENSE](LICENSE) and [THIRD_PARTY.md](THIRD_PARTY.md). The project is shared as-is: Issues are off, and outside bug reports and feature requests aren't taken.
