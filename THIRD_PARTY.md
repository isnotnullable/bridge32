# Third-party material

bridge32 contains no third-party source code. This file lists every outside piece the project uses or has consulted, with its licence. Check a licence again before adding anything from it.

## Shipped in the library

Nothing. The library depends only on the C standard library (including libm, for the x87 transcendentals) and the host OS: memory from `VirtualAlloc` on Windows and `mmap` elsewhere, threads and locks from Win32 or pthreads, and for the JIT's view of guest memory a vectored exception handler on Windows and `SIGSEGV`/`SIGBUS` handlers on Linux. On Windows the JIT also registers its code with `RtlAddFunctionTable`.

## Used to build or test (not shipped)

| What | Used for | Licence |
|---|---|---|
| CMake | build system | BSD-3-Clause |
| Python 3 | the scripts in `tools/` (generated test programs and tables, and the performance history); not needed to build | PSF-2.0 |
| NASM | assembling the unit-test guest programs into `tests/unit/progs.h` (only when they change) | BSD-2-Clause |
| MinGW-w64 (GCC, binutils) | building the test DLLs in `tests/dll` on Linux (only the `kernel32` import library is linked in, no runtime), and the benchmark, zlib and Lua DLLs against msvcrt. The built DLLs are not committed | GCC: GPL-3.0 with the runtime library exception; binutils: GPL-3.0; mingw-w64 import libraries: ZPL-2.1 and public domain |
| MSVC | building the test DLLs on Windows; no Microsoft runtime is linked into them | Microsoft licence |
| zlib 1.3.1 | the real-world DLL check (`tests/realworld/zlibtest.c`). CI clones it at the `v1.3.1` tag and builds it as a 32-bit DLL and natively; none of it is committed | zlib licence |
| Lua 5.4.7 | the real-world DLL check (`tests/realworld/luatest.c`). CI clones it at the `v5.4.7` tag and builds it as a 32-bit DLL and natively; none of it is committed | MIT |
| The 1.0 test suite's libraries | the suite in `tests/realworld/rc`. `tests/realworld/rc/fetch.sh` fetches each at a pinned release, CI builds it into a 32-bit DLL with a driver of this project's own, and none of it is committed: SQLite 3.55.0 (public domain), libjpeg-turbo 3.2.1 (IJG and BSD-3-Clause), libpng 1.6.59 (libpng licence), libogg 1.3.6 and libvorbis 1.3.7 (BSD-3-Clause), LAME 3.100 (LGPL-2.0), ODE 0.16.6 (BSD-3-Clause, or LGPL-2.1), Box2D 3.2.0 (MIT), FreeType 2.14.3 (FreeType licence, or GPL-2.0), OpenSSL 3.5.10 (Apache-2.0) | as listed |
| DejaVu Sans 2.37 | the font the FreeType driver renders; fetched, never committed | Bitstream Vera and DejaVu licence |
| Strawberry Perl, NASM | building OpenSSL and libjpeg-turbo's assembly in CI | Perl: Artistic or GPL; NASM: BSD-2-Clause |
| Quake 2 game DLLs | `b32_q2smoke` reads them from an installed copy of the game, by hand; never committed or fetched | id Software's licence |
| MSVC C++ compiler | building the exception test DLL `tests/realworld/eh` (guest test input; the library is C) | Microsoft licence |
| GitHub Actions `actions/checkout` | CI | MIT |

## Documentation consulted

The instruction semantics are written from vendor documentation:

* Intel 64 and IA-32 Architectures Software Developer's Manual, volumes 1-3
* AMD64 Architecture Programmer's Manual, volumes 1-3

The Winsock add-on (`addons/winsock`) is written from Microsoft's Winsock documentation: the function reference, the constants and struct layouts of `winsock.h` and `winsock2.h` as documented, and the ordinals of `wsock32.dll` and `ws2_32.dll`.

The Windows layer (`src/win32`) is written from Microsoft's documentation of the kernel32 and C runtime functions it implements, including the msvcrt specifics it describes (text mode, `_snprintf` truncation, the `_controlfp` bits). Exception dispatch (`src/win32/seh.c`) follows Microsoft's documentation of `EXCEPTION_RECORD`, `CONTEXT`, `RaiseException` and `RtlUnwind`, and the published descriptions of the frame layout MSVC's `_except_handler3` uses.

The JIT (`src/cpu/jit.c`) emits x86-64 code from the instruction encodings in the Intel SDM, volume 2, and follows Microsoft's x64 calling convention and unwind-data documentation (`UNWIND_INFO`, `RtlAddFunctionTable`). The x87 state it hands to the host's x87 uses the `fnsave`/`frstor` memory layout from the SDM, volume 1, chapter 8. Its design is the project's own; no other emulator's or JIT's code was read for it.

The PE loader is written from Microsoft's PE/COFF specification (the "PE Format" page of the Windows documentation). The few TEB and PEB fields it fills in (the `NT_TIB` header, the TLS array pointer and the image base) follow Microsoft's published documentation.

The `printf` formatting rules (`b32_format`) follow Microsoft's documentation of the msvcrt format specification, and how msvcrt spells infinities and NaNs in its output.

`src/cpu/approx_tables.h` holds `rcpps`/`rsqrtps` results recorded by running this project's own `b32_approxdump` on Intel and AMD CPUs. It is measured data, not code.

`tests/insn/vectors/golden.b32v` was recorded by running this project's own generated test cases on a real x86 CPU. It contains no third-party data.

## Policy

* Studying and borrowing from these is fine (MIT, ISC or similar, checked per use): box86/box64 (MIT), FEX-Emu (MIT), Blink (ISC), DynamoRIO (BSD), wibo (MIT; its own sources only, not the LGPL Wine C runtime DLLs it can embed), N64Recomp (MIT), XenonRecomp (MIT), Zydis (MIT), iced-x86 (MIT), Agner Fog's tables.
* Never copy, translate or port code from GPL, LGPL or AGPL projects: Unicorn, QEMU, Wine, Bochs, DOSBox, Hangover, loadlibrary, Qiling, winevdm, rev.ng, McSema, or Quake 2 itself. Intel Pin is proprietary and equally off limits. Reading them for general understanding is fine; transcribing them is not.
* No game data, third-party binaries or copyrighted test DLLs go into the repository. Tests that need a real DLL read it from a path on the developer's machine.
