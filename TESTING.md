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
| The 1.0 test suite: SQLite, libjpeg-turbo, libpng, Vorbis, LAME, ODE, Box2D, FreeType and OpenSSL's libcrypto, against the same DLL files loaded natively | `b32_rctest`, `b32_rc_native32` | 32-bit MSVC, NASM and Perl (for OpenSSL) | built and run natively on Windows; run through bridge32 there and on Linux |
| Quake 2 game DLLs (`gamex86.dll`) | `b32_q2smoke` | the game's DLL files | no: run by hand on a Windows machine with Quake 2 installed |
| The benchmark, and on Windows the DLL files timed natively | `b32_bench`, `b32_bench_native32`, `b32_bench_native32_dll` | the DLLs above | the two real-world jobs; see [PERFORMANCE.md](PERFORMANCE.md) |

## Against real hardware

`tests/insn` holds a differential test harness. `b32_refgen` is a 32-bit program that generates random single-instruction cases and runs each one on the real CPU. It sets the trap flag right in front of the instruction and records the full register, flag and memory state the trap handler sees, and for x87 and SSE cases the whole `fxsave` image as well. `b32_insntest` replays the recorded cases through the emulator and compares the results. Flags and x87 condition codes that the Intel and AMD manuals leave undefined are excluded case by case, and the transcendental x87 results are compared to about 50 bits.

Those cases check each instruction on its own. `tests/jitdiff` checks what the JIT does across instructions. `b32_jitdiff` generates random programs of up to 40 instructions, with conditional jumps, flag reads, memory accesses, x87, MMX and SSE code, and loads that fault mid-block. It runs each program through the interpreter and through the JIT, and the two must end in the same state: exit, registers, flags, memory and the FXSAVE image. `-x HEX` reruns one program from a failure report.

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

## The 1.0 test suite

`tests/realworld/rc` builds nine libraries from their own release sources as 32-bit DLLs, each with a small driver of this project's own (`sqlite.c`, `jpeg.c`, `png.c`, `vorbis.c`, `lame.c`, `ode.c`, `box2d.c`, `freetype.c`, `crypto.c`). Every driver exports the same four functions: `rc_test` writes a transcript of results and checksums, and `rc_bench_count`, `rc_bench_name` and `rc_bench` run timed workloads. The libraries are statically linked into their DLL with the static CRT, so each DLL needs only the built-in Windows layer.

| DLL | Library | Transcript covers | Timed workloads |
|---|---|---|---|
| `rc_sqlite` | SQLite 3.55.0 (amalgamation) | SQL over an in-memory database and a file database with a rollback journal, through the Windows VFS (`CreateFileW`, `LockFileEx`, reads at offsets, `DeleteFileW`) | insert, index and query |
| `rc_jpeg` | libjpeg-turbo 3.2.1 with its SIMD code | compression and decompression across qualities, subsamplings, progressive and arithmetic coding, the DCT methods and scaling, and a corrupt stream (errors are a `longjmp`) | compress at q85, decompress |
| `rc_png` | libpng 1.6.59 with zlib 1.3.1 | encoding and decoding across colour types, bit depths, interlacing, filters and levels, the read transforms, the simplified API, and a damaged CRC | encode RGBA at level 6, decode |
| `rc_vorbis` | libvorbis 1.3.7 with libogg 1.3.6 | a synthetic signal encoded at several qualities and channel counts, decoded with vorbisfile, seeking included | encode at q0.4, decode |
| `rc_lame` | LAME 3.100 with its MP3 decoder | constant and variable bit rates, mono and stereo, several sample rates, decoded with LAME's own decoder | encode at 128 kbit/s, decode |
| `rc_ode` | ODE 0.16.6 (double precision) | boxes, spheres, capsules and cylinders with hinge and ball joints, by both solvers; positions bit for bit | 100 bodies for 300 steps |
| `rc_box2d` | Box2D 3.2.0 | a pyramid, a pile of mixed shapes, a joint chain and ray casts; positions and rotations bit for bit | a pyramid of 30 rows for 300 steps |
| `rc_freetype` | FreeType 2.14.3 with DejaVu Sans 2.37 | rendering at several sizes with the bytecode hinter, the auto-hinter and none, in grey and mono; outlines, kerning, transforms | rendering at 5 sizes |
| `rc_crypto` | OpenSSL 3.5.10's libcrypto with its assembly | digests, MACs, key derivation, ciphers with AEAD, RSA, ECDSA, Ed25519 and X25519, big numbers, the random generator | SHA-256, AES-128-GCM, RSA-2048 signing |

