# bridge32

> [!NOTE]
> **1.0 beta.** bridge32 loads unmodified 32-bit DLLs and runs them at close to native speed on x86-64 hosts. Eleven real-world libraries built as 32-bit DLLs (zlib, Lua, SQLite, libjpeg-turbo, libpng, Vorbis, LAME, ODE, Box2D, FreeType and OpenSSL's libcrypto) give the same results through bridge32 as natively, and id's Quake 2 game DLLs run in a smoke test. The translator handles MMX code since PR #48, which was the last change the release candidate waited for; the API was reviewed for 1.0 and stays stable from there. The project is three days old: try it with your own DLLs before you depend on it.

bridge32 is a small C11 library that loads and runs 32-bit x86 Windows DLLs inside a 64-bit host process. The host and the guest code call each other through declared function signatures. It's MIT-licensed, so closed-source and GPL projects can both use it.

| | |
|---|---|
| **What** | A library a 64-bit program links in to load a 32-bit Windows DLL and call it. It ships an x86-32 CPU (a translator to x86-64, with an interpreter beside it), guest memory, a PE loader, a built-in kernel32 and C runtime, and typed call bridges in both directions. |
| **Why** | A 64-bit process cannot load a 32-bit DLL, and some DLLs can never be rebuilt. [More below.](#why-it-was-needed) |
| **Who it's for** | Programs that moved to 64-bit and still need a 32-bit DLL: game engines with old mod DLLs, hosts with old plugins, tools that depend on a vendor's 32-bit library. [More below.](#what-can-use-it) |
| **Where it runs** | Windows x64 and Linux x64, built and tested in CI. Other 64-bit hosts interpret, and are untested. [More below.](#where-it-runs) |
| **When** | Started on 14 December 2026. The CPU, loader, Windows layer, exceptions, threads and translator are in. In 1.0 beta since 16 December (PR #44). [Status](#status-and-timeline) and [what is left](#what-is-left-to-do). |
| **How fast** | 1.1x to 1.5x slower than the same DLL run natively in a 32-bit process, from 33x to 68x for the interpreter it started as. [More below.](#performance) |

## Why it was needed

**Windows will not load a 32-bit DLL into a 64-bit process.** When a program moves to 64-bit, every DLL it loads has to move with it. For a DLL you have the source for, that is a rebuild. For the others there is nothing to rebuild: the source is lost, or was never yours, or the licence doesn't allow changes, or the author is gone.

That is the case bridge32 was written for. The first consumer is a 64-bit Windows build of Quake 2. Quake 2's game logic lives in a DLL, `gamex86.dll`, and the mods written for it since 1997 exist as 32-bit builds of that DLL, some with no source to be had. A 64-bit engine can either drop them or find a way to run them.

The usual ways to keep a 32-bit DLL alive each give something up:

* **Stay 32-bit.** The whole program keeps the 2 to 4 GiB address space and the 32-bit toolchain for the sake of one DLL.
* **A 32-bit helper process.** The DLL runs in a second process and every call becomes a message. That suits a DLL with a few coarse calls. It does not suit one that shares memory with its host: a game DLL and its engine read and write the same structures through pointers and call each other many times a frame, in both directions.
* **A compatibility layer such as Wine.** It runs whole programs on another operating system. It is not something a 64-bit Windows program embeds to load one DLL.

bridge32 takes a fourth way: run the 32-bit code inside the 64-bit process, on a CPU the library provides. The DLL's memory is a 4 GiB region of the host's address space, so the host reads and writes the guest's data directly, and calls cross in both directions through declared signatures. If you can recompile a DLL as 64-bit code, do that. bridge32 is for when you can't.

### Other projects, and the gap

Several open-source projects run Windows or x86 code somewhere it doesn't run natively. None of them is a small, permissively licensed library that a 64-bit program can embed to load and call a 32-bit Windows DLL.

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

bridge32 aims at the space between these: a C11 library with no dependencies, MIT-licensed, which a 64-bit host (Windows first) links in to load a 32-bit DLL and call it through declared signatures. None of the projects above contributed code. [THIRD_PARTY.md](THIRD_PARTY.md) lists which ones may be studied.

### Why not run the 32-bit code natively?

The Windows loader won't do it: a 64-bit Windows process cannot load a 32-bit DLL. The CPU can, though. An x86-64 processor runs 32-bit code inside a 64-bit process after a far call to a 32-bit code segment, and Wine's WoW64 mode and [wibo](https://github.com/decompals/wibo) work this way on Linux and macOS. bridge32 doesn't, for now, because nothing shows it working in a native 64-bit Windows process, which is the first host; because the guest's code, data and stack would have to sit at their real addresses below 4 GiB inside someone else's process; because every call between host and guest becomes a far call and a far return; and because it only helps x86-64 hosts. It remains an open question, not a closed one.

## What can use it

The library has nothing game-specific in it. Anything shaped like "a 64-bit host, a 32-bit DLL, and a C-style interface between them" is a candidate:

* **Game mods.** Engines of the Quake 2 era load game logic as a DLL and exchange tables of function pointers with it. A 64-bit port of such an engine can keep loading the mods that exist. This is the first use, and the code that bridges a particular game belongs in that game's own repository.
* **Plugins.** A host application that went 64-bit and has users with 32-bit plugins nobody will rebuild: import and export filters, codecs, effects, scripting extensions. The part of a plugin that computes fits; a plugin's own windows do not (see the limits below).
* **Vendor and legacy libraries.** A device protocol, a file format, a pricing or licensing calculation that exists only as a 32-bit DLL from a supplier that no longer ships updates.
* **Windows DLLs on Linux.** bridge32 brings its own kernel32 and C runtime, so a 64-bit Linux program or build pipeline can call a 32-bit Windows DLL with no Windows and no Wine installed.
* **Preservation and porting.** Running the original binary beside a rewrite and comparing results call by call. bridge32's own tests do this with eleven libraries, from zlib and Lua to SQLite and OpenSSL.

What makes a DLL a good fit today:

* **It imports from kernel32 and the C runtime** (msvcrt.dll and its relatives, or a statically linked CRT), plus the odd function from user32, winmm or advapi32. Anything bridge32 doesn't provide becomes a stub that stops the run with the function's name, and the host can supply any import itself.
* **Its interface is functions and data:** exports, function-pointer tables, callbacks, structs by pointer or by value, varargs.
* **Its code is integer, x87, MMX, SSE or SSE2.** The guest sees an SSE2-era Intel CPU, so code that picks a path by CPUID takes one of those.

What is not a fit:

* **Whole programs.** bridge32 loads DLLs into your process. To run a 32-bit `.exe`, use Wine or Windows' own WoW64.
* **DLLs that are mostly Windows:** windows and message loops, GDI, DirectX, COM. None of those are built in. Sockets come from an optional add-on, [`addons/winsock`](addons/winsock/README.md).
* **Code that needs several cores at once.** Guest threads work, but they take turns. Parallel execution is [planned](#what-is-left-to-do).
* **Hosts that need speed and are not x86-64.** ARM64 hosts interpret, at about 30x and up.

## Where it runs

* **Hosts:** Windows x64 (MSVC) and Linux x64 (GCC, Clang) are built and tested in CI on every push. Windows x64 with MinGW-w64 GCC 16 is built and tested by hand. Other 64-bit hosts are untested and use the interpreter.
* **Guests:** PE32 DLLs for x86, built by MSVC or MinGW. The real-world checks use both compilers.
* **The repository:**

| Path | What is there |
|---|---|
| `include/bridge32/bridge32.h` | The public API: memory, the CPU, the process, imports, typed calls and the calls host functions and modules use |
| `include/bridge32/win32.h` | The built-in Windows layer and the handles and events add-on modules share with it (included by `bridge32.h`) |
| `src/cpu` | The decoder, the interpreter, the translator (`jit.c`) and the software float core |
| `src/loader` | The PE loader, the process layer, the typed call bridge, the guest heap and threads |
| `src/win32` | The built-in kernel32, C runtime, exceptions and thread objects |
| `tests`, `tools` | Unit tests, hardware-recorded vectors, test DLLs, real-world checks, the benchmark and its scripts |
| [PERFORMANCE.md](PERFORMANCE.md) | Every performance step, how it was measured, and the plan |
| [TESTING.md](TESTING.md) | How the library is checked and how to run each check |
| [ROADMAP.md](ROADMAP.md) | What is done, in progress, planned and in the backlog |
| [CHANGES.md](CHANGES.md) | Every commit and pull request |
| [THIRD_PARTY.md](THIRD_PARTY.md) | What the project uses and consults, and the rules on borrowing code |

## Status and timeline

| When | What |
|---|---|
| 14 December 2026 | The repository, the build and CI, the hardware-checked test harness, the integer interpreter, guest memory and the PE loader (milestones 1 to 3) |
| 14 to 15 December | x87, MMX, SSE and SSE2; the typed call bridge; the built-in kernel32 and C runtime; structured and C++ exceptions. Unmodified zlib and Lua DLLs match native builds (milestones 4 and 5) |
| 15 December | The benchmark, and the change from an interpreter to a translator. Integer code goes from 33x to 1.2x of native |
| 15 December | Quake 2's first bring-up, in [quake2-modern](https://github.com/isnotnullable/quake2-modern) ([quake2-modern PR #65](https://github.com/isnotnullable/quake2-modern/pull/65)): the 64-bit build runs an unmodified 32-bit `gamex86.dll` and matches the native game frame for frame on three maps, at 2.6x to 3.1x the game code's cost (bridge32 at PR #17) |
| 15 to 16 December | Guest threads that take turns. The translator's later steps: every tracked figure under 2x on three machines |
| 16 December | An optimization pass toward 1.1x on every figure; the owner accepted where it ended for 1.0 |
| 16 December | **1.0 beta** (PR #44): the 1.0 test suite. Nine more libraries built as 32-bit DLLs (SQLite, libjpeg-turbo, libpng, Vorbis, LAME, ODE, Box2D, FreeType, OpenSSL's libcrypto) match native runs of the same files, and Quake 2's `baseq2`, `ctf`, `xatrix` and `rogue` game DLLs pass a smoke test |
| 17 December | The public API reviewed for 1.0, with what add-on modules need and clearer names (PRs #45 and #46); Winsock as the first optional add-on (PR #47) |
| 17 December | MMX in the translator (PR #48): libjpeg-turbo's compression and OpenSSL's AES-GCM and RSA go from 14x to 128x down to 1.2x to 1.4x, in line with the rest of the 1.0 test suite |
| Next | The 1.0 release candidate |
| Version 1.0 | The candidate as tested, then a cleanup and code style pass |
| After that | The rest of the Quake 2 work in the consumer's repository (milestones 6 and 7: moving it to the current bridge32, shipping the 64-bit build), and a smoke suite of real mods (milestone 8) |

### Feature status

What is ready to use today. Every pull request keeps this table current. Status is one of **ready** (implemented and tested), **partial** (usable, with the limits listed) or **planned** (not started).

| Feature | Status | Since | Notes |
|---|---|---|---|
| Guest memory (4 GiB space, page protections, precise faults) | ready | M2 | |
| Integer CPU (user-mode IA-32 integer ISA, 16-bit operand/address sizes, FS/GS bases) | ready | M2 | Checked against real Intel and AMD CPUs. The `lock` prefix is accepted and ignored: guest threads take turns, so every instruction is atomic already. Segment descriptor tables not modelled. |
| Host functions called from the guest (HLE traps) | ready | M3 | `b32_cpu_add_hle`, `b32_process_add_import`. Arguments are read by hand with `b32_hle_arg`. |
| Host-to-guest calls | ready | M3 | `b32_process_call` for plain integer calls; `b32_process_call_sig` for every signature type (see the typed call bridge). Calls nest inside host callbacks. |
| PE32 DLL loading | ready | M3 | Relocations, imports, delay-load imports, exports by name, ordinal and forwarder, static TLS, DllMain, dependencies via a callback. Missing imports stop the run with their name. No unloading (`DLL_PROCESS_DETACH`). Forwarders are tested with MinGW-built DLLs only. |
| x87 floating point | ready | M4 | Every x87 instruction, including `fsave`/`fxsave`, precision and rounding control, and exceptions (an unmasked one stops the run with `B32_EXIT_FPU` at the next x87 instruction, like `#MF`). Arithmetic is bit-exact with real CPUs. `fsin`, `fcos`, `fsincos`, `fptan`, `fpatan`, `f2xm1`, `fyl2x` and `fyl2xp1` run on the host's x87 on x86 hosts, in translated code and in the interpreter alike, so they give the host CPU's own answer; the software float core (`b32_cpu_set_soft_fp`, and hosts without an x87) agrees with real CPUs to about 50 bits. |
| MMX | ready | M4 | Shares the x87 registers as on real CPUs (`emms` included). Translated since PR #48: an MMX instruction runs as the host's own, on the guest's x87 state, which translated code keeps in the host's x87; `maskmovq` goes through its handler. |
| SSE and SSE2 | ready | M4 | All of SSE and SSE2 except SSE3 and later. MXCSR rounding, DAZ, FTZ and exception flags are exact; an unmasked exception stops the run with `B32_EXIT_SIMD` (like `#XM`), and misaligned 16-byte operands with `B32_EXIT_GP`. `rcpps`/`rsqrtps` differ between Intel and AMD: see the next row. |
| Vendor differences (`b32_cpu_set_fp_model`) | ready | M4 | Where Intel and AMD give different results, bridge32 follows the CPU it runs on by default; `B32_FPMODEL_INTEL` or `B32_FPMODEL_AMD` give one vendor's results on any host. Covers `rcpps`/`rcpss`/`rsqrtps`/`rsqrtss`, from tables recorded on real CPUs and checked on all 2^32 inputs against two Intel Xeon generations and AMD EPYC Zen 3, Zen 4 and Zen 5 (all agree within each vendor); non-x86 hosts default to Intel. CI checks each runner's CPU. Undefined flags and results elsewhere follow Intel. |
| msvcrt / kernel32 imports | partial | M5 | `b32_process_add_win32`: kernel32, msvcrt (also as msvcrtd, msvcr70, msvcr71 and crtdll), ntdll, user32, winmm and advapi32 basics, and random bytes for crypto libraries (`CryptGenRandom`, `BCryptGenRandom`, `RtlGenRandom`). Heaps, virtual memory, files confined to a host directory (with msvcrt's text mode, wide-character names, positioned reads and writes through an `OVERLAPPED`, locks that always succeed, delete on close), `printf`/`scanf` families, strings, time with host-supplied clocks, math with `_CI*` and `_ftol`, `_controlfp`, `setjmp`/`longjmp`, TLS, threads and the objects they wait for (see the threads row), `LoadLibraryA`/`GetProcAddress`. Not yet: `FreeLibrary` unloading, msvcrt's own C++ frame handler (`__CxxFrameHandler`; DLLs built with the static CRT bring theirs). Anything else becomes a stub that names itself. |
| Structured and C++ exceptions | ready | M5 | Guest faults (access violations, divide errors, illegal instructions, x87 and SSE errors) and `RaiseException` go to the handlers on the guest's `fs:[0]` chain with Windows' `EXCEPTION_RECORD` and `CONTEXT`. `RtlUnwind`, msvcrt's `_except_handler3` and unwind helpers, and `_CxxThrowException` are built in. Only frames inside the current host-to-guest call are searched: with no handler there, a fault ends the run as before, and an exception never unwinds through host code. Checked with an MSVC-built DLL (static CRT) using `__try`/`__except`, `__finally` and C++ `try`/`catch`. |
| Real-world DLL check | ready | M5 | Built from source by MinGW (msvcrt) and by MSVC (static CRT), run unmodified and compared with native builds of the same sources: zlib 1.3.1 (913 transcript lines) and Lua 5.4.7 (scripts covering arithmetic, strings, tables, coroutines and errors). The 1.0 test suite (PR #44) adds SQLite 3.55, libjpeg-turbo 3.2.1 with its SIMD code, libpng 1.6.59, libvorbis 1.3.7, LAME 3.100, ODE 0.16.6, Box2D 3.2.0, FreeType 2.14.3 and OpenSSL 3.5.10's libcrypto with its assembly, built by 32-bit MSVC; each DLL file's transcript through bridge32 must match the same file's native run byte for byte, on Windows and Linux, translated and interpreted. `b32_q2smoke` runs Quake 2 game DLLs. See [TESTING.md](TESTING.md). |
| Typed call bridge (signatures, floats, structs, varargs, callbacks both ways) | ready | M5 | Signature strings such as `"d(dfi)"` or `"i(p.)"`: int8 to int64, float, double, pointers and structs by value; cdecl, stdcall, thiscall and fastcall with MSVC's result rules. `b32_process_call_sig` calls the guest; `b32_process_add_import_sig` and `b32_process_make_callback` give the guest typed host functions. Varargs: `b32_process_format` formats with msvcrt.dll's rules. |
| Guest heap | ready | M5 | `b32_process_malloc`, `calloc`, `realloc`, `free`, `strdup`, and `b32_process_str` to read guest strings safely. Bookkeeping lives on the host. |
| Threads in the guest | partial | | Threads work, one at a time. `CreateThread`, `_beginthread(ex)`, `ExitThread`, events, mutexes, semaphores, critical sections, slim reader/writer locks, condition variables, `WaitForSingleObject`/`WaitForMultipleObjects`, `Sleep`, per-thread TLS (static and `TlsAlloc`), last error and `errno`, and `DLL_THREAD_ATTACH`/`DETACH`. A host can also call one process from several of its own threads (`b32_process_thread_attach`). Each thread has its own CPU state, stack and translated code, and the threads take turns, so they never run in parallel and code that needs two cores at once gains nothing. A process that never gets a second thread runs exactly as before, at the same speed. Not yet: suspending a running thread, named objects shared by name, APCs. True parallel threads are on the [roadmap](ROADMAP.md). |
| Performance | partial | | On x86-64 hosts a JIT translates integer, x87 and SSE code, and calls the built-in C runtime directly. Against the same 32-bit code run natively, integer code runs about 1.1x slower, x87 and SSE game-style frames 1.0x to 1.1x and Lua 1.4x, on a Linux machine with a recent Intel CPU; the interpreter, before any performance work, ran these 33x to 68x slower. On an older AMD desktop CPU (Zen+, Windows) the same DLL files give 1.15x for integer code, 1.05x and 1.2x for the frames, 1.1x for zlib and 1.5x for Lua. CI times the DLL files natively and through bridge32 on Windows (MSVC builds, AMD EPYC) in every run: 1.1x to 1.5x there. Other hosts interpret, with a software float core. The first target, at most 2x, is reached; the goal now is 1.1x. See [Performance](#performance) and [PERFORMANCE.md](PERFORMANCE.md). |
| Winsock (optional add-on) | partial | | [`addons/winsock`](addons/winsock/README.md), built with `-DBRIDGE32_WINSOCK=ON` and turned on per process with `b32_winsock_add`. The classic Winsock calls under `wsock32` and `ws2_32`, by name and ordinal, on the host's sockets, with 32-bit structs and Winsock's constants and error codes translated. Tested on loopback with a DLL built by MinGW and MSVC. Not yet: asynchronous and overlapped Winsock, `getaddrinfo`. Built only on the public API (`bridge32.h` and `win32.h`), outside the core. |
| Host platforms | partial | | Windows x64 (MSVC) and Linux x64 (GCC, Clang) are built and tested in CI. Windows x64 with MinGW-w64 GCC 16 is built and tested by hand, not in CI. Other 64-bit hosts are untested. |

## Performance

The question bridge32 has to answer is: how much slower does this 32-bit binary run through bridge32 than it would run natively in a 32-bit process? 1x would mean no cost at all.

| Machine | | Integer | Lua | Game frame, x87 | Game frame, SSE | zlib compress | zlib uncompress |
|---|---|---:|---:|---:|---:|---:|---:|
| Linux, Intel Xeon | Interpreter, before any performance work | 33x | 45x | 42x | 68x | | |
| | **Now** (#42) | **1.1x** | **1.4x** | **1.0x** | **1.0x** | | |
| Windows 11, Zen+ desktop | Earliest measured there (before #21) | 3.5x | 5.3x | 2.6x | 4.1x | 3.3x | 3.5x |
| | **Now** (#42) | **1.15x** | **1.5x** | **1.05x** | **1.2x** | **1.1x** | **1.05x** |
| Windows CI, AMD EPYC, MSVC-built DLLs | At #35, a single run | 1.2x | 1.5x | 1.3x | 1.3x | 1.1x | 1.1x |

In absolute terms on the Linux machine: the integer benchmark takes 8.4 ms natively, took 281 ms in the interpreter and takes 9.6 ms now. The Lua script went from 1660 ms to 51 ms (37 ms natively), and a 16-entity game frame from 105 µs to 2.5 µs (2.5 µs natively).

* **Integer** is CRC-32, an insertion sort and a hash over a buffer.
* **Lua** is an unmodified Lua 5.4.7 DLL running a script of recursive calls, string work, a table sort and math.
* **Game frame** stands in for server-side game code with 16 entities, compiled for the x87, as Quake 2-era mods were, and for SSE2. It is not a real Quake 2 frame. The real one has been measured once, in [quake2-modern](https://github.com/isnotnullable/quake2-modern) with its `gamebench` command: id's own `gamex86.dll` bridged ran at 2.6x to 3.1x the game code's native cost on base1, base2 and jail1 (about 0.2 ms a server frame), with bridge32 at PR #17, before most of the translator work ([quake2-modern PR #65](https://github.com/isnotnullable/quake2-modern/pull/65)). quake2-modern still fetches that commit.
* **zlib** is an unmodified zlib 1.3.1 DLL. The Linux machine has no 32-bit native reference for it.

**The 1.0 test suite** (PR #44) times nine more libraries the same way, each DLL file natively in a 32-bit process and through bridge32, on Windows CI (AMD EPYC, MSVC-built DLLs, one run, best of three; this is PR #48's run). Shared runners make single figures rough to about 0.1x.

| Workload | Native | bridge32 | Ratio |
|---|---:|---:|---:|
| SQLite: insert, index, query | 131 ms | 170 ms | 1.30x |
| libjpeg-turbo: decompress | 25 ms | 33 ms | 1.34x |
| libjpeg-turbo: compress at q85 | 11 ms | 14 ms | 1.19x (14x before PR #48) |
| libpng: encode RGBA at level 6 / decode | 88 / 15 ms | 110 / 22 ms | 1.25x / 1.51x |
| Vorbis: encode at q0.4 / decode | 133 / 22 ms | 166 / 27 ms | 1.25x / 1.26x |
| LAME: encode at 128 kbit/s / decode | 101 / 22 ms | 110 / 26 ms | 1.09x / 1.19x |
| ODE: 100 bodies, 300 steps | 88 ms | 119 ms | 1.36x |
| Box2D: a 30-row pyramid, 300 steps | 64 ms | 79 ms | 1.22x |
| FreeType: rendering at 5 sizes | 45 ms | 63 ms | 1.40x |
| OpenSSL: SHA-256 over 16 MB | 43 ms | 49 ms | 1.13x |
| OpenSSL: AES-128-GCM over 16 MB | 151 ms | 189 ms | 1.26x (67x before PR #48) |
| OpenSSL: 40 RSA-2048 signatures | 152 ms | 219 ms | 1.44x (128x before PR #48) |

All fifteen workloads land between 1.09x and 1.51x. Before PR #48 three of them were 14x to 128x, because the translator left MMX to the interpreter: libjpeg-turbo's SSE2 Huffman encoder keeps its bit buffer in MMX registers, and OpenSSL's 32-bit AES-GCM and big-number code use MMX on a CPU with SSE2 and no AES-NI, which is the CPU bridge32 reports.

Where the gains came from, in the order they were made:

1. **Float arithmetic on the host's float units** in place of the exact software core: the SSE frame went from 68x to 23x.
2. **A translator (JIT) from x86-32 to x86-64** for integer, SSE and x87 code, with direct calls into the built-in C runtime: 33x to 3.2x for integer code, and the frames to 3x to 4x.
3. **Less glue between guest instructions.** Guest memory is mapped with host page protection, so loads and stores need no check. Guest flags are the host's flags, guest registers live in host registers, and blocks jump straight to each other: integer code at 1.2x.
4. **Cheaper edges.** Calls to the C runtime and to host functions stay in translated code, and math functions no longer save the x87 state: the frames went from 2x to 1.2x and Lua from 2.5x to 1.6x.
5. **Jumps, returns and loops.** Jump tables, returns and indirect jumps find their target through tables of host code addresses, and a loop is translated as one unit: Lua at 1.4x, everything else at about 1.1x.
6. **The x87 state stays put across the embedder's functions,** as it already did across the C runtime's: the game frames, which call the host every few entities, went from 1.1x to 1.2x down to 1.0x to 1.1x.
7. **MMX in the translator,** on the host's own MMX unit: the 1.0 test suite's MMX code went from 14x to 128x down to 1.2x to 1.4x.

The first target was at most 2x, and every tracked figure is under it on all three machines. The owner's goal after that was 1.1x on every figure. The game frames reached it on the Linux machine, and the x87 frames on the older AMD CPU. For 1.0 the owner accepted the figures as they stand; what is left for Lua (1.4x to 1.5x) and integer code (1.15x) moves to the work on guest threads in parallel, after 1.0. [PERFORMANCE.md](PERFORMANCE.md) has the history step by step with every row measured on one machine, the method, the Windows measurements in full, what was tried and dropped, and the plan.

## What is left to do

In rough order. [ROADMAP.md](ROADMAP.md) has the full list.

* **The 1.0 release candidate.** Everything it waited for is in: the module API, the renames, the Winsock add-on and MMX in the translator (PR #48), which fixed the one major performance problem the 1.0 test suite showed. Then **version 1.0**, with performance as it stands: the owner accepted it.
* **After 1.0, a cleanup pass:** remove what nothing needs, make the code style consistent and write it down.
* **The real consumer.** Quake 2 bring-up happens in the game's own repository; its first version works ([quake2-modern PR #65](https://github.com/isnotnullable/quake2-modern/pull/65)), on bridge32 as of PR #17. Next there: moving to the current bridge32 and measuring the real server frame again. The library gets whatever that turns up, then a smoke suite of real mods.
* **Guest threads in parallel.** Today they take turns, which is correct for every DLL but uses one core. Running them at once needs real `lock` semantics in the interpreter and the translator, and locking throughout the memory map, the heap and the Windows layer. The rest of the 1.1x goal for Lua and integer code goes with this work.
* **Thread features not covered yet:** suspending a thread that is running, named events, mutexes and semaphores, APCs and alertable waits, fibers, thread priorities.
* **Gaps in the Windows layer:** unloading (`FreeLibrary`, `DLL_PROCESS_DETACH`), dynamic TLS for modules loaded later, and msvcrt's own C++ frame handler (DLLs built with the static CRT bring theirs).
* **After 1.0:** an ARM64 translator, ARM64 hosts in CI, and opt-in profiles of older CPUs (3DNow!, vendor-specific x87 behaviour).

## How it works

* **Guest memory** is a 4 GiB host reservation. A guest address `a` lives at `base + a`, so guest pointers stay plain 32-bit values. Pages are committed on demand, and guest permissions are kept in software, one flag byte per 4 KiB page, which the interpreter checks on every access. On Windows and Linux x86-64 hosts the same memory is mapped a second time with the guest's permissions as host page protection. Translated code reads and writes through that second view with no check, and a host fault there (caught by a vectored exception handler on Windows, a `SIGSEGV`/`SIGBUS` handler on Linux, both of which pass on faults that are not theirs) becomes the same precise guest fault. `BRIDGE32_FASTMEM=0` in the environment leaves the second view and the handlers out, and translated code then tests the flag bytes. Page 0 is never mapped.
* **The CPU** decodes guest code once into blocks of `b32_insn` records, each pointing at a specialised handler, and caches the blocks by address. On x86-64 hosts a JIT translates each block to host code. Integer, x87 and SSE instructions become the same host instructions with their operands mapped: the guest's integer registers, flags, `xmm` registers and x87 state live in the host's while translated code runs, and blocks jump straight to each other. Everything else is a call to the record's handler. Elsewhere, or with `b32_cpu_set_jit(cpu, 0)` or `BRIDGE32_JIT=0` in the environment, the handlers run as a threaded interpreter. A write to a page that holds translated code invalidates the cache, so code the guest patches is decoded again.
* **Flags** are evaluated lazily in the interpreter: arithmetic records its operands and the six status flags are worked out only when something reads them. In translated code the guest's status flags are the host's flags, and they are written to the lazy state only when a handler or the host may look.
* **Faults** (page faults, divide errors, invalid opcodes) stop the run with the guest state as it was before the faulting instruction, so the host can fix the cause and resume.
* **Host functions** are reached through a trap: `0F 3F` and a 32-bit index, an opcode no x86 CPU defines, followed by `ret` or `ret n`. The loader points each import the host provides at such a thunk. A host function can call back into the guest, to any depth.
* **Typed calls** cross between host and guest through signature strings such as `"d(dfi)"` (returns a double, takes a double, a float and an int). The bridge lays arguments out the way 32-bit MSVC code expects them and returns results in eax, edx:eax or st(0). A host function can be handed to the guest as a plain function pointer, and variadic functions get the guest address of their arguments, which `b32_process_format` turns into text with msvcrt's `printf` rules.
* **The Windows layer** (`b32_process_add_win32`) implements the kernel32 and C runtime functions DLLs of the msvcrt.dll era import, on top of the typed bridge and a guest heap whose bookkeeping lives on the host. Files are confined to one host directory, the guest sees it as `C:\bridge32`, writes can be held to one folder inside it and kept off program files (`write_dir`, `protect_programs`), and clocks and console output can come from the host for reproducible runs.
* **Threads** start when they are needed. A process has one thread until the guest calls `CreateThread` (or `_beginthread`), or a second host thread attaches. Until then nothing about threads runs: no locks, no checks in translated code. From then on every guest thread is a host thread with its own `b32_cpu` (registers and translated code), guest stack, TEB and TLS blocks, and one thread at a time holds the process. It gives the process up when it waits (`Sleep`, `WaitForSingleObject`, a critical section another thread holds), when its time slice of about two million guest instructions ends and another thread wants to run, and when its call returns to the host. Because only the holder runs guest code or the library's own code, guest memory, the heap and the Windows layer need no locks of their own, and every guest instruction is atomic whether or not it has a `lock` prefix. The price is that guest threads never run in parallel.
* **Host functions act like Windows functions.** A host function the guest called can set the guest thread's last-error value (`b32_process_set_last_error`, what `GetLastError` and `WSAGetLastError` return), read and write guest memory with the access check the real function makes (`b32_process_read`, `b32_process_read_u32`, ...; a bad pointer raises a guest page fault the guest's `__try` sees), end the run with a reason (`b32_process_request_exit`, `b32_process_set_error_text`) and write to the host's log (`b32_process_log`). An add-on module (Winsock, say) can put its objects in the Windows layer's handle table and make events the guest waits on (`b32_win32_handle_new`, `b32_win32_event_new`), and free its state when the process ends (`b32_process_on_destroy`). So a module can be written against the public headers alone.
* **The loader** maps a PE32 DLL from memory: sections and protections, base relocations, imports and delay-load imports (bound at load time), forwarded exports, static TLS and `DllMain`. Dependencies the host doesn't provide are asked for through a callback. An import nobody provides becomes a stub that stops the run with its name, so a missing API shows up as a clear error instead of a crash.

The interpreter stays as the reference every instruction is defined by and checked against real CPUs with, as the fallback on hosts without a translator, and as the slow path for instructions the translator does not handle inline. Why the main path became a translator is in [PERFORMANCE.md](PERFORMANCE.md#why-a-translator-and-not-an-interpreter).

## What it costs the host

* **x86-64 hosts only, for speed.** An ARM64 backend is on the roadmap for after 1.0.
* **Host fault handlers.** On Windows and Linux x86-64, bridge32 installs a vectored exception handler (Windows) or `SIGSEGV` and `SIGBUS` handlers (Linux) the first time a JIT is created, and reserves a second 4 GiB of address space per guest, with 256 MiB more at either end (reserved, never committed). The handlers act only on faults from translated code and pass every other fault on to whatever was installed before. A host that cannot have that sets `BRIDGE32_FASTMEM=0`, at a cost in speed. The JIT also reserves 8 GiB of address space per CPU for the shadow of the guest's jump tables (a few pages of it are ever committed); `BRIDGE32_JIT_SHADOW=0` does without it. Since #36 it reserves another 32 GiB per CPU for the eip map, through which returns and indirect jumps find their target (a host page of it is committed for every 512 guest code addresses that are returned or jumped to); `BRIDGE32_JIT_EIPMAP=0` does without that. Both show as virtual size only. `BRIDGE32_JIT_UNITS=0` makes the JIT translate one block at a time, as before #35, which is what a caller needs who runs single blocks with a budget of 1.
* **Self-modifying code is handled but not free.** A write to a page that holds translated code throws those blocks away, and they are translated again.
* **Float results follow the host CPU in translated code.** x87 and SSE instructions run on the host's own units, so where CPUs differ (transcendentals, `rcpps`/`rsqrtps`) the guest gets this CPU's answer. `b32_cpu_set_soft_fp` sends float instructions back to the exact software core, which gives the same results on any host.

## Building

You need CMake 3.16 or newer and a C11 compiler: MSVC 2019 or newer, GCC or Clang. The host must be 64-bit.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

On Linux or macOS, leave out `-A x64` and `--config` / `-C`.

The build pins what the compiler and CPU really do where the C standard says "undefined", so the optimizer cannot assume it never happens and delete code on that account: on GCC and Clang `-fwrapv` and `-fwrapv-pointer` (signed and pointer overflow wrap), `-fno-strict-aliasing` (pointer casts and union punning read the bytes), `-fno-delete-null-pointer-checks` and `-fno-finite-loops`, plus `-fno-strict-overflow` on GCC; MSVC already does no type-based alias analysis and keeps null checks, but its optimizer may assume signed overflow can't happen, and the only switch against that is undocumented (`/d2UndefIntOverflow-`, earlier `/d2SSAOptimizerUndefinedIntOverflow-`): the build tries both, and the Visual Studio 2022 in CI rejects both, so MSVC builds get neither. Each flag is checked first and left out if the compiler lacks it. The guest test DLLs (`tests/dll`, `tests/bench/dll`, `tests/realworld`) keep their compilers' defaults: they stand in for third-party code. Measured on Linux x64 (4-core Xeon, five runs each): `b32_bench` with the JIT moved +0.9% (GCC 13) and -2.7% (Clang 18) in total, within noise; interpreter only, -1.3% (GCC) and +3.7% (Clang, mostly its x87 frames).

Optional add-ons are off by default: `-DBRIDGE32_WINSOCK=ON` builds the [Winsock add-on](addons/winsock/README.md) and its test.

`ctest` runs the unit tests and the hardware-recorded instruction vectors in every mode. The checks that need a 32-bit compiler or a real DLL (instructions against the CPU you run on, the loader on DLLs built from source, zlib, Lua and exceptions) are described in [TESTING.md](TESTING.md).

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
    puts(b32_process_error_text(p));

uint32_t args[2] = { 2, 3 }, ret;
if (b32_process_call(p, b32_module_export(mod, "add"), B32_CC_CDECL, args, 2, &ret, NULL) != B32_EXIT_NONE)
    puts(b32_process_error_text(p));
b32_process_destroy(p);
```

Typed calls in both directions, with a host function the guest can call through a pointer:

```c
/* void (*print)(const char *fmt, ...), for the guest to call */
static void host_print(b32_process *p, void *user, const b32_val *args, b32_val *ret)
{
    char text[1024];
    b32_process_format(p, text, sizeof text, args[0].p, args[1].p);  /* fmt, first variadic argument */
    fputs(text, stdout);
}

uint32_t print_fn = b32_process_make_callback(p, B32_CC_CDECL, "v(p.)", host_print, NULL);

/* double scale(double x, float k, int n), exported by the DLL */
b32_val a[3], r;
a[0].d = 1.5; a[1].f = 2.0f; a[2].i = 3;
if (b32_process_call_sig(p, b32_module_export(mod, "scale"), B32_CC_CDECL, "d(dfi)", a, &r, NULL) == B32_EXIT_NONE)
    printf("%g\n", r.d);
```

With the built-in kernel32 and C runtime, a DLL needs no host imports at all. Register them before loading; host imports registered afterwards override them:

```c
b32_win32_config cfg = { 0 };
cfg.root = "game";                  /* the only host directory the guest can touch */
cfg.write_dir = "mymod";            /* optional: writes only under game/mymod */
cfg.protect_programs = 1;           /* optional: never write .exe, .dll, .so, ... */
cfg.command_line = "game.exe";
b32_process_add_win32(p, &cfg);
b32_process_load(p, "mod.dll", dll_bytes, dll_size, 0, &mod);
```

A host function that behaves like a Windows one: it reads a guest structure, faulting like the real function on a bad pointer, and reports failure through the guest's last-error value:

```c
/* int connect(SOCKET s, const struct sockaddr *name, int namelen) */
static void my_connect(b32_process *p, void *user, const b32_val *args, b32_val *ret)
{
    uint8_t sa[16];
    if (b32_process_read(p, args[1].p, sa, sizeof sa) != B32_OK)
        return;                               /* the guest faults, as on Windows */
    /* ... */
    b32_process_set_last_error(p, 10061);     /* WSAECONNREFUSED */
    ret->i = -1;                              /* SOCKET_ERROR */
}

b32_process_add_import_sig(p, "ws2_32.dll", "connect", B32_CC_STDCALL, "i(upi)", my_connect, NULL);
```

Names from before 1.0 (`B32_CDECL`, `b32_hle_fn`, `b32_bridge_fn`, `b32_format`, `b32_process_last_error`, `b32_process_host_callback`, `b32_process_threaded`) still work as aliases; define `BRIDGE32_NO_DEPRECATED` to leave them out.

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
