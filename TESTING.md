# Testing

How bridge32 is checked, and how to run each check yourself. A plain build and `ctest` (see [Building](README.md#building)) runs the unit tests and the checked-in hardware vectors in every mode and needs nothing else. The other checks need a 32-bit compiler, or a DLL built from source, and are separate steps. CI runs all of them on every push; the commands it uses are in [.github/workflows/ci.yml](.github/workflows/ci.yml).

| Check | Program | What it needs | In CI |
|---|---|---|---|
| Unit tests: loops, faults, self-modifying code, the loader on hand-built images, the typed bridge, the Windows layer | `b32_unit` | nothing | Linux (GCC, Clang, ASan and UBSan), Windows (MSVC) |
| Single instructions against real CPUs, from the checked-in vectors | `b32_insntest` with `golden.b32v` | nothing | the same jobs, in four modes |
| Single instructions against the CPU the test runs on | `b32_refgen`, then `b32_insntest` | a 32-bit compiler | Linux (Intel Xeon), Windows (AMD EPYC) |
| The `rcpps`/`rsqrtps` tables against this CPU | `b32_approxdump -check` | an x86-64 host | Linux, Windows |
| The software 80-bit float core against the host's x87 | `b32_f80test` | an x86-64 host with GCC or Clang | with the unit tests |
| The translator against the interpreter on random programs | `b32_jitdiff` | an x86-64 host | with the unit tests |
| The loader and threads on DLLs built from source | `b32_dlltest`, `b32_threadtest` | MinGW i686 or 32-bit MSVC | Linux, Windows |
| zlib 1.3.1 and Lua 5.4.7 DLLs against native builds | `b32_zlibtest`, `b32_luatest` | the DLLs and the sources | MinGW (msvcrt) and MSVC (static CRT) |
| Structured and C++ exceptions | `b32_ehtest` | 32-bit MSVC | Windows |
| The benchmark, and on Windows the DLL files timed natively | `b32_bench`, `b32_bench_native32`, `b32_bench_native32_dll` | the DLLs above | the two real-world jobs; see [PERFORMANCE.md](PERFORMANCE.md) |

## Against real hardware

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

## The loader on real DLLs

`tests/dll` builds two small test DLLs from source, with no C runtime. It needs a 32-bit Windows compiler, so it's a separate CMake project. `b32_dlltest` then loads them.

```powershell
cmake -S tests/dll -B build-dll -A Win32
cmake --build build-dll --config Release
cmake -S . -B build -A x64 "-DBRIDGE32_TEST_DLL_DIR=$PWD/build-dll/out"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

On Linux, install `gcc-mingw-w64-i686` and configure `tests/dll` with `-DCMAKE_TOOLCHAIN_FILE=tests/dll/toolchain-mingw32.cmake` instead of `-A Win32`.

## Real-world DLLs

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