The library sources are never committed: `tests/realworld/rc/fetch.sh DIR` fetches the pinned releases (and checks the LAME and font archives' SHA-256). Where a library picks code paths by CPUID, the native run is pinned to the same CPU features bridge32 reports (SSE2 and nothing later), so both runs execute the same code: `b32_rc_native32` sets `OPENSSL_ia32cap` and `JSIMD_FORCESSE2`, and the Box2D driver asks for its SSE2 path.

```powershell
bash tests/realworld/rc/fetch.sh rc-src
# OpenSSL first, from an x86 Developer prompt: perl Configure VC-WIN32 no-shared no-tests no-docs no-apps --prefix=%CD%\openssl-x86 --libdir=lib, then nmake build_libs install_dev
cmake -S tests/realworld/rc -B build-rc -A Win32 -DRC_SQLITE=rc-src/sqlite -DRC_ZLIB=rc-src/zlib -DRC_PNG=rc-src/png -DRC_JPEG=rc-src/jpeg `
  -DRC_OGG=rc-src/ogg -DRC_VORBIS=rc-src/vorbis -DRC_LAME=rc-src/lame -DRC_ODE=rc-src/ode -DRC_BOX2D=rc-src/box2d `
  -DRC_FREETYPE=rc-src/freetype -DRC_OPENSSL=openssl-x86
cmake --build build-rc --config Release
cmake -S tests/realworld/rc_native32 -B build-rc-native32 -A Win32
cmake --build build-rc-native32 --config Release
./build-rc-native32/Release/b32_rc_native32.exe --save rc-native --bench build-rc/out/rc_sqlite.dll "build-rc/out/rc_freetype.dll@rc-src/DejaVuSans.ttf" ...
cmake -S . -B build -A x64 -DBRIDGE32_RC_DIR=build-rc/out -DBRIDGE32_RC_EXPECT=rc-native -DBRIDGE32_RC_FONT=rc-src/DejaVuSans.ttf
cmake --build build --config Release --target b32_rctest
ctest --test-dir build -C Release -R "^rc_" --output-on-failure
./build/tests/Release/b32_rctest.exe --bench --native rc-native build-rc/out/rc_sqlite.dll ...
```

`b32_rc_native32 --save DIR` writes each DLL's transcript to `DIR/NAME.txt` and, with `--bench`, the best of three timings to `DIR/times.txt`. `b32_rctest` loads each DLL into a fresh process, compares its transcript byte for byte with the native one (`--expect DIR`, which the `rc_*` tests pass) and, with `--bench --native DIR`, prints both timings and their ratio. `DLL@FILE` hands the DLL a file's bytes first (FreeType's font). CI runs the transcripts through the translator and through the interpreter on Windows, and from the same DLL files on Linux, also with `BRIDGE32_FASTMEM=0`.

## Quake 2 game DLLs

`b32_q2smoke` loads a Quake 2 `gamex86.dll` (game API version 3: id's `baseq2`, `ctf`, `xatrix` and `rogue`, and mods built the same way) and plays the engine's part with a minimal server of its own: a flat floor and no map, so traces only hit the floor. It spawns a small level of items, monsters and a barrel, connects a player, runs 300 frames of movement and fire, sends cheats (`god`, `give all`, weapon changes) and server commands (`addip`, `listip`), saves and reloads the game and the level in single player, and disconnects. It passes when the game never calls its error function, never stops the emulator, and still has the player in the game at the end. It does not compare against a native run; quake2-modern's `gamebench` does that with the real engine.

```powershell
b32_q2smoke --root SCRATCH "C:\...\Quake 2\baseq2\gamex86.dll"
b32_q2smoke --root SCRATCH --set deathmatch 1 "C:\...\Quake 2\ctf\gamex86.dll"
```

`--frames N`, `--set NAME VALUE` for any cvar, `--map NAME` and `-v` (every message the game prints) adjust a run. `BRIDGE32_Q2_DLLS`, a list of paths, adds one `q2smoke_N` test per DLL to `ctest`. The DLLs are copyrighted and are read from where they are installed, never copied into the repository.
