# bridge32

> [!WARNING]
> **Work in progress.** bridge32 can load a DLL and run its integer, x87, MMX and SSE code, and the host and guest can call each other with typed signatures. There is no Windows API layer yet (kernel32 and the C runtime come next), so a real DLL runs only if the host provides every function it imports. The API will change without notice, and nothing here is ready for production use.

bridge32 is a small C11 library that loads and runs 32-bit x86 Windows DLLs inside a 64-bit host process. The host and the guest code call each other through declared function signatures. It's MIT-licensed, so closed-source and GPL projects can both use it.

The first consumer is a 64-bit Windows build of Quake 2 that needs to keep loading existing 32-bit `gamex86.dll` mods. The library itself has nothing game-specific in it: it ships a CPU core, guest memory, a PE loader, Win32/CRT import emulation and the call bridges. Code that bridges a particular game belongs in that game's own repository.

> **Status:** milestones 1 to 3 are done: the integer interpreter, guest memory, the hardware-checked test harness and the PE loader. Milestone 4 (x87, MMX, SSE and SSE2) is done too. Milestone 5 is under way: the typed call bridge is ready, and the kernel32/CRT import layer is next. See [ROADMAP.md](ROADMAP.md).

## Feature status

What is ready to use today. Every pull request keeps this table current. Status is one of **ready** (implemented and tested), **partial** (usable, with the limits listed) or **planned** (not started).

| Feature | Status | Since | Notes |
|---|---|---|---|
| Guest memory (4 GiB space, page protections, precise faults) | ready | M2 | |
| Integer CPU (user-mode IA-32 integer ISA, 16-bit operand/address sizes, FS/GS bases) | ready | M2 | Checked against real Intel and AMD CPUs. No `lock` semantics across threads; segment descriptor tables not modelled. |
| Host functions called from the guest (HLE traps) | ready | M3 | `b32_cpu_add_hle`, `b32_process_add_import`. Arguments are read by hand with `b32_hle_arg`. |
| Host-to-guest calls | ready | M3 | `b32_process_call` for plain integer calls; `b32_process_call_sig` for every signature type (see the typed call bridge). Calls nest inside host callbacks. |
| PE32 DLL loading | ready | M3 | Relocations, imports, delay-load imports, exports by name, ordinal and forwarder, static TLS, DllMain, dependencies via a callback. Missing imports stop the run with their name. No unloading (`DLL_PROCESS_DETACH`). Forwarders are tested with MinGW-built DLLs only. |
| x87 floating point | ready | M4 | Every x87 instruction, including `fsave`/`fxsave`, precision and rounding control, and exceptions (an unmasked one stops the run with `B32_EXIT_FPU` at the next x87 instruction, like `#MF`). Arithmetic is bit-exact with real CPUs; `fsin`, `fcos`, `fptan`, `fpatan`, `f2xm1`, `fyl2x` and `fyl2xp1` agree to about 50 bits. |
| MMX | ready | M4 | Shares the x87 registers as on real CPUs (`emms` included). |
| SSE and SSE2 | ready | M4 | All of SSE and SSE2 except SSE3 and later. MXCSR rounding, DAZ, FTZ and exception flags are exact; an unmasked exception stops the run with `B32_EXIT_SIMD` (like `#XM`), and misaligned 16-byte operands with `B32_EXIT_GP`. `rcpps`/`rsqrtps` differ between Intel and AMD: see the next row. |
| Vendor differences (`b32_cpu_set_fp_model`) | ready | M4 | Where Intel and AMD give different results, bridge32 follows the CPU it runs on by default; `B32_FPMODEL_INTEL` or `B32_FPMODEL_AMD` give one vendor's results on any host. Covers `rcpps`/`rcpss`/`rsqrtps`/`rsqrtss`, from tables recorded on real CPUs and checked on all 2^32 inputs against two Intel Xeon generations and AMD EPYC Zen 3, Zen 4 and Zen 5 (all agree within each vendor); non-x86 hosts default to Intel. CI checks each runner's CPU. Undefined flags and results elsewhere follow Intel. |
| msvcrt / kernel32 imports | planned | M5 | Until then the host must provide every import itself. |
| Typed call bridge (signatures, floats, structs, varargs, callbacks both ways) | ready | M5 | Signature strings such as `"d(dfi)"` or `"i(p.)"`: int8 to int64, float, double, pointers and structs by value; cdecl, stdcall, thiscall and fastcall with MSVC's result rules. `b32_process_call_sig` calls the guest; `b32_process_add_import_sig` and `b32_process_host_callback` give the guest typed host functions. Varargs: `b32_format` formats with msvcrt.dll's rules. |
| Guest heap | ready | M5 | `b32_process_malloc`, `calloc`, `realloc`, `free`, `strdup`, and `b32_process_str` to read guest strings safely. Bookkeeping lives on the host. |
| Threads in the guest | planned | | Guests are single-threaded. |
| JIT | planned | M8+ | Interpreter only: about 345 million guest instructions per second on a 2.3 GHz Xeon. |
| Host platforms | partial | | Windows x64 (MSVC) and Linux x64 (GCC, Clang) are built and tested in CI. Other 64-bit hosts are untested. |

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

bridge32 aims at the space between these: a C11 library with no dependencies, MIT-licensed, which a 64-bit host (Windows first) links in to load a 32-bit DLL and call it through declared signatures. It's fast enough for game code, because the interpreter is cached and a JIT can be added later, and the hardware-differential tests check it against real CPUs. None of the projects above contributed code. THIRD_PARTY.md lists which ones may be studied.

## How it works

* **Guest memory** is a 4 GiB host reservation. A guest address `a` lives at `base + a`, so guest pointers stay plain 32-bit values. Pages are committed on demand, and guest permissions are checked in software, one flag byte per 4 KiB page. That makes faults precise and portable, with no host signal handlers. Page 0 is never mapped.
* **The CPU** is a cached threaded interpreter. Guest code is decoded once into blocks of `b32_insn` records, each pointing at a specialised handler. Blocks are cached by address and chained to their successors. A write to a page that holds translated code invalidates the cache, so code the guest patches is decoded again. The decoded records are meant to feed a JIT later.
* **Flags** are evaluated lazily. Arithmetic records its operands and the six status flags are worked out only when something reads them.
* **Faults** (page faults, divide errors, invalid opcodes) stop the run with the guest state as it was before the faulting instruction, so the host can fix the cause and resume.
* **Host functions** are reached through a trap: `0F 3F` and a 32-bit index, an opcode no x86 CPU defines, followed by `ret` or `ret n`. The loader points each import the host provides at such a thunk. A host function can call back into the guest, to any depth.
* **Typed calls** cross between host and guest through signature strings such as `"d(dfi)"` (returns a double, takes a double, a float and an int). The bridge lays arguments out the way 32-bit MSVC code expects them and returns results in eax, edx:eax or st(0). A host function can be handed to the guest as a plain function pointer, and variadic functions get the guest address of their arguments, which `b32_format` turns into text with msvcrt's `printf` rules.
* **The loader** maps a PE32 DLL from memory: sections and protections, base relocations, imports and delay-load imports (bound at load time), forwarded exports, static TLS and `DllMain`. Dependencies the host doesn't provide are asked for through a callback. An import nobody provides becomes a stub that stops the run with its name, so a missing API shows up as a clear error instead of a crash.

## Building

You need CMake 3.16 or newer and a C11 compiler: MSVC 2019 or newer, GCC or Clang. The host must be 64-bit.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

On Linux or macOS, leave out `-A x64` and `--config` / `-C`.

## Testing against real hardware

`tests/insn` holds a differential test harness. `b32_refgen` is a 32-bit program that generates random single-instruction cases and runs each one on the real CPU. It sets the trap flag right in front of the instruction and records the full register, flag and memory state the trap handler sees, and for x87 and SSE cases the whole `fxsave` image as well. `b32_insntest` replays the recorded cases through the emulator and compares the results. Flags and x87 condition codes that the Intel and AMD manuals leave undefined are excluded case by case, and the transcendental x87 results are compared to about 50 bits.

```powershell
# 32-bit reference generator (runs on any x64 Windows)
cmake -S . -B build32 -A Win32 -DBRIDGE32_REFGEN_ONLY=ON
cmake --build build32 --config Release
.\build32\Release\b32_refgen.exe -per 128 -o live.b32v
.\build\tests\Release\b32_insntest.exe live.b32v
```

On Linux, build the generator with `CFLAGS=-m32` (this needs `gcc-multilib`). `tests/insn/vectors/golden.b32v` is a checked-in set recorded on real hardware, so hosts that can't run 32-bit code still get checked. CI records a fresh set on each runner's own CPU on every push.

The unit tests (`b32_unit`) cover what single instructions can't: loops, recursion, long `rep` runs, segment bases, faults and restarts, self-modifying code, the run loop's exits, HLE calls and the loader (on images built byte by byte). Their guest programs are NASM sources in `tests/unit/progs`, assembled into the committed `tests/unit/progs.h` by `tools/mkprogs.py`.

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
