# Performance

bridge32 is for DLLs that cannot be rebuilt, so the question it has to answer is: how much slower does this 32-bit binary run through bridge32 than it would run natively in a 32-bit process? That ratio is what this file tracks. 1x would mean no cost at all.

* **The first target, set by the owner, was at most 2x.** Every tracked figure is under it on the three machines measured: 1.1x to 1.4x on a Linux Xeon, 1.05x to 1.5x on a Zen+ Windows desktop, and 1.1x to 1.5x in Windows CI.
* **The owner's goal after that was 1.1x on every figure.** On the Xeon, the frames are between 0.98x and 1.11x, integer code is at 1.13x and Lua at 1.36x. On the Zen+ desktop the x87 frames (1.01x to 1.04x) and zlib's decompression (1.05x) are there; integer code (1.16x), zlib's compression (1.13x), the SSE frames (1.17x to 1.20x) and Lua (1.5x) are not. The owner accepted these figures for 1.0; what is left for Lua and integer code moves to the work on guest threads in parallel, after 1.0.
* **1.0 beta (PR #44)** adds the 1.0 test suite: nine more libraries timed against native runs of the same DLL files in Windows CI. Twelve of its fifteen workloads landed at 1.17x to 1.44x. The three that run MMX code (libjpeg-turbo's compression at 14x, OpenSSL's AES-GCM at 67x and RSA at 128x) were far off, because the translator left MMX to the interpreter.
* **MMX in the translator (PR #48)** fixed those three: an MMX instruction runs as the host's own, on the guest's x87 state that translated code keeps in the host's x87. On Windows CI libjpeg-turbo's compression is at 1.19x, AES-GCM at 1.26x and RSA at 1.44x, and all fifteen workloads at 1.09x to 1.51x. Nothing else moved (`b32_bench` A/B on the Linux Xeon and on the Zen+ desktop, within noise). The [README](README.md#performance) has the table.

The [README](README.md#performance) has the short version. This file has, in order: the history of every step measured on one machine, the Windows measurements, why bridge32 became a translator, the benchmark itself, and then the notes of each step as it was written. Those step notes (from "Baseline" on) were written on cloud hosts whose speed varied, and most give the ratio against a 64-bit build of the same source first, which is a different question (what a port would get). Compare figures within one of their tables, and use the history table to compare steps. Absolute times matter too: a slowdown on work that takes microseconds natively may not matter.

## The history, step by step on one machine

Three figures are tracked: integer code, a Lua script, and a floating-point game frame in its x87 and SSE builds. This table walks from the state before any performance work to today. Every row after the baseline is the merge commit of one pull request, or one of the steps inside #21 and #26, and all of them were built and timed on one machine by the same method, so the rows can be compared with each other. Each cell is the slowdown against the same 32-bit code run natively, with the time through bridge32 in brackets.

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
| The shorter poll test of #36 taken out again; four experiments timed and dropped (#37, `d8019ad`; part 15 below) | 1.2x (9.8 ms) | 1.4x (53 ms) | 1.1x (2.8 µs) | 1.1x (2.4 µs) | 1.1x / 1.9x / 3.3x / 2.9x |
| Integer loops test for the poll every other time round, by running a second copy of themselves; units twice the size (#38, `738448b`; part 16 below) | 1.1x (9.5 ms) | 1.4x (52 ms) | 1.1x (2.8 µs) | 1.1x (2.4 µs) | 1.1x / 1.9x / 3.3x / 2.9x |
| An embedder's function called with the guest's x87 state left in place; the x87's `fip` pending across blocks of a unit; a run of pushes and pops moves `esp` once (#42, `b67302a`; part 17 below) | 1.1x (9.6 ms) | 1.4x (51 ms) | 1.0x (2.5 µs) | 1.0x (2.2 µs) | 1.1x / 1.8x / 3.0x / 2.6x |
| **Latest measured** (#42, `b67302a`) | **1.1x** | **1.4x** | **1.0x** | **1.0x** | |
| Target for version 1.0 (reached) | 2x | 2x | 2x | 2x | |
| The owner's goal after that (accepted as it stands for 1.0) | 1.1x | 1.1x | 1.1x | 1.1x | |

<!-- Later performance pull requests each add a row above "Latest measured", measured with tools/perf_history.py (with --native32 and --cpu) on the machine described below, and update the "Latest measured" row. Include the previous row's commit in the run: if it does not reproduce its figures, the machine has changed, and every row is measured again. -->

The last column is a different question: how the same run compares with the source rebuilt as native 64-bit code, in the order integer / Lua / x87 frame / SSE frame. It is there for hosts that do have the source and are weighing a port. It is not bridge32's cost and not the target: a 64-bit compiler uses SSE registers and vectorises the frame, so the rebuilt frame (0.82 µs) is about 3x faster than the 32-bit x87 code before bridge32 is involved at all, and rebuilt Lua (28 ms) is 1.3x faster. Integer code runs at the same speed either way.

What the columns are:

* **Integer** is CRC-32, an insertion sort and a hash over a buffer (`bk_int` in `tests/bench/kernels.c`).
* **Lua** is an unmodified Lua 5.4.7 DLL running a script of recursive calls, string work, a table sort and math. It makes over a million calls into the C runtime per run. Taken apart, the recursive calls and the math loop run at 1.4x, an integer loop and the sort at 1.6x and string formatting at 1.7x; the last two are mostly C runtime calls, and were at 2.0x and 2.7x before #30. The parts are in `tests/bench/lua_parts`; `--lua-script FILE` on the benchmark programs runs one of them in place of the whole script.
* **Game frame** stands in for server-side game code with 16 entities: gravity, friction, a trace call into the host for every fourth entity, a nearest-neighbour scan, then `sqrt`, `atan2` and `asin`. The same source is compiled for the x87, as Quake 2-era mods were, and for SSE2. It is not a real Quake 2 frame; that measurement comes with the real game DLL.

Five things the table does not show on its own:

* **The 32-bit reference is the same source and flags, not the same file.** The machine is Linux, which cannot load the DLLs natively, so the reference is the kernels and Lua built as 32-bit Linux code by the same GCC version with the guest DLL's flags (`tests/bench/native32.c`). For Lua that also means glibc in place of the C runtime bridge32 provides. [On Windows](#on-windows-against-the-dll-files-themselves) the reference is the DLL files themselves.
* **Larger frames cost a little more.** With 64 entities the x87 and SSE frames are at 1.15x and 1.16x, and with 256 at 1.20x and 1.13x (1.4x to 1.5x before #35 and #36, whose changes are mostly about loops). The 16-entity frame spends more of its time in `sqrt`, `atan2` and `asin` calls, which was what made it the slowest before #26 and is what #31 made cheap.
* **The x87's last-opcode and last-operand pointers follow current CPUs.** Since #35, `fop` and `fdp` (as `fnstenv`, `fnsave` and `fxsave` show them) are recorded only while an x87 exception is unmasked, which is what Intel CPUs since Haswell and AMD's Zen do; the last instruction's address is always recorded. `BRIDGE32_X87_POINTERS=exact` records all three for every x87 instruction, as older CPUs do, at a cost of 3 to 6% on x87-heavy loops.
* **The SSE frame got slower in #16** (7.1 µs to 10.0 µs) and #17 took most of that back. The frame calls `atan2` and `asin`, which are x87 code in the guest's C runtime, so the SSE frame also depends on how x87 code is handled. The cause of the step in #16 was not investigated here.
* **zlib**, the other real-world library in the benchmark, has no 32-bit native reference on this machine; the Windows measurement below has one (1.2x compressing and 1.2x decompressing; 3.3x and 3.5x before #21). Against a 64-bit rebuild it went from 21x to 3.0x compressing and from 23x to 3.1x decompressing with the JIT's integer core in #14, and to 1.5x and 1.3x with #21.

### How the history was measured

* **Machine:** a cloud VM with 4 vCPUs of an Intel Xeon at 2.3 GHz (family 6, model 173), Linux 6.18, GCC 13.3. It is a shared host, but the runs were steady: an earlier session on the same machine gave medians within 5% of these for every figure in the table. The rows up to #19 were timed in one session and the #21 rows in a later one, which timed the #19 commit again and got the same figures (16 ms, 204 ms, 6.8 µs, 7.6 µs). The #26 rows come from a third, which timed the last #21 commit again (9.9 ms, 93 ms, 5.2 µs, 4.7 µs), and the #30 and #31 rows from a fourth, which timed #26's last commit again (9.9 ms, 71 ms, 4.1 µs, 3.6 µs). The #35 row's session timed #33's commit again at 9.9 ms, 60 ms, 3.0 µs and 2.6 µs: Lua moves by a few milliseconds from session to session on this machine, so its 1.5x in the #33 and #35 rows is 56 ms against that session's 60 ms, not against the 56 ms of the row above. The #36 row comes from the same session as #35's and timed #35's commit again at 9.8 ms, 57 ms, 2.8 µs and 2.5 µs. The #37 row timed #36's last commit again at 9.9 ms, 53 ms, 2.7 µs and 2.4 µs.
* **Builds:** the library and benchmark with GCC in CMake's Release mode. The guest DLLs (`bench.dll`, zlib 1.3.1, Lua 5.4.7) were built once by MinGW GCC 13 (`-O2 -march=pentium3` for `bench.dll`) and used for every row, so every row runs the same guest code. The benchmark's kernels have not changed since they were added. The 32-bit native reference is the kernels built by GCC 13.3 with `-m32 -O2 -march=pentium3` (x87 or SSE2 as in the DLL), and Lua with `-m32 -O3`.
* **Runs:** `b32_bench` and the 32-bit native program pinned to one core. Each reports the best of three runs for each figure, and the table gives the median of seven such reports, with the commits interleaved in every round.
* **Baseline:** `ec0476b` is the commit that added the benchmark. Its library sources are those of the commit before it, which is the state before any performance work.
* **Windows:** measured separately, in the next section.

### Reproducing the history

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

The script prints two rows per commit, against 32-bit native code and against the 64-bit build, with every workload `b32_bench` has. `--native32` names the 32-bit native program built from `tests/bench/native32.c`; the commands to build it, with Lua, are at the top of that file and need `gcc-multilib`. For a single run of the current tree, and for Windows, see [How it's measured](#how-its-measured) below.

## On Windows, against the DLL files themselves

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

**On a desktop machine, with the current code.** A 32-bit process loads `bench.dll`, the zlib DLL and the Lua DLL with `LoadLibrary` and times them (`tests/bench/native32_dll.c`), and `b32_bench` runs the same files through bridge32 in a 64-bit process. These DLLs are MinGW builds, as in the Linux table, so they call bridge32's own C runtime. The library code is `8da48c6` (#27 merged). The same machine, DLL files and method measured `d8362c7` earlier, which is the library code of the #19 row of the history table; that row is kept for comparison.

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
| Part of #42 (`d70bef3` with its experiment switched off: the x87 state across an embedder's function, `fip` across blocks), a later session (native: 9.6 ms, 79 ms, 3.8 µs, 3.1 µs, 64 ms, 4.2 ms; medians of seven) | **1.17x** (11.2 ms) | **1.5x** (125 ms; minimum 118 ms) | **1.04x** (4.0 µs) | **1.2x** (3.7 µs) | **1.1x** (73 ms) | **1.05x** (4.4 ms) |
| At #42 (`3363f40`), a later session, the machine busier than usual (native: 9.5 ms, 79 ms, 3.8 µs, 3.1 µs, 64 ms, 4.2 ms; medians of seven) | **1.17x** (11.1 ms) | **1.5x** (119 ms) | **1.06x** (4.0 µs) | **1.2x** (3.7 µs) | **1.1x** (73 ms) | **1.07x** (4.5 ms) |
| Before #21 (`d8362c7`), same machine | 3.5x (32 ms) | 5.3x (399 ms) | 2.6x (9.7 µs) | 4.1x (12.6 µs) | 3.3x (210 ms) | 3.5x (15.2 ms) |

* **The gap to the Linux figures has closed for integer code.** Before #21 this machine ran translated integer code at 3.5x where the Linux machine had 1.9x. Now it is 1.3x here against 1.2x there. At `8da48c6` Lua (2.3x against 1.9x) and the frames (1.7x and 1.9x against 1.6x and 1.7x) were a little higher here. #30 took Lua to 2.0x here (1.6x on the Linux machine). Taken apart with `--lua-script`, recursive calls (1.3x) and the integer loop (1.4x) are better here than on the Linux machine, and what remains is string formatting (2.4x against 1.8x there) and the `sqrt` loop (1.9x against 1.4x). #31, which is not timed here yet, addresses the second: on a MinGW host it applies to `sqrt` and `fabs` only, because MinGW's math library is x87 code.
* **At #33** Lua went from 2.07x to 1.88x here, and its parts with them (function calls 1.26x to 1.12x, sort 2.17x to 2.07x, `string.format` 2.45x to 2.27x), except the integer loop, which got slower on this CPU (1.38x to 1.71x, 82 ms to 101 ms on every run) while it got faster on the Linux machine. Its dispatch jump goes through the new shadow table; `BRIDGE32_JIT_SHADOW=0` (added in #34) switches that off so the cause can be measured. The 8 GiB reservation shows as virtual size only (12.8 GB to 20.8 GB per process; committed memory and working set unchanged).
* **At #34 and the first commit of #35** the small frames came down from 1.6x and 1.85x to 1.4x and 1.5x: on this MinGW-built host the math functions now call the Windows C runtime's, which do not use the x87 (#34; tested and timed here, the one place that has such a host). The poll test ahead of a loop's compare (#35) took integer code from 1.26x to 1.18x, zlib from 1.23x and 1.15x to 1.16x and 1.11x, and the 256-entity SSE frame from 1.50x to 1.39x. The Lua integer loop was timed three ways: 102 ms as it is, 78 ms (1.31x) with `BRIDGE32_JIT_SHADOW=0`, and 101 ms with the shadow's slot loaded into a register before the jump, so the form of the jump is not the cause; function calls are 28 ms with the shadow and 31 ms without. 
* **At #35 as merged** Lua is at 1.60x (1.87x before its second commit): its parts are function calls 1.14x, the integer loop 1.27x, math 1.46x, sort 1.74x and `string.format` 1.87x. Translating blocks together gave Lua 9% and the SSE frames 6 to 9% here, more than on the Linux machine; the 256-entity x87 frame is 4% slower with it (29.4 ms against 28.3 ms with `BRIDGE32_JIT_UNITS=0`, on every run), which is not understood. The x87 frames otherwise gained from the pointer default. The integer loop's slowdown since #33 is gone: with blocks translated together the shadow is the fastest setting for it (75.8 ms, against 84.6 ms with `BRIDGE32_JIT_SHADOW=0`).
* **The eip map of #36** makes every Lua part faster here (3 to 9%; the whole script 3%, Lua at 1.58x) and guest-to-host calls 6% cheaper, and leaves the rest within 1.5%. Virtual size grows by the 32 GiB per CPU (20.9 GB to 52.9 GB for the benchmark); committed memory and working set of the benchmark do not change.
* **At #36 as merged and #37** the frames are 2 to 5% faster again (one count per chain of blocks): x87 1.12x / 1.09x / 1.06x and SSE 1.29x / 1.28x / 1.25x for 16, 64 and 256 entities. The shorter poll test #36 brought made integer code 3.5% slower here and #37 takes it out (1.17x again). #37 also timed four ideas here that did not pay and were dropped: part 15 below has them, and why the SSE frames trail the x87 ones on this CPU (native SSE code runs near the core's full width, so every extra host instruction shows).
* **The experiment behind #38** (`3c5044d`, with switches, timed here in six settings; part 16 below): with a second copy of every loop, Lua is 4 to 8% faster (1.48x, from 1.61x in the same session; its parts: integer loop 1.20x, math 1.31x, sort 1.63x, `string.format` 1.77x, calls 1.11x) and zlib 2 to 3% (1.14x and 1.06x), integer code is level (1.17x), and the 64- and 256-entity frames are 2 to 3% slower. With copies of x87 and SSE loops only, the frames are slower and Lua does not gain, so #38 as merged copies integer loops only. As merged (`714853d`, medians of seven): integer 1.15x, x87 frames 1.08x / 1.06x / 1.04x, SSE frames 1.27x / 1.24x / 1.22x, zlib 1.13x and 1.05x, Lua 1.53x (1.51x on minimums). Run interleaved with the experiment's copy-every-loop build, it is 2 to 3% faster on the x87 frames and the 256-entity SSE frame, level on zlib, and within the Lua row's spread.
* **The first two changes of #42** (part 17 below; the x87 state left in place across an embedder's function, and `fip` pending across blocks): x87 frames 1.04x / 1.01x / 1.02x and SSE frames 1.20x / 1.17x / 1.17x, from 1.09x / 1.05x / 1.03x and 1.29x / 1.24x / 1.21x for main in the same session. The rest is level, except a host-to-guest call, 4 to 8% slower (122 ns against 115 ns). An experiment with four copies of integer loops, timed in the same session, gained nothing and was taken out.
* **Larger frames cost less,** where they used to cost more: at #35, 1.12x (x87) and 1.30x (SSE) with 64 entities, 1.10x and 1.27x with 256.
* **Results match native in every benchmark, and the test suite passes:** the unit tests, the golden vectors in every mode, the DLL loader and thread tests (translated and interpreted), and the zlib and Lua DLL checks. Of the longer checks run by hand, the `rcpps`/`rsqrtps` tables match over all inputs and 84,384 instruction cases recorded live on this CPU match in the software-float, run-loop and JIT modes. Two things did not pass there. Both are fixed since (#28), and the fixes were run on this machine: the 84,384 cases pass in the interpreter mode as well, and all 300,000 `b32_jitdiff` programs agree.
  * **`fyl2x` in the plain interpreter mode** (host float fast paths on) differed from the CPU beyond the allowed error in 17 of those cases, at about the 22nd to 32nd bit. It was not new: `d8362c7` fails the same vector file. The interpreter computes the logarithm with the host's math library, and it called the library with the guest's x87 control word still loaded. MinGW's library computes with the x87, so with 24-bit precision selected by the guest its result was good to about 24 bits. The host's control word is now put back first. Linux and MSVC hosts were not affected, as their libraries do not use the x87.
  * **One of 300,000 `b32_jitdiff` programs** (number 154199) left a different x87 state in the JIT than in the interpreter. That was a fault in the test, which came in with #26: its new `fnstenv` case writes 28 bytes across a page boundary, and the test put back only 16 bytes there between the interpreter's run and the JIT's, so the second run's `fldenv` read what the first had written. With the whole area put back and compared, all 300,000 programs agree.
* **Machine:** AMD Ryzen Threadripper 2990WX (Zen+, 32 cores), Windows 11. Host and guests built by MinGW-w64 GCC 16.2 (WinLibs, msvcrt), with the flags given above; the DLLs link libgcc statically (`-static-libgcc`). MSVC was not installed.
* **Runs:** both programs pinned to one idle core on a memory-attached NUMA node. Each reports the best of three runs, and the table gives the median of seven such reports, interleaved. Three Quake 2 processes, a video encode and other desktop programs were running on other cores; the seven reports of each figure stayed within about 10% of each other.

## Why a translator and not an interpreter

bridge32 began as an interpreter and is now a dynamic binary translator with an interpreter beside it. This is why.

* **The original plan** was a cached threaded interpreter. The reasoning was that Quake 2 game code is light, so the goal was a server frame under 2 ms, with a JIT as an optional last step to be decided after profiling.
* **The target changed.** A native server frame takes microseconds, so 2 ms allowed a slowdown of a hundred times or more. The owner replaced it with: at most 2x slower than the same 32-bit code run natively.
* **The measurements settled it.** The interpreter ran integer code about 33x slower than the same code run natively, Lua 45x, and the float game frames 42x to 68x (the baseline row in the table below). About 7 host cycles per guest instruction is normal for a threaded interpreter, and tuning one does not bring 30x down to 2x.
* **So the main path is now translation**, from x86-32 to x86-64 (`src/cpu/jit.c`). A 32-bit DLL differs from 64-bit code mostly in pointer size and instruction encoding. Nearly every guest instruction has a host instruction that does the same thing, so translating a block should be close to encoding it again. The cost is in the glue around those instructions: a permission check for each memory access, the lookup for indirect jumps and returns, and guest registers and flags stored to memory at block ends.
* **Most of that glue is gone** ([#21](https://github.com/isnotnullable/bridge32/pull/21)). The guest's 4 GiB is mapped with host page protection, so loads and stores need no check. Guest flags are the host's flags, so `cmp` and `jcc` are `cmp` and `jcc`. Guest integer and `xmm` registers and the x87 state are held in the host's, and instructions use their operands in place. A block ends in a jump straight to the next block, and returns and indirect jumps go through a short table lookup. The translated inner loops of the integer benchmark are close to the guest's own instructions with other register names.
* **Then the costs at the edges** ([#26](https://github.com/isnotnullable/bridge32/pull/26)). A memory operand at a register plus a constant is addressed in place, with reserved address space at both ends of the guest's 4 GiB standing in for the wrap-around. Calls to host functions no longer leave translated code. The guest's x87 state stays in the host's x87 across the C runtime's functions, and a math function that returns a float costs two short instructions in place of a whole state save and restore.
* **Then calls and jumps** (#30 to #36). Translated code calls the built-in C runtime's functions itself, without the trap handler and the call bridge's dispatch in between, and the math functions with no x87 state saved at all. Jump tables go through a shadow table of host code addresses, and returns and indirect jumps through a map with a slot for every guest address. Lua, which makes over a million calls into the C runtime per run, went from 1.9x to 1.4x.
* **Then loops** (#35 and #38). A block is translated together with the blocks it leads to, the x87 and MXCSR state is tested once per loop, and a loop's jump back is one `jcc`. An integer loop tests whether it has to stop (the poll) every other time round.
* **What did not pay** is recorded too. Pairing guest `call` and `ret` with host `call` and `ret`, so that the CPU's return predictor works, was built and measured twice and is not in; nor are three other ideas of #37 (part 15).
* **What is left** is spread thin. Lua's remaining distance is in its C function calls and in the C runtime calls of string formatting and sorting, and the SSE frames trail on the Zen+ CPU because native SSE code runs near that core's full width, so every extra host instruction shows. A call to a function the host registered (18 ns) still takes the general path.
* **How that compares.** Published figures for mature translators vary a lot by workload and by how far apart the two CPUs are. Rosetta 2 is reported at about 1.3x of native. [Box86's own comparison](https://box86.org/2022/03/box86-box64-vs-qemu-vs-fex-vs-rosetta2/) from 2022 puts Box64 at 1.9x to 3.7x and FEX at 3.9x to 6.8x on CPU-bound tests; both have improved since. Those translate between different CPU families, which is harder than x86 to x86. The nearest published analogue to bridge32 is MAMBO-X64, which translates 32-bit ARM code to 64-bit ARM within 7.5% of native on SPEC CPU2006 ([d'Antras et al., PLDI 2017](https://pldi17.sigplan.org/details/pldi-2017-papers/28/Low-Overhead-Dynamic-Binary-Translation-on-ARM)). bridge32 is at 1.1x on integer code and the game frames and 1.4x on Lua on the Linux machine.

What the interpreter is now:

* **The reference.** Every instruction has one definition, its interpreter handler, checked against real Intel and AMD CPUs. The translator is tested against it: `b32_jitdiff` runs random programs through both and compares the whole state, and the hardware vectors run in both modes.
* **The fallback.** Hosts without a JIT backend interpret: ARM64 today, and any platform that forbids generated code. `b32_cpu_set_jit(cpu, 0)` or `BRIDGE32_JIT=0` selects it anywhere. Expect about 30x and up.
* **The slow path.** Translated code calls the handler for any instruction it does not translate inline, and for accesses that fault.

## How it's measured

`b32_bench` (`tests/bench`) runs the same C code natively and through bridge32 and compares the times and the results. The kernels in `tests/bench/kernels.c` and `vec.h` are built twice, into the benchmark itself and as a 32-bit guest DLL (`tests/bench/dll`). The x87 and SSE variants of the game-frame kernel are compiled for the x87 and SSE2 respectively, as game code of those eras was. When the real-world zlib and Lua DLLs are given, they are timed against their native builds. Each figure is the best of three runs. `tools/perf_history.py` builds and times several commits in one session and reports medians; the history table above comes from it. `tests/bench/native32.c` times the kernels, and optionally Lua, as native 32-bit code. On Windows, `tests/bench/native32_dll.c` goes one step further: a 32-bit program that loads the guest DLL files themselves (kernels, zlib and Lua) and times them natively. The [Windows section](#on-windows-against-the-dll-files-themselves) has the figures from it. CI runs a quick pass on every push so the benchmark keeps working; its timings on shared runners are only rough.

```powershell
cmake -S tests/bench/dll -B build-bench -A Win32
cmake --build build-bench --config Release
cmake -S . -B build -A x64 "-DBRIDGE32_BENCH_DLL=$PWD/build-bench/Release/bench.dll"
cmake --build build --config Release --target b32_bench
.\build\tests\Release\b32_bench.exe .\build-bench\Release\bench.dll --zlib zlib.dll --lua lua54.dll
```

The game-frame kernel is a stand-in for server-side game code: per entity, gravity, friction and a "trace" call into the host for every fourth entity; a scan over every other entity for the nearest one (the O(n²) loop bot and `findradius` code does); then `sqrt`, `atan2` and `asin` to turn towards it. It is not a Quake 2 frame. Real frame costs come with milestone 8, from the real game DLL.

## Baseline: the interpreter (December 2026)

Measured in a cloud container on an Intel Xeon at 2.3 GHz (4 vCPUs, shared, so ±10%). The guest DLL was built by MinGW GCC 13 at `-O2 -march=pentium3`, and the host build is GCC Release.

| Workload | Native | Emulated | Slowdown | Guest MIPS |
|---|---:|---:|---:|---:|
| Integer (CRC, insertion sort, hashing) | 8.7 ms | 266 ms | 31x | 320 |
| zlib compress, 2 MB, level 6 | 46 ms | 975 ms | 21x | 374 |
| zlib uncompress, 2 MB | 3.2 ms | 74 ms | 23x | 443 |
| Lua script (fib, strings, sort, math) | 27 ms | 1580 ms | 58x | 248 |
| Game frame, 16 entities, x87 | 0.8 µs | 99 µs | 126x | 95 |
| Game frame, 16 entities, SSE | 0.8 µs | 133 µs | 170x | 62 |
| Game frame, 64 entities, x87 | 6.9 µs | 1.18 ms | 170x | 98 |
| Game frame, 64 entities, SSE | 7.0 µs | 1.62 ms | 231x | 59 |
| Game frame, 256 entities, x87 | 76 µs | 16.9 ms | 221x | 100 |
| Host-to-guest call (`b32_process_call_sig`) | 0.5 ns | 51 ns | | |
| Guest-to-host call (host callback) | 1 ns | 41 ns | | |

The native game frame is also helped by the host compiler vectorising the 64-bit build, so the float ratios overstate the gap somewhat. Even so, the float ratios are the problem.

## Where the time goes

`callgrind` over the quick benchmark run shows where the instructions go:

| Part | Share |
|---|---:|
| Software 80-bit float core (`f80.c`): rounding, add, multiply, conversions | 46% |
| SSE handlers (`ops_simd.c`), which also call `f80.c` | 19% |
| x87 handlers (`ops_fpu.c`) | 16% |
| Run loop and block dispatch (`cpu.c`) | 7% |
| Integer handlers and flags | 7% |

* **Floating point is about 80% of the time.** Every x87 and SSE operation goes through the portable software float core. That core is exact, but one `addss` costs hundreds of host instructions.
* **Integer code runs at 20x to 30x.** That is about 7 host cycles per guest instruction, which is normal for a threaded interpreter. Reaching 2x needs translation (a JIT), not tuning.
* **Calls across the bridge cost about 40 to 50 ns.** A few thousand calls a frame add a fraction of a millisecond.

## Step 1 done: hardware float fast paths

On x86-64 hosts, guest SSE arithmetic (`add`, `sub`, `mul`, `div`, `min`, `max` and `sqrt`, in packed and scalar forms) runs on the host's SSE unit with the guest's rounding, DAZ and FTZ. x87 `+ - * /` runs on the host's x87 with the guest's precision and rounding control: through inline assembly with GCC and Clang, and through `src/cpu/x87_msvc.asm` with MSVC.

* Both paths are used only while the guest masks every exception, as code nearly always does. Otherwise the software core runs and produces the exact fault.
* Reloading MXCSR or the x87 control word, and clearing the x87 flags, cost more than the soft-float operation itself. The control word therefore stays loaded until the run ends, and the sticky flags are cleared only when the host holds one the guest lacks.
* The live CPU comparisons (700,000 random cases) and the golden vectors pass bit for bit both with and without the fast paths. `b32_cpu_set_soft_fp` forces the software core, and CI runs the instruction tests both ways.

| Workload | Before | After |
|---|---:|---:|
| Game frame, 16 entities, x87 | 126x (99 µs) | 93x (73 µs) |
| Game frame, 16 entities, SSE | 170x (133 µs) | 58x (45 µs) |
| Game frame, 64 entities, x87 | 170x (1.18 ms) | 108x (0.78 ms) |
| Game frame, 64 entities, SSE | 231x (1.62 ms) | 69x (0.51 ms) |
| Game frame, 256 entities, x87 | 221x | 130x |
| Game frame, 256 entities, SSE | 305x | 88x |

What is left is the interpreter itself: the per-instruction work of the x87 handlers (stack tags, status word, instruction pointers), `fld`/`fst` conversions, compares and dispatch. A JIT removes that.

* ARM64 hosts keep the software core.

## Step 2, part 1: the JIT's integer core (December 2026)

On x86-64 hosts (Windows, Linux, macOS), guest code is now translated to host code (`src/cpu/jit.c`). It works on the same decoded blocks as the interpreter:

* Integer instructions are translated inline: `mov` in all its forms, `lea`, the ALU group, `test`, `inc`/`dec`, `neg`/`not`, shifts and rotates (not through carry), `imul`, `movzx`/`movsx`, `setcc`, `cmovcc`, `push`/`pop`, `leave`, `call`, `ret`, `jmp`, `jcc` and the `loop` family.
* Every other instruction calls the interpreter's handler for that record, so all of the ISA works from the start and both paths share one definition of each instruction. Float and SSE code goes this way for now.
* The guest registers stay in host registers while host code runs. Memory accesses check the page flags inline, as the interpreter's fast path does, and fall back to the handler when the check fails, so faults stay precise and self-modifying code is still caught.
* Flags stay lazy in memory, so translated code and handlers mix freely, but `cmp` + `jcc` becomes `cmp` + `jcc` on the host: the translator tracks whether the host's own flags still hold the guest's.
* Blocks jump straight to each other once linked, and through an eip table otherwise (`ret`, indirect jumps).
* `b32_cpu_set_jit` or the environment variable `BRIDGE32_JIT=0` switch it off; `b32_bench --no-jit` measures the interpreter.

It is checked the same way as the interpreter. `b32_insntest -jit` runs every vector as the first instruction of a translated block. The golden set and the 700,000 live cases match the hardware, and CI runs them on Linux and Windows. The unit tests, zlib, Lua and the exception DLL all run with the JIT on.

| Workload | Native | Interpreter | JIT | Slowdown now |
|---|---:|---:|---:|---:|
| Integer (CRC, insertion sort, hashing) | 8.8 ms | 246 ms (29x) | 59 ms | **6.6x** |
| zlib compress, 2 MB, level 6 | 45 ms | 902 ms (20x) | 144 ms | **3.2x** |
| zlib uncompress, 2 MB | 3.3 ms | 68 ms (22x) | 11.5 ms | **3.4x** |
| Lua script (fib, strings, sort, math) | 27 ms | 1500 ms (58x) | 317 ms | **11.6x** |
| Game frame, 64 entities, x87 | 7 µs | 0.76 ms (112x) | 0.78 ms | 108x |
| Game frame, 64 entities, SSE | 7 µs | 0.50 ms (71x) | 0.50 ms | 70x |

Integer code is 4x to 7x faster than with the interpreter, and zlib is within about 3x of native. The float kernels have not moved yet, because their x87 and SSE instructions still go through the handlers. That is the next step.

## Step 2, part 2: SSE inline (December 2026)

SSE and SSE2 moves, `add`/`sub`/`mul`/`div`/`min`/`max`/`sqrt` in scalar and packed forms, `and`/`andn`/`or`/`xor`, `comiss`/`ucomiss` (and the `sd` forms), and the conversions between int32, float and double are now translated to the same host instructions. The guest's MXCSR is loaded into the host while translated code runs, only if the guest masks every exception. It is put back, with the flags the guest raised, before any call into C and when host code exits. Otherwise the handler runs, as before, and produces the exact fault. The vector tests in `-jit` mode cover these forms too.

| Workload | Native | Before (part 1) | Now |
|---|---:|---:|---:|
| Game frame, 16 entities, SSE | 0.8 µs | 46 µs (59x) | 6.7 µs (**8.5x**) |
| Game frame, 64 entities, SSE | 7 µs | 0.50 ms (70x) | 53 µs (**7.2x**) |
| Game frame, 256 entities, SSE | 75 µs | 7.1 ms (92x) | 0.60 ms (**7.9x**) |

The x87 version of the same kernel is unchanged (about 100x), because x87 instructions still go through the handlers. Quake 2-era game code is compiled for the x87, so that is the next step.

## Step 2, part 3: x87 inline (December 2026)

The x87 instructions that MSVC- and GCC-era game code uses now run on the host's own x87 unit. These are loads and stores of float, double, extended and integers, `+ - * /`, compares (`fcomi` and `fcmov` included), `fxch`, `fld`/`fst` between registers, the constants, `fchs`/`fabs`/`fsqrt`/`frndint`, and the control word and status word moves. Translated code re-emits the guest's own opcode, with a memory operand moved to its host address, so the results, the status word and stack faults are the hardware's. This follows the backlog rule that the host's answer wins where CPUs disagree.

* The guest's x87 state is loaded into the host's x87 with `frstor` when translated code first needs it, and only while the guest masks every exception. It goes back to the `b32_cpu` with `fnsave` before any handler runs and when host code exits, and the host's control word is restored then. An `fldcw` that unmasks an exception goes to the handler, which keeps the exact `#MF` behaviour.
* The instruction and operand pointers that `fnstenv` reports are kept up to date by the translated code.
* Transcendentals, BCD, `fprem`, `fscale`, `fxtract`, `fisttp`, `finit` and the environment instructions still go through the handlers. So does everything in software-float mode.

The same pass found that step 1 had missed two common one-byte forms: `inc`/`dec` of a register (`40`-`4F`) and `mov` of an immediate to a register (`B0`-`BF`). Both went through the handlers. The integer benchmark ran 19.6 million `dec eax` calls that way. Both are now inline.

The vector tests in `-jit` mode check the x87 forms too: the golden set and the 700,000 live cases match.

| Workload | Native (64-bit build) | Before (part 2) | Now |
|---|---:|---:|---:|
| Integer (CRC, insertion sort, hashing) | 8.0 ms | 59 ms (7.3x) | 24.6 ms (**3.1x**) |
| zlib compress, 2 MB, level 6 | 45.7 ms | 140 ms (3.2x) | 136 ms (**3.0x**) |
| zlib uncompress, 2 MB | 3.1 ms | 10.7 ms (3.5x) | 10.0 ms (**3.3x**) |
| Lua script (fib, strings, sort, math) | 25.6 ms | 302 ms (12.0x) | 212 ms (**8.3x**) |
| Game frame, 16 entities, x87 | 0.8 µs | 22.5 µs (30x) | 9.6 µs (**12.5x**) |
| Game frame, 64 entities, x87 | 7.0 µs | 118 µs (17x) | 67 µs (**9.6x**) |
| Game frame, 256 entities, x87 | 75 µs | 0.91 ms (12x) | 0.71 ms (**9.5x**) |
| Game frame, 16 entities, SSE | 0.8 µs | 12.2 µs (16x) | 9.5 µs (**12x**) |
| Game frame, 64 entities, SSE | 6.9 µs | 77 µs (11x) | 66 µs (**9.7x**) |
| Game frame, 256 entities, SSE | 76 µs | 0.70 ms (9.4x) | 0.64 ms (**8.5x**) |

The "before" column was measured again on the same machine for this table. The SSE frame times differ from part 2's table, which came from an earlier run on a different cloud host. The history table's later re-run of the merge commits on one machine gives a different picture for these rows: part 2's merge takes 78 µs for the 16-entity x87 frame and 7.2 µs for the SSE one, and part 3's takes 10.2 µs and 10.0 µs. So the "before" column here was not timed on part 2's merge commit, and the SSE frame got slower in part 3, not faster. Part 4 brought it back to 7.6 µs.

### A second baseline: the same 32-bit code on real hardware

The "native" column above is the kernels compiled as 64-bit host code. That is the fair comparison for a user deciding between bridge32 and a rebuild, but it is not the emulator's own overhead: the 64-bit compiler uses SSE registers and vectorises, while the guest DLL holds x87 or 32-bit SSE2 code. Built as 32-bit code with the guest DLL's flags (`gcc -m32 -O2 -march=pentium3`, x87 or SSE2) and run natively on the same machine, the kernels take:

| Workload | 32-bit native | bridge32 | Overhead |
|---|---:|---:|---:|
| Integer | 7.8 ms | 24.6 ms | **3.1x** |
| Game frame, 16 entities, x87 | 2.4 µs | 9.6 µs | **4.0x** |
| Game frame, 64 entities, x87 | 16 µs | 67 µs | **4.2x** |
| Game frame, 256 entities, x87 | 0.155 ms | 0.71 ms | **4.6x** |
| Game frame, 16 entities, SSE | 1.9 µs | 9.5 µs | **4.9x** |
| Game frame, 64 entities, SSE | 11 µs | 66 µs | **5.8x** |
| Game frame, 256 entities, SSE | 0.093 ms | 0.64 ms | **6.9x** |

So the 32-bit x87 game code itself is 2x to 3x slower than the 64-bit build, before any emulation. bridge32 adds 3x to 7x on top. That is what the next steps attack. The SSE frame pays most, because guest `xmm` registers live in memory and every SSE instruction loads and stores them. Counting handler calls shows almost none left in these loops. The remaining cost is the translated code: lazy-flag stores, page checks, the instruction count at each block boundary and short blocks that end at every conditional jump.

## Step 2, part 4: calls into the C runtime, `mul`/`div`, x87 transcendentals (December 2026)

The owner asked whether common C runtime routines (`memcpy`, `memset`, `strlen`, the math functions) could run as native host code. They already do. The built-in msvcrt implements them in C on the host (`src/win32`), so `memcpy` is the host's `memmove` and `sin` is the host's libm. The question became how much a call costs. Counting calls and cycles per built-in function on the benchmarks showed:

* **zlib** makes almost no calls: 411 `memcpy` calls per compression run. The library does its own copying, so nothing here moves it.
* **Lua** makes about 1.7 million calls per run. The busiest are `strcoll` (300,000), `memcpy` (130,000), `EnterCriticalSection`/`LeaveCriticalSection` (190,000 each, and both do nothing in a DLL that imports no function that makes threads), `strspn`, `strchr`, `strlen`, `realloc`, `memcmp` and `memset`. Together with the way each call is made, they took about 10% of the run.
* **The game frame** calls `asin` and `atan2` once per entity, and the host's trace every fourth entity. MinGW's `atan2` is the guest's own `fpatan`, which still went through its handler.

Changes:

* **Direct calls.** Built-in functions that never run guest code, never end the run and never change guest memory mappings are marked as leaf functions (`leaf_names` in `src/win32/win32.c`). Translated code calls them without returning to the run loop. It then runs the thunk's `ret` inline and continues through the eip table. The run loop's own checks (an exit request, a flush, a changed mapping) still send control back to it. Everything else takes the general path, as before.
* **Cheaper argument passing.** The call bridge reads a call's whole argument area with one mapping check instead of one per argument.
* **Page-at-a-time strings.** `strlen` and the `str*cmp` family check each page once and then scan it, instead of checking every byte.
* **`mul`, `imul`, `div`, `idiv` (32-bit).** These still went through their handler. Lua made 1.2 million such calls per run. They now run on the host, and any division that would fault goes to the handler, which raises `#DE`.
* **x87 transcendentals on the host.** `fsin`, `fcos`, `fsincos`, `fptan`, `fpatan`, `f2xm1`, `fyl2x`, `fyl2xp1`, `fprem`, `fprem1`, `fscale` and `fxtract` now run on the host's x87 in translated code. This follows the backlog rule that the host's answer wins where CPUs disagree. The interpreter's software versions agree with Intel CPUs to about 50 bits, as before.

All of these give the same results as before. Nothing is approximated: the C runtime functions are the same host code, and the instructions run on the same hardware the tests compare against. The golden and live vectors pass in `-jit` mode. A deliberately wrong `div` result makes 25 golden and 1,339 live cases fail, which shows the tests do reach the new code.

This machine ran about 1.35x slower than for part 3, so the ratios below were measured afresh, with each workload's best of five runs pinned to one core. "Before" is part 3's code timed in the same session.

| Workload | Native (64-bit) | Before (part 3) | Now | vs 32-bit native |
|---|---:|---:|---:|---:|
| Integer | 10.8 ms | 34.5 ms (3.2x) | 35.3 ms (**3.3x**) | 3.2x |
| zlib compress | 62 ms | 204 ms (3.3x) | 201 ms (**3.2x**) | |
| zlib uncompress | 4.0 ms | 14.4 ms (3.6x) | 14.2 ms (**3.5x**) | |
| Lua | 35.9 ms | 312 ms (8.7x) | 273 ms (**7.6x**) | |
| Game frame, 16 entities, x87 | 1.05 µs | 13.6 µs (13x) | 9.6 µs (**9.1x**) | 3.0x |
| Game frame, 64 entities, x87 | 8.3 µs | 93 µs (11x) | 77 µs (**9.3x**) | 3.7x |
| Game frame, 256 entities, x87 | 0.10 ms | 0.97 ms (9.6x) | 0.90 ms (**8.9x**) | 4.3x |
| Game frame, 256 entities, SSE | 0.10 ms | 0.89 ms (8.8x) | 0.82 ms (**8.1x**) | 6.6x |

No AVX-specific code was added. bridge32 already hands bulk work to the host's C library, which picks AVX where the CPU has it. Translated guest code is 32-bit SSE2 at most, so wider host vectors have nothing to map onto, except perhaps runs of `rep movs`/`rep stos`, which are left for step 4.

## Step 2, part 5: dead lazy-flag stores (December 2026)

Measured first: translated code that skipped every lazy-flag store (wrong, but a bound) ran the integer benchmark a third faster. Each `add`, `sub` or `cmp` stored up to four values (`cc_a`, `cc_b`, `cc_res`, `cc_op`) so that a handler, a fault or the next block could rebuild the flags. Most are never read, because the next arithmetic instruction overwrites them first.

The translator now makes two passes over a block. The first records, for each instruction, whether it stores the lazy flags and whether anything could look at them in memory: a handler call, a slow path that may fault, rebuilding the host flags, or the block's exit. The second pass leaves out the stores of an instruction when the next instruction that touches the lazy flags overwrites them before anything can look. Reads that the host flags answer directly (`cmp` + `jcc`, `adc`, `setcc`) need no stores. A fault in the middle of a block still sees exact flags, because any instruction that can fault counts as a look.

The vector tests run one instruction per block, so they cannot check this. A new test does: `b32_jitdiff` (`tests/jitdiff`) generates random programs of up to 40 instructions and runs each through the interpreter and through the JIT, comparing the exit, eip, registers, flags, memory and stack. The programs use conditional jumps, `adc`/`sbb`, `setcc`, `cmovcc`, `pushf`, memory reads and writes, and loads that fault mid-block. CI runs 20,000 programs; 200,000 passed locally. A deliberately wrong version, one that drops stores even when a look comes first, failed 14,851 of 20,000 programs and none of the 7,032 golden vectors.

Same machine and method as part 4 (best of five, one core):

| Workload | Native (64-bit) | Before | Now | vs 32-bit native |
|---|---:|---:|---:|---:|
| Integer | 10.8 ms | 35.3 ms (3.3x) | 24.7 ms (**2.3x**) | 2.2x |
| Lua | 35.9 ms | 273 ms (7.6x) | 270 ms (**7.5x**) | |
| zlib compress | 62 ms | 201 ms (3.2x) | 198 ms (**3.2x**) | |
| Game frame, 256 entities, x87 | 0.10 ms | 0.90 ms (8.9x) | 0.90 ms (**8.9x**) | 4.3x |

Integer code gains most. The other workloads spend their time on memory checks, block boundaries and, for SSE, guest `xmm` registers kept in memory. Those are the next parts.

## Step 2, part 6: x87 and SSE state checks, `fip`/`fop` stores (December 2026)

A dump of the translated inner loop of the x87 game frame showed what each x87 instruction cost besides itself: a test that the host's x87 holds the guest's state, two stores for `fip` and `fop` (what `fnstenv` reports as the last instruction), and for memory operands a page check and a store for `fdp`. No instruction in the loop went to a handler.

Two of those are gone:

* **State checks.** The translator now knows, within a block, that the host's x87 (or MXCSR, for SSE) holds the guest's after the first check, so later instructions in the block skip it. A handler call takes the state back, so the next float instruction checks again. A slow path that runs a handler loads the state again before it returns to the block, and leaves the block after its instruction when it can't (the guest unmasked an exception).
* **`fip` and `fop`.** They are stored only when something could look: before a handler call, in a slow path, and at the block's exit. The value is always that of the last x87 instruction executed, as before. `fdp` depends on a run-time address and is still stored each time.

`b32_jitdiff` now also generates x87 code (loads, stores, arithmetic, `fxch`, `fcomi`, `fcmov`, `fnstsw ax`, and loads that fault) and compares the whole FXSAVE state, which includes `fip`, `fop` and `fdp`. 300,000 programs pass. It found one difference that was the interpreter's: `fld st(i)` from an empty register onto a full stack reported a stack overflow (C1 set) where the hardware reports the underflow alone. The interpreter now matches the hardware.

Same machine and method as part 5 (best of five, one core, 100 frames):

| Workload | Native (64-bit) | 32-bit native | Before | Now | vs 64-bit | vs 32-bit |
|---|---:|---:|---:|---:|---:|---:|
| Game frame, 16 entities, x87 | 0.105 ms | 0.315 ms | 0.97 ms | 0.81 ms | 7.7x | **2.6x** |
| Game frame, 64 entities, x87 | 0.825 ms | 2.07 ms | 7.77 ms | 6.31 ms | 7.6x | **3.1x** |
| Game frame, 256 entities, x87 | 10.1 ms | 21.0 ms | 89.3 ms | 70.0 ms | 6.9x | **3.3x** |
| Game frame, 256 entities, SSE | 10.1 ms | 12.4 ms | 80.6 ms | 75.0 ms | 7.4x | **6.0x** |

Integer code, Lua and zlib are unchanged. What is left in the x87 loop, per iteration of about 25 guest instructions: six page checks of seven host instructions each, three block entries with an instruction-count check, the lazy-flag stores of each `cmp` that ends a block, and a `pushf` after `fcomi`.

## Step 2, part 7: the glue between guest instructions (December 2026)

After part 6 nearly every guest instruction already had its host instruction. The time went to what the translator put between them: a page check before each memory access, stores of the lazy flag state and its evaluation at each conditional jump, a count and a budget test at each block entry, a hash lookup in C between blocks, and loads and stores of guest `xmm` registers around each SSE instruction. This part (PR #21) removes those, one after the other. Figures are medians from `tools/perf_history.py`, one core, all commits interleaved in one session; the ratio is against the same 32-bit code run natively, with the time through bridge32 in brackets.

| Workload | 32-bit native | Part 6 (`bb916ad`) | Memory view (`18005b7`) | Host flags, direct exits (`98ead21`) | Host `xmm` (`b494595`) | End of part 7 (`1583f57`) |
|---|---:|---:|---:|---:|---:|---:|
| Integer | 8.45 ms | 1.9x (16.4 ms) | 1.8x (15.3 ms) | 1.2x (10.0 ms) | 1.2x (10.0 ms) | **1.2x** (9.9 ms) |
| Game frame, 16 entities, x87 | 2.54 µs | 2.7x (6.8 µs) | 2.3x (5.7 µs) | 2.1x (5.3 µs) | 2.1x (5.3 µs) | **2.1x** (5.2 µs) |
| Game frame, 64 entities, x87 | 17.3 µs | 3.0x (51 µs) | 2.4x (42 µs) | 2.1x (36 µs) | 2.1x (36 µs) | **2.1x** (36 µs) |
| Game frame, 256 entities, x87 | 174 µs | 3.4x (588 µs) | 2.6x (443 µs) | 2.0x (348 µs) | 2.0x (350 µs) | **2.0x** (346 µs) |
| Game frame, 16 entities, SSE | 2.10 µs | 3.6x (7.6 µs) | 3.3x (6.9 µs) | 2.9x (6.2 µs) | 2.3x (4.8 µs) | **2.3x** (4.8 µs) |
| Game frame, 64 entities, SSE | 12.7 µs | 4.7x (59 µs) | 3.8x (49 µs) | 3.1x (40 µs) | 2.1x (27 µs) | **2.1x** (26 µs) |
| Game frame, 256 entities, SSE | 102 µs | 6.2x (629 µs) | 5.2x (528 µs) | 3.7x (374 µs) | 1.9x (195 µs) | **1.9x** (194 µs) |
| Lua | 38.7 ms | 5.3x (204 ms) | 3.6x (138 ms) | 2.8x (107 ms) | 2.8x (107 ms) | **2.5x** (95 ms) |

Against a 64-bit build of the same source (not the target; see the top of this file) the end state is 1.15x for integer code, 6.4x and 5.9x for the 16-entity frames, 4.4x and 2.4x for the 256-entity frames, 3.4x for Lua, 1.5x for zlib compressing and 1.3x decompressing (3.1x and 3.2x after part 6). zlib has no 32-bit native reference on this machine. A guest-to-host call went from 35 ns to 26 ns.

These are figures from one Linux machine with a recent Intel CPU. The Windows measurement above (AMD Zen+, made after part 6) showed integer code and the SSE frame costing about twice as much there as here. Repeated at `8da48c6`, the same machine gives 1.3x for integer code, 2.3x for Lua, and 1.7x and 1.9x for the x87 and SSE frames, so that gap has closed.

What changed:

* **Guest memory through a second mapping.** On Windows and Linux the guest's 4 GiB is one memory object mapped twice. The first view is the one the library has always used, with permissions in the flag bytes. The second, the guest view, gets the guest's permissions as host page protection, with pages that hold translated code read-only. Translated code addresses it directly and checks nothing. An access the guest may not make faults on the host; the handler (a vectored exception handler, or a `SIGSEGV`/`SIGBUS` handler that passes on faults that are not from translated code) looks the faulting host instruction up in a table and continues in that guest instruction's slow path, which runs the interpreter's handler and so raises the same precise guest fault or does the self-modifying-code bookkeeping. `BRIDGE32_FASTMEM=0` turns this off and translated code tests the flag bytes inline, as before. CI runs the tests both ways.
* **The instruction count in a host register.** Blocks used to add to a counter in memory and compare it with the budget at every entry. Now a register holds the count and, in its low 16 bits, a countdown to the next budget check. Only backward jumps and indirect jumps take a step of the countdown, so straight-line code and forward jumps pay nothing. A consequence: `b32_cpu_run` with a budget can stop some instructions after it (the header says so).
* **Guest flags in the host's flags.** The status flags stay in the host's flags from one guest instruction to the next, and across block boundaries. A `cmp` and a `jcc` are a `cmp` and a `jcc`, even when a `mov` sits between them or they are in different blocks. The lazy state is written (with `seto` and `lahf`) only before C code or a slow path may look, and the host's flags are rebuilt from the lazy state after a handler changed it. Everything the translator itself adds between guest instructions therefore has to leave the flags alone: it counts with `lea` and tests with `jrcxz`.
* **Operands in place.** `add eax, [esi+8]` is one host `add` of the host register that holds `eax` and the operand's host address; `add [m], eax` is one host read-modify-write instruction. The same for `test`, `inc`, `dec`, `neg`, `not`, shifts, `imul`, `mul`, `setcc`, `cmov`, `movzx`, `movsx`, `xchg`, byte and 16-bit forms, and `ah`/`ch`/`dh`/`bh`. Before, operands were loaded into scratch registers and results stored back.
* **Blocks jump to each other.** A jump or conditional jump with a known target is a host `jmp` or `jcc` straight to the target block's code; a stub finds or translates the target the first time and patches the jump. Returns and indirect jumps look the target up inline in a table in the code arena, and blocks whose slot is taken by another address go to a second table with a different hash. Leaving translated code for the C run loop is now rare: in the Lua benchmark about 3,500 times per run, from 43,500 with one table and from once per block before.
* **Guest `xmm` registers in host `xmm` registers.** While translated code runs, the guest's `xmm0` to `xmm7` and MXCSR are the host's, so an SSE or SSE2 instruction is emitted as it is, with only the address of a memory operand changed. Alignment faults come from the host instruction itself. The state goes back to memory before C code that may look at it. On Windows the host's `xmm6` and `xmm7`, which the calling convention preserves, are saved and restored around this.
* **More instructions inline:** `bt`/`bts`/`btr`/`btc` with a register or immediate bit number, `bsf`, `bsr`, `shld`, `shrd`, `xlat`, `lahf`, `sahf`, `cmc`, `clc`, `stc`, the `loop` family, `stmxcsr`, `movnti`.
* **The call bridge.** Reading one argument returned a union by value, which the compiler stored and loaded again at a different size, a store-forwarding stall on every argument; it writes in place now, and plain 32-bit arguments and results take a short path. That was about a tenth of the Lua benchmark, which calls the C runtime 1.7 million times.

How it was checked. `b32_jitdiff` was widened before each step, until deliberately broken versions of the new code paths (about forty, one at a time) were each caught: byte, 16-bit and high-byte forms, shifts, multiplies and divides, the `loop` family, calls, returns and indirect jumps, short backward loops, accesses that cross into a protected page, SSE and SSE2 (arithmetic, compares, conversions, shuffles, moves, misaligned operands, random MXCSR rounding and exception masks), and the instruction count. After every step 200,000 to 300,000 random programs gave no difference with the guest view, and 100,000 or more without it. The unit tests, golden vectors and real-world DLL checks pass in both modes on Linux (GCC, Clang, ASan and UBSan) and Windows (MSVC) in CI.

What a translated loop looks like now, and what still separates it from the native one:

* **One instruction per memory operand.** The guest address is computed into a 32-bit register first (`lea edx, [esi+8]`), then used as `[r13+rdx]`. That keeps the 4 GiB wrap-around exact. Using `[r13+rsi+8]` directly needs guard areas around the guest view and a fallback for address arithmetic that relies on wrapping (a negative index); that is the next step.
* **Returns and indirect jumps.** Natively a `ret` is predicted by the CPU's return stack. Here it is a table lookup and an indirect jump, about six instructions, and the host's predictor sees one indirect jump per return site. A host `call`/`ret` pair cannot be used as long as translated code keeps the host stack pointer fixed (which Windows' unwind data and the fault handlers rely on).
* **x87 state hand-over.** A call into the built-in C runtime that uses floats, or a handler call for an x87 instruction that is not inline, saves the host's x87 state into the guest's and loads it back. In the Lua benchmark that is about 100,000 hand-overs per run, roughly a tenth of its time.
* **The C runtime and heap themselves.** About 40% of the Lua benchmark's emulated time is outside translated code: the call bridge, the built-in C runtime and the guest heap.
* **The 16-entity frames** spend much of their time in `atan2`, `asin` and the call into the host, where the hand-over and bridge costs above apply; the larger frames, dominated by the scan loop, are at 1.9x to 2.1x.

## Step 2, part 8: the edges of translated code (December 2026)

After part 7 the inner loops were close to the guest's own instructions. What was left sat at the edges: the address of a memory operand, the way out to a host function and back, and the x87 state at calls into the C runtime. This part (PR #26) works on those. Figures are medians from `tools/perf_history.py` as before; the ratio is against the same 32-bit code run natively, with the time through bridge32 in brackets.

| Workload | 32-bit native | End of part 7 (`1583f57`) | Operands in place (`3fef056`) | Host calls, x87 kept (`f00462d`) | Alignment, bridge, `bt`, `fldenv` (`87e9a16`) | Math functions (`17ba346`) |
|---|---:|---:|---:|---:|---:|---:|
| Integer | 8.42 ms | 1.2x (9.9 ms) | 1.2x (9.9 ms) | 1.2x (10.3 ms) | 1.2x (9.9 ms) | **1.2x** (9.9 ms) |
| Game frame, 16 entities, x87 | 2.52 µs | 2.1x (5.2 µs) | 1.9x (4.9 µs) | 1.9x (4.9 µs) | 1.9x (4.9 µs) | **1.6x** (4.0 µs) |
| Game frame, 64 entities, x87 | 17.4 µs | 2.1x (36 µs) | 1.8x (32 µs) | 1.8x (32 µs) | 1.8x (32 µs) | **1.6x** (28 µs) |
| Game frame, 256 entities, x87 | 172 µs | 2.0x (344 µs) | 1.7x (290 µs) | 1.7x (290 µs) | 1.7x (289 µs) | **1.6x** (274 µs) |
| Game frame, 16 entities, SSE | 2.10 µs | 2.2x (4.7 µs) | 2.2x (4.6 µs) | 2.1x (4.5 µs) | 2.1x (4.5 µs) | **1.7x** (3.6 µs) |
| Game frame, 64 entities, SSE | 12.5 µs | 2.1x (26 µs) | 2.0x (25 µs) | 2.0x (25 µs) | 2.0x (25 µs) | **1.7x** (21 µs) |
| Game frame, 256 entities, SSE | 101 µs | 1.9x (193 µs) | 1.7x (176 µs) | 1.7x (171 µs) | 1.7x (171 µs) | **1.55x** (157 µs) |
| Lua | 37.0 ms | 2.5x (93 ms) | 2.4x (88 ms) | 2.1x (76 ms) | 1.9x (70 ms) | **1.9x** (70 ms) |

Against a 64-bit build of the same source the end state is 1.1x for integer code, 4.9x and 4.4x for the 16-entity frames, 2.6x for Lua, 1.4x for zlib compressing and 1.2x decompressing. A guest-to-host call went from 26 ns to 18 ns. The Lua figure moves by a few percent with where blocks happen to land in the code arena (one commit inside this part measured 77 ms and the next 70 ms without touching Lua's paths).

On Windows, CI now runs `b32_bench_native32_dll` and `b32_bench` on the same MSVC-built DLL files in every run (AMD EPYC 7763). Two runs at the end of this part gave 1.1x to 1.3x for integer code, 1.3x to 1.6x for the x87 frames, 1.3x to 1.9x for the SSE frames, 1.1x to 1.2x for zlib and 1.8x to 2.0x for Lua. Lua was at 2.2x before `bts` on memory went inline. The Zen+ measurement in the README was repeated after this part (integer 1.3x, Lua 2.3x, frames 1.7x and 1.9x).

What changed:

* **Memory operands in place.** An operand at a register plus a constant under 32 KiB is addressed as view + register + constant, with no instruction before it. Natively such a sum wraps at 4 GiB; here it would leave the guest view. So the view has address space reserved and inaccessible at both ends: an access that should have wrapped faults, and the slow path does it with the wrap. `b32_jitdiff` has cases with registers near 0 and near 4 GiB for this. Pushes use the same form.
* **`fdp` once per run of x87 instructions.** The x87's last-operand pointer was stored after every x87 instruction with a memory operand. It is now stored like `fip` and `fop`: by the last such instruction before anything can look.
* **Host functions called from translated code.** A call to a host function that may run guest code itself used to leave translated code for the run loop. It now runs from a shared routine, which goes on at wherever the function left `eip`, unless the function asked for a stop or translated code was dropped meanwhile.
* **The x87 state stays across built-ins that do not use it.** The C runtime's string, memory and heap functions have nothing to do with the x87, so the guest's state stays in the host's x87 across them. Should one of them fault, the state is taken back before the run ends (`b32_jit_sync`).
* **Math functions.** `sqrt`, `atan2`, `sin` and the others take their arguments from the guest's stack and return a float in `st(0)`. When the guest's register stack is empty, which it is at nearly every call, the function gets the x87 as it is, with the host's control word; the guest's control, status and tag words are saved with `fnstenv` and put back with `fldenv`, and translated code pushes the result. That replaces `fnsave`, a conversion to the software format, a conversion back and `frstor`. The host's function may use the x87 itself. This is what moved the game frames.
* **Blocks start on a 64-byte boundary.** With 16- or 32-byte alignment the integer benchmark varied between 9.7 ms and 14.3 ms depending on where its inner loop landed.
* **More instructions inline:** `bt`/`bts`/`btr`/`btc` with a register bit offset on memory (the guest view's reserved ends are 256 MiB, as far as such an offset reaches), `fnstenv` and `fldenv`. MSVC's C runtime uses all of them.
* **The software x87** now masks the reserved bits of a loaded control word as CPUs do, and `fyl2xp1` with a zero or infinite `y` and `x` at or below -1 gives what CPUs give. Both were found by the wider tests.

Tried and not kept: guest `call` and `ret` as host `call` and `ret`, with a check of the return address at each return site, so that the CPU's return predictor works. It passed every test, and the pairs matched (16 misses in 7.5 million returns of the Lua benchmark), but Lua ran 4% slower and integer code 2% slower on the Intel machine: its predictor already handles the table jump, and the frame and the check cost more than the lookup they replace. It was then measured on the older AMD desktop (Zen+) behind a switch: Lua took 176 ms either way, and calls from guest code to the host were 25% slower with it. So return prediction is not what separates that machine from the Intel one, and the experiment (PR #29) was closed without merging.

Where the Lua benchmark's time goes now, by part of the script, against the same part run natively as 32-bit code: recursive calls 1.4x, the math loop 1.5x, an integer loop (64-bit arithmetic and a division) 1.9x, the sort 2.0x, string formatting 2.7x. The last two are dominated by calls into the C runtime (`strcoll`, `snprintf`, the heap, critical sections): about 18 ns each here against one or two natively, and in the formatting part about a third of the time is on the host side of the bridge.

## Step 2, part 9: the way into the C runtime (December 2026)

Part 8 ended with Lua at 1.9x on the Intel machine and 2.3x on the Zen+ desktop, and with the remark that a third of the string formatting time was on the host side of the bridge. A sampling profile of the whole Lua run, taken only while guest code or a function it called was running, made that exact: 27% of the run was host C code, and most of that was not the C runtime's work but the way to it.

| Where (share of the Lua run) | Before |
|---|---:|
| The call bridge's `dispatch` (argument copy, result) | 7.3% |
| The trap handler in front of it | 3.4% |
| `b32_mem_host_ptr` (the bridge checking the argument area) | 2.0% |
| `strcmp` and its page checks | 3.8% |
| The host's `memcpy`, `strlen` and the like | 4.0% |
| The heap | 2.1% |

The run makes 1.24 million such calls: `strcoll` 303,000, `EnterCriticalSection` and `LeaveCriticalSection` 187,000 each, `memcpy` 140,000, then `strspn`, `strchr`, `strlen`, `realloc` and others. This part (PR #30) changes three things.

* **Direct calls.** A built-in function that is a leaf (it never runs guest code) and takes plain 32-bit arguments from the stack is now called by translated code itself. The call site checks that the arguments lie in one readable page, copies them into the `b32_cpu`, and a shared routine (`call_fn_dir`) calls the function with the registers C expects. The trap handler, `dispatch` and the lookup of the argument area are not run at all. Arguments across a page boundary, other signatures and functions the host registers take the path they took before.
* **The x87 state at heap calls and string instructions.** The MSVC-built Lua links its C runtime statically, so its `malloc` is `HeapAlloc`, which was not on the list of leaves: each call left translated code and saved the whole x87 state, and the next x87 instruction loaded it again. The heap functions and `FlsGetValue`/`FlsSetValue` are leaves now. The same happened at every string instruction, because those still run through their handlers: 40,000 times per run at one `stosd` of the C runtime's `memset`. Their handlers have no business with the x87, so the state now stays in the host's x87 across them.
* **Single `movs` and `stos` inline,** with the step taken from DF at run time. With `rep` they still go through the handler, which copies or fills whole ranges at once.

| Workload | 32-bit native | Before (`17ba346`) | After (`bda1519`) |
|---|---:|---:|---:|
| Lua (MinGW build, calls bridge32's C runtime) | 36.9 ms | 1.93x (71.2 ms) | **1.61x (59.4 ms)** |
| integer | 8.43 ms | 1.17x (9.86 ms) | 1.18x (9.91 ms) |
| game frame, 16 entities, x87 | 2.53 µs | 1.60x (4.05 µs) | 1.60x (4.04 µs) |
| game frame, 16 entities, SSE | 2.09 µs | 1.73x (3.61 µs) | 1.74x (3.63 µs) |

The MSVC-built Lua DLL, which the Windows CI job times, went from 76 ms to 64 ms on the same machine (single runs outside `perf_history.py`). By part of the script the MinGW build is now at 1.4x for recursive calls and for the math loop, 1.6x for an integer loop and for the sort, and 1.7x for string formatting (2.0x and 2.7x for the last two before).

After this change 14% of the Lua run is host C code, and it is the functions' own work: `strcmp`, the heap, `strlen`, `memcpy`. The profile of translated code is flat: no stretch has more than 3% of the samples.

## Step 2, part 10: math functions without any x87 state traffic (December 2026)

Part 8 had replaced the whole-state save and restore around `sqrt`, `atan2` and the other math functions with `fnstenv` and `fldenv`. Timings of the Lua script's parts on the Zen+ desktop (`--lua-script`, added for this) showed that this was still the expensive part there: a loop of `math.sqrt` ran at 1.9x against 1.4x on the Intel machine. Both instructions are microcoded and take a hundred cycles or more on some CPUs.

They are only needed because the host function might use the x87 itself. On an x86-64 host it does not: the compiler and the math library work in SSE registers. So such a function (leaf kind 4) is now called with the guest's x87 state left exactly where it is, and translated code pushes the result with one `fld`. If the guest's register stack is full, that `fld` overflows the way the guest's own would, which is also what the interpreter does. MinGW's math library is the exception, as much of it is x87 code; on a MinGW host only `sqrt` (computed with `sqrtsd` in `msvcrt_math.c` now) and `fabs` take the new path, and the rest keep the `fnstenv`/`fldenv` one. Test `win32.x87_fp_direct` calls every function with the register stack empty, partly filled and full, and compares the JIT with the interpreter; a host function that did use the x87 would show there.

| Workload | 32-bit native | Before (`bda1519`) | After (`08888a7`) |
|---|---:|---:|---:|
| game frame, 16 entities, x87 | 2.55 µs | 1.58x (4.04 µs) | **1.17x (2.98 µs)** |
| game frame, 16 entities, SSE | 2.09 µs | 1.74x (3.63 µs) | **1.22x (2.55 µs)** |
| game frame, 64 entities, x87 | 17.4 µs | 1.61x (28.0 µs) | 1.37x (23.9 µs) |
| game frame, 64 entities, SSE | 12.4 µs | 1.72x (21.3 µs) | 1.37x (17.0 µs) |
| game frame, 256 entities, x87 | 173 µs | 1.59x (275 µs) | 1.50x (259 µs) |
| game frame, 256 entities, SSE | 102 µs | 1.55x (158 µs) | 1.39x (141 µs) |
| Lua | 37.5 ms | 1.59x (59.7 ms) | 1.63x (61.2 ms) |
| integer | 8.45 ms | 1.17x (9.89 ms) | 1.17x (9.85 ms) |

The Lua difference is within the run-to-run spread (four alternating pairs of runs gave 59.5 to 61.1 ms before and 58.9 to 61.5 ms after).

An integer pass was looked at as well. The poll check at each backward jump (three host instructions) costs the integer benchmark 4% (9.8 ms to 9.4 ms with it removed as an experiment); the rest of its 1.17x is the instruction count and the split of the loop into blocks. Nothing was changed there.

## Step 2, part 11: jump tables, and what is left in tight loops (December 2026)

**Jump tables.** A jump through a table of code addresses, `jmp [table + index*4]` or `mov reg, [table + index*4]` followed by `jmp reg`, is how a compiler builds a `switch` and how an interpreter such as Lua's dispatches every instruction it runs. Translated code loaded the target from the guest's table and then had to find the host code for it in the eip table: a hash, a load, a compare and a second load, ten host instructions with the poll. The guest's table now has a shadow: the 4-byte guest slot at address `a` has an 8-byte host slot at `shadow + 2*a` that holds the address of the host code for the eip in the guest slot. The jump is one indirect jump again.

The shadow is 8 GiB of reserved address space per JIT, of which a guest page's two host pages exist only while the guest page is mapped, readable and not writable. The first jump into a page without them faults; `b32_jit_run` then makes them, with every slot leading to a routine that looks the block up as before and fills the slot. The page counts as a page with translated code from then on, so a write to it, or a change of its protection or mapping, flushes the translator and the shadow with it. A jump whose table is on a writable page is patched to take the old way. Only operands that are certain to be 4-byte aligned take part (no base register, a scale of 4 or no index, an aligned displacement), since a misaligned slot would read across two host slots. Test `cpu.jump_tables` runs all the forms against a model, with the tables changed between runs by host writes and under lifted protection, in one run and in slices.

**Leaves.** A Lua built with a C runtime of its own (the WinLibs GCC 16 build measured on the Zen+ desktop) formats numbers in guest code and calls `__p___mb_cur_max`, `WideCharToMultiByte` and `MultiByteToWideChar` several times per number. Those and about forty more conversion and classification functions are leaves now, so such a call no longer ends the block and saves the whole x87 state.

**`idiv`.** After `cdq`, the usual case, the dividend is a 32-bit value and the 32-bit host `idiv` cannot overflow; it runs instead of the 64-bit one, which is two to three times slower on most CPUs. None of the tracked workloads divides this way often enough to show it.

| Workload | 32-bit native | Before (`08888a7`) | After (`7c046e3`) |
|---|---:|---:|---:|
| Lua | 36.9 ms | 1.58x (58.2 ms) | **1.51x (55.9 ms)** |
| Lua part: function calls | | 14.3 ms | 13.1 ms |
| Lua part: integer loop | | 53.9 ms | 50.1 ms |
| Lua part: `tostring` in a loop, WinLibs build | | 27.2 ms | 24.7 ms |
| Lua part: `string.format`, WinLibs build | | 39.6 ms | 36.9 ms |
| integer | 8.40 ms | 1.17x (9.81 ms) | 1.17x (9.85 ms) |
| game frames, zlib | | | unchanged |

**What is left in tight loops.** The hot loop of the SSE game frame (a distance test over pairs of entities) is three blocks and about 30 host instructions per pass where the native code has about 19. The extra ones were removed one kind at a time as experiments, to see what each costs:

| Per pass | Host instructions | Cost |
|---|---:|---|
| the check that the guest's SSE state is in the host's registers, once per block that uses SSE | 3 | 3 to 5% of the SSE frames |
| the instruction count, one `lea` per block | 3 | 2% of the integer benchmark and the SSE frames, nothing measurable elsewhere |
| the poll at backward jumps and indirect exits | 3 each | 4% of the integer benchmark, 5% of Lua |
| the second jump of a block that ends in a conditional jump | 1 to 2 | not measured alone |

Each is a few percent and each is there for a reason (exact instruction counts and budgets, a stop within a bounded time, lazy loading of the float state), so none was removed. Translating a block together with the blocks it falls through to was considered and not built: on this loop it saves one jump per pass, because the loop's other two transfers are taken conditional jumps, which already go straight to their block. Lua's string formatting and sort are flat profiles of small functions; the return through the eip table is the largest single item there, and pairing calls with returns on the host stack was measured in part 8 at 2 to 4% on Intel and nothing on Zen+.

## Step 2, part 12: switches for two open questions, and math on MinGW hosts (December 2026)

**The Zen+ desktop at part 11's code** (`81b54cc`): Lua 2.07x to 1.88x, function calls 1.26x to 1.12x, sort 2.17x to 2.07x, `string.format` 2.45x to 2.27x, integer 1.26x, zlib 1.23x and 1.18x, frames between 1.19x and 1.85x as before. One part got slower there: the integer loop, 1.38x to 1.71x (82 ms to 101 ms, on each of seven runs), where the Linux machine measured 54 ms to 50 ms for the same DLL. That loop's dispatch is a single jump through the shadow table. Why that costs more on Zen+ is not known yet. `BRIDGE32_JIT_SHADOW=0` turns the shadow off (jump tables go through the eip table again), so the same binary can be timed both ways on that machine.

**The x87's last-instruction pointers.** Every x87 instruction that is not a control instruction records its address (`fip`), its opcode (`fop`) and its operand's address (`fdp`); `fnstenv`, `fnsave` and `fxsave` show them. Translated code defers these stores to the end of a run of x87 instructions, but a block that uses the x87 still pays two to four of them. Intel CPUs since Haswell and AMD's Zen record the opcode and the operand address only for an instruction that raises an unmasked exception, so the same code run natively does not pay for them. `BRIDGE32_X87_POINTERS=fault` models that: the interpreter records `fop` and `fdp` only while an x87 exception is unmasked, and inline x87 code, which runs only with all of them masked, stores `fip` alone. Off by default; whether it becomes the default is the owner's decision.

| x87 game frame | Default | `BRIDGE32_X87_POINTERS=fault` |
|---|---:|---:|
| 16 entities | 2.93 µs | 2.86 µs |
| 64 entities | 23.5 µs | 22.3 µs |
| 256 entities | 252 µs | 237 µs |

**Math functions on a MinGW host.** Part 10 called the C runtime's math functions with no x87 state saved, except on a MinGW-built host, whose own math library is x87 code; there every `asin` or `tan` still paid `fnstenv` and `fldenv` twice. The benchmark's game frame calls `asin` once per entity, which is a large part of why the small frames are at 1.6x to 1.85x on the Zen+ desktop (a MinGW build) and at 1.2x on the Linux machine. On a MinGW x86-64 host `msvcrt_math.c` now calls the Windows C runtime's functions through the import table instead of libmingwex's. Those are SSE code, as on an MSVC host, and they are what a guest that imports `asin` from `msvcrt.dll` asks for. Each one is tried once with the x87 register stack full; only a function that leaves the eight values, the stack top and the error bits untouched is called the new way, and the others keep the old path. The reference side of the benchmark and of the Lua test is compiled with `tests/harness/crt_math.h` on such a host, so both sides call the same functions. This part could only be compiled here (with the MinGW-w64 cross compiler), not run: CI has no MinGW-built host, so the Zen+ desktop is where it is tested and timed.

**`pop`** is two host instructions instead of three (the load goes straight to the guest register). No measurable change.

## Step 2, part 13: loops (December 2026)

The 256-entity x87 frame spends its time in a loop over pairs of entities: three blocks, 25 guest instructions, and 48 host instructions where the same code run natively has 27. The 21 extra ones were two tests for the x87 state (8), stores of `fip`, `fop` and `fdp` (6), three counts (3), the poll (2) and three jumps between blocks. The arithmetic itself is the guest's, instruction for instruction, so on a CPU that retires three or four instructions a cycle the ratio of the instruction counts is close to the ratio of the times: 1.5x. This part removes most of the extra ones.

**The poll ahead of the compare.** A block that ended in a `jcc` back to a loop's top tested for the poll after the `jcc`, because a stop there has a simple meaning (the jump is done). That made every trip around a loop a `jcc` not taken, the test, and a `jmp`. The test now comes ahead of the compare (it does not touch the flags), where a stop means that the last two instructions of the block have not run: the stub that handles it takes them off the count and gives the compare's address as the place to go on. The `jcc` then goes to the loop's top itself. Measured on the Linux machine (interleaved runs in one session): integer 9.6 ms to 9.3 ms, Lua 59.5 ms to 54.5 ms, the 256-entity frames 259 µs to 232 µs (x87) and 141 µs to 131 µs (SSE). On the Zen+ desktop (`ef569ea` against `99e987b`): integer 1.26x to 1.18x, zlib 1.23x and 1.15x to 1.16x and 1.11x, the SSE frames 1.46x and 1.50x to 1.38x and 1.39x (64 and 256 entities), Lua 1.92x to 1.87x; the x87 frames did not move there.

**Units.** A block was translated on its own, and what it knew about the x87 and MXCSR state (whether the host's registers hold the guest's) ended with it, so each block that used the x87 tested for it again. A block is now translated together with blocks it leads to: the way on from a `jcc` follows directly, a `jmp`'s target comes next, and the block a `jcc` jumps to follows later in the same run of host code, breadth first, up to 24 blocks or 1 KiB of host code. Inside such a unit jumps go straight to their targets with no stub to resolve, and the state is known, so a block reached with the x87 state loaded has no test. A loop that is first entered without that knowledge gets its blocks twice: the jump back from the end, where the state is known, goes to a second copy of the loop's top that counts on it, and from then on the loop runs in the second copy with no test at all. Host code that counts on no state is the host code of its block for every other way in, so integer code exists once, as before; without that rule the Lua benchmark's code grew from 1.4 MB to 6.6 MB and nothing was gained. When the way on from a `jcc` is to code the unit already has, the `jcc` is turned around so that it goes there and its own target follows. Measured the same way: x87 frames 8 to 10% faster, SSE frames 5 to 8%, Lua about 3%, integer and zlib unchanged.

Translated code used to come back to the run loop the first time it took each jump, to have it resolved. Inside a unit it does not, so a run with a budget of 1 no longer stops after the first block: the instruction tests, which run one instruction per block that way, set `BRIDGE32_JIT_UNITS=0`. The documented rule (a budget is checked at backward and indirect jumps) has not changed.

**Calls and returns inside a unit** were tried and are not in: a `call` went on into the function, and the `ret` compared the address it found with the call's and went on after the call. Every call site then has its own copy of what it calls; the Lua benchmark's code grew to 4.8 MB and its time did not improve.

**`fop` and `fdp` as current CPUs record them** is now the default, by the owner's decision on the question part 12 left open (`BRIDGE32_X87_POINTERS=exact` for the other). On the Zen+ desktop the switch was worth 2.8%, 3.7% and 6.3% on the x87 frames of 16, 64 and 256 entities.

Together, on the Linux machine (`b878632` against `7c046e3`, `tools/perf_history.py`, median of seven):

| | Before | After |
|---|---:|---:|
| Integer | 1.17x (9.88 ms) | 1.16x (9.83 ms) |
| Lua | 1.60x (60.2 ms) | 1.50x (56.3 ms) |
| x87 frame, 16 / 64 / 256 entities | 1.17x / 1.37x / 1.50x | 1.09x / 1.15x / 1.21x |
| SSE frame, 16 / 64 / 256 entities | 1.22x / 1.36x / 1.39x | 1.16x / 1.20x / 1.25x |

The pair loop is now 31 host instructions for the 27 of the native code: one count per block and the poll are what is left.

**The Lua integer loop on Zen+** (part 12's open question): with the shadow off it runs in 78 ms there (1.31x), with it in 102 ms, and a variant that loads the shadow's slot into a register and jumps through the register is as slow as the jump through memory. So it is not the form of the jump. What differs otherwise is what runs ahead of it (the route through the eip table has a taken `jecxz` there); a variant with such a jump was built for timing, and its result decides whether the shadow stays on for that CPU. Function calls are faster with the shadow there (27.5 ms against 31.3 ms), and the whole Lua script is the same either way.

**What is left.** In the Lua profile about 10% of the host instructions in translated code are the per-block counts, 6% the poll at returns and indirect jumps, and every return goes through the eip table (9 host instructions and an indirect jump, once per 50 guest instructions). Candidates: counts added up along the paths inside a unit, and a table for returns that is indexed with the address itself. Part 14 does both.

## Step 2, part 14: returns, counts, and the Zen+ desktop at part 13 (December 2026)

**The Zen+ desktop at part 13's code** (`68b76d2`, against native 32-bit): integer 1.16x, Lua 1.60x, x87 frames 1.22x / 1.12x / 1.10x, SSE frames 1.35x / 1.30x / 1.27x, zlib 1.19x and 1.10x. Lua gained 12% from units there, where the Linux machine gained 3%. Timed with and without units (`BRIDGE32_JIT_UNITS=0`): Lua 9% faster with them, SSE frames 6 to 9%, the 16-entity x87 frame 5%; the 256-entity x87 frame 4% slower (not understood; its loop is the one counted in part 13). The Lua integer loop, slower since part 11, is now fastest with the shadow on (75.8 ms; 84.6 ms with it off; 82.4 ms with a taken `jecxz` put ahead of the shadow jump as an experiment). So what that CPU objected to was the code around the dispatch as it was then, not the jump through the shadow, and the experiments were removed.

**Returns and indirect jumps.** A `ret`, an indirect `call` or `jmp` looked its target up in the direct-mapped eip table: take the low 16 bits, load the tag, compare, jump through the table, with a `jecxz` taken on the way. In the Lua benchmark one guest instruction in 50 is one of these, and each cost 11 host instructions. There is now an eip map with an 8-byte slot for every eip, at `emap + 8*eip`: 32 GiB of address space reserved, a host page of it (512 slots) committed when a jump first wants one of them. The jump is `jmp [emap + eip*8]`, with the map's address loaded ahead of it. A slot that has not been filled leads to a routine that finds the block in the eip tables and stores its address; a jump to a page that is not there faults, and the run loop makes the page. A flush decommits what was committed. `BRIDGE32_JIT_EIPMAP=0` keeps the old lookup. On the Linux machine Lua is 6% faster (`string.format` 7%, sort 4%, math 3%); on the Zen+ desktop 3% (sort 6%, the two scripts that format numbers 5% and 9%), and guest-to-host calls 6% cheaper. A first version committed 32 KiB per guest code page, and the unit tests' peak commit on Windows went from 60 MB to 118 MB; hence the single pages.

**One count per chain.** Each block added its instruction count to `r12` on the way out. Where the translator knows the x87 or MXCSR state, the code belongs to this unit alone, and a block that goes on inside the unit now leaves its count to the next block: the three blocks of a pair loop count once, at the jump back. A slow path or an exit adds what is outstanding first (and a slow path that comes back takes it off again). Code that counts on no state is shared with every other way into its block, which expects nothing outstanding, so integer code counts per block as before. Linux: the SSE frames of 64 and 256 entities 5% and 10% faster; the x87 frames do not move, their loop being bound by the x87's latencies by now.

**`dec` and `jz` for the poll** was tried here and taken out in part 15: where the instruction ahead of a loop's `jcc` is register-only and sets the flags whatever they were, the test for the poll was `dec r12w` and `jz`, with a stub that ran the instruction itself before a stop.

On the Linux machine (`01125dc` against `b878632`, median of seven):

| | Before | After |
|---|---:|---:|
| Integer | 1.17x (9.83 ms) | 1.18x (9.95 ms) |
| Lua | 1.51x (56.6 ms) | 1.43x (53.8 ms) |
| x87 frame, 16 / 64 / 256 entities | 1.09x / 1.15x / 1.21x | 1.09x / 1.16x / 1.21x |
| SSE frame, 16 / 64 / 256 entities | 1.17x / 1.21x / 1.26x | 1.14x / 1.15x / 1.13x |

Every figure but Lua is now between 1.1x and 1.2x here.

## Step 2, part 15: four things that did not pay (December 2026)

Each of these was built, passed every test on both machines, and was timed on the cloud Xeon and on the Zen+ desktop. None stayed. The code after this part is part 14's without the `dec` and `jz` poll test.

**Shorter poll tests in loops.** `dec r12w` and `jz` in place of `movzx` and `jrcxz` (part 14) made the integer benchmark 3.5% slower on the Zen+ desktop; `test r12w, r12w` and `jz` after a count that takes the step, 9% slower. A second version left the loop's layout alone (the first could invert a loop's closing `jcc`) and covered loops that end in a compare with memory, by loading the operand first: on the Zen+ desktop integer code was level with it and 9% slower with the memory form switched off, the SSE frames 1 to 2% faster, the x87 frames 1 to 3% slower, zlib's uncompress 4% faster. The same loops got the same test in both settings, so the 9% is where the code happened to land, not the test. On the Xeon all forms were within noise of each other. A wash, so the one form that has always been there stays.

**One count per chain in integer code.** Part 14's rule for floating-point code, extended to code that counts on no state: either a block that is reached with something uncounted gets a copy of its own (code 20% larger; integer 4 to 6% faster, Lua 4% slower), or its one copy expects a fixed amount and other ways in adjust `r12` (no more code; no gain for integer, the SSE frames up to 10% slower, since the adjustments land on hot edges). The bound was measured first: with no counts at all outside poll sites, integer code is 9% faster and Lua 2 to 6%.

**Guest calls and rets as host calls and rets.** A `ret` is an indirect jump through the eip map, which the host predicts as an indirect jump and not with its return stack. A Lua loop that only calls a C function runs at 1.4x, against 1.13x for a loop of Lua-to-Lua calls, which made this the suspect. So: every guest `call` a host `call`, every guest `ret` a host `ret`, the code after the host call checking that the guest's return address is the expected one; host return addresses on a stack of their own per CPU, C called on the thread's stack, the stack started again from the poll past 64 KiB, the host's predictor kept even at entry and at the end of a run. It worked on both machines, Windows included. Xeon: Lua 3% slower, zlib 2% faster. Zen+: Lua the same, the frames 2 to 6% slower, guest-to-host calls 19% slower. Both CPUs predict the indirect jump of a `ret` well enough; what the scheme adds (a test for the poll at every call, a check after every return) costs more than the return stack saves.

**The host's MXCSR left alone when it already matches the guest's.** Saves two `ldmxcsr` for every host function called from SSE code. No row moved on either machine.

**What the Zen+ desktop says about the SSE frames.** Through bridge32 the 256-entity SSE frame is faster than the x87 one in absolute time (17.8 ms against 28.7 ms for 100 frames); its ratio is worse (1.25x against 1.06x) because the native SSE code runs at about 9.5 billion instructions a second there and the x87 code at 6.5 billion. Native x87 code is held back by the x87 unit and bridge32's extra instructions fit in the slack; SSE code runs near the core's full width, so each extra host instruction shows. The frame's inner loop is 19 guest instructions and 22 to 23 host ones: the three extra are the count and the poll test. The Xeon's wider core absorbs them (1.13x).

**Where Lua's time goes, part by part** (Zen+ desktop, against the same DLL run natively): Lua-to-Lua calls 1.11x, an integer loop 1.25x, a float loop with `math.sqrt` 1.46x, a sort of strings 1.69x, string formatting 1.80x. No instruction on those paths goes to a handler, and the x87 state is loaded a few dozen times in a whole run. Formatting calls 23 host functions for every string (critical sections, `memcpy`, `strlen`, `strchr`, `realloc`, `localeconv`); on the Xeon 19% of its time is in those functions and 5% in the way in and out of them.

Linux machine, `d8019ad` against part 14's `2eb251d` (median of seven): integer 1.16x (9.8 ms), Lua 1.40x (52.6 ms), x87 frames 1.09x / 1.14x / 1.21x, SSE frames 1.13x / 1.15x / 1.13x: the same as part 14 within noise, as it should be. Zen+ desktop at the same code: integer 1.17x, Lua 1.62x, x87 frames 1.12x / 1.09x / 1.06x, SSE frames 1.29x / 1.28x / 1.25x, zlib 1.18x and 1.10x.

## Step 2, part 16: a loop that tests for the poll every other time round (December 2026)

A loop's jump back takes a step toward the next poll and tests for it: a `movzx` and a `jrcxz` on every iteration, beside the `lea` that counts. Part 15 tried to make the test shorter. This part makes it rarer.

**Copies.** A jump back inside a unit may put its step off: it jumps to a second copy of the code it would have jumped to, and takes no step and makes no test. The copy is marked as one step behind (`gen` in the unit's block key). It may not put off another, so at its own jump back it takes the step and tests, and goes to the first copy again. A loop then runs its two copies in turn and tests every other time round. A jump out of the loop (to an address past the jump that put the step off, kept as `top`) goes to ordinary code, which is behind nothing; a jump that leaves the unit from a copy without having met a test takes the step itself. So every way round any loop still meets a test, by the same argument as before: a cycle needs a jump back, and of two jumps back in a row the second tests.

**Units twice the size.** The copies need room, so a unit now holds 2048 bytes of host code and 48 blocks (1024 and 24 before). The larger unit alone was level or slightly better everywhere on both machines.

**What was timed and left out.** The experiment (`3c5044d`) had switches, and the Zen+ desktop timed six settings (below). Copies of x87 and SSE loops cost the frames 2 to 3% there and gained nothing elsewhere, so the merged code copies only loops in code that counts on no x87 or MXCSR state. Four copies in place of two made integer code 4% faster there and the SSE frames up to 8% slower. A copy that also takes on the first copy's instruction count (so that the first has no `lea` either) was level for one-block loops and made the frames 7 to 10% slower for loops of several blocks, on the Xeon: each way round such a loop arrives with a different count, and each count is another copy. One more thing was tried for Lua on the Xeon and dropped as not measurable: the call to a built-in C function made at the call site and not in a shared routine (13 instructions and an indirect jump fewer for each call).

**Where Lua's time goes on the Xeon,** from samples of the whole script: 15% is in host C code (string compares 5%, the argument checks of the string functions 4%, the heap 3%), 10% in the translated side of calls to it (the import's stub and its thunk 5%, the shared call routine 5%), and the rest in translated Lua code, where no block or loop stands out. Its parts against native: calls 1.21x, integer loop 1.46x (a third of it one 64-bit `div`), math 1.18x, sort and `string.format` 1.47x.

Zen+ desktop, `3c5044d` in six settings (emulated time, min of seven interleaved rounds; ratio to the same code run natively):

| | PR 37's rules | larger units only | copies of every loop | four copies | copies of x87/SSE loops only | units of 4096 bytes, 64 blocks |
|---|---:|---:|---:|---:|---:|---:|
| integer | 1.16x | 1.16x | 1.17x | 1.12x | 1.16x | 1.18x |
| x87 frames, 16 / 64 / 256 | 1.13x / 1.08x / 1.07x | 1.15x / 1.07x / 1.05x | 1.16x / 1.11x / 1.08x | 1.19x / 1.12x / 1.08x | 1.15x / 1.10x / 1.07x | 1.19x / 1.13x / 1.14x |
| SSE frames, 16 / 64 / 256 | 1.29x / 1.27x / 1.24x | 1.29x / 1.28x / 1.22x | 1.28x / 1.28x / 1.26x | 1.30x / 1.31x / 1.32x | 1.30x / 1.29x / 1.27x | 1.24x / 1.25x / 1.22x |
| zlib compress / uncompress | 1.18x / 1.09x | 1.18x / 1.08x | 1.14x / 1.06x | 1.16x / 1.05x | 1.17x / 1.11x | 1.17x / 1.07x |
| Lua (min; medians 129, 125, 123, 125, 125, 121 ms) | 1.61x | 1.58x | 1.48x | 1.54x | 1.58x | 1.54x |

Lua's parts there with copies of every loop, against PR 37's rules: calls 1.11x (1.11x), integer loop 1.20x (1.25x), math 1.31x (1.46x), sort 1.63x (1.70x), `string.format` 1.77x (1.81x). The merged setting, copies of integer loops only (`714853d`, medians of seven, a later session): integer 1.15x, x87 frames 1.08x / 1.06x / 1.04x, SSE frames 1.27x / 1.24x / 1.22x, zlib 1.13x and 1.05x, Lua 1.53x. Interleaved with the copy-every-loop build it is 2 to 3% faster on the x87 frames and the 256-entity SSE frame, 1.5% on integer code, level on zlib, and 3% slower on the Lua median, which is inside that row's spread.

Linux machine, `738448b` against part 15's `710ec5e` (median of seven): integer 1.12x (9.5 ms; 1.16x), Lua 1.38x (51.6 ms; 1.42x), x87 frames 1.08x / 1.15x / 1.20x (1.09x / 1.14x / 1.20x), SSE frames 1.15x / 1.16x / 1.13x (1.16x / 1.19x / 1.15x), zlib uncompress 2% faster, guest-to-host calls 18.0 ns (18.8 ns).

## Step 2, part 17: the x87 state across an embedder's function, `fip` across blocks, runs of pushes (December 2026)

A profile of the 256-entity SSE frame, by samples of the translated code, put 7% of its time in two instructions, `fnsave` and `frstor`, and another few percent in the C code that converts the x87 image both ways. The frame calls the host's `trace` function for every fourth entity, and computes an `atan2` on the x87 in between. A function the embedder registers is not a leaf (it may call back into the guest), so every such call saved the guest's whole x87 state to the `b32_cpu` and the next x87 instruction loaded it again. The x87 frames paid the same on every `trace`.

* **An embedder's function is called with the x87 state left where it is.** A function registered with a signature (`b32_process_add_import_sig`, `b32_process_host_callback`) gets plain C arguments, and can reach the guest's x87 state only through the API. So the call now parks the state as the leaf math functions of part 10 do (`fnstenv`, and nothing more when the register stack is empty, as it is at nearly every call), and `b32_jit_unpark` takes it back in the three places C code can need it: at the start of a nested run, in `b32_cpu_get_fxstate`/`b32_cpu_set_fxstate`, and in `b32_cpu_fpu_push`/`b32_cpu_fpu_pop`. The built-in Win32 functions, which look at the `b32_cpu` directly, keep the full save. The API is unchanged. `bridge.callback_x87` tests a callback that calls guest code and reads the state, with the register stack empty and not.
* **The x87's `fip` stays pending across blocks of a unit.** In the default pointer mode the address of the last x87 instruction is stored only where something can look at it. It was still stored at the end of every block; with those stores removed by hand the x87 frames ran 5 to 7% faster. Now the pending address is part of the key of a block's copy in the unit, and is carried over a jump or branch when every block it can reach has an x87 instruction of its own. Slow paths, polls and exits from the unit store it.
* **A run of pushes and pops moves `esp` once.** Each push and pop was a store or load and a `lea` on `esp`, one after the other, where the host's stack engine hides that chain in native code. Within a run the stack accesses now carry the offset and the `lea` comes once, folded into the `ret` or `call` when one ends the block. A slow path that starts inside a run (a stack page that is not there) brings `esp` up to date first; `cpu.push_run_fault` tests that.

Linux machine, `b67302a` against `738448b` (medians of seven, same run): x87 frames 0.98x / 1.04x / 1.09x of native 32-bit for 16, 64 and 256 entities (1.09x / 1.15x / 1.20x), SSE frames 1.02x / 1.07x / 1.11x (1.15x / 1.14x / 1.14x), Lua 1.36x (51.0 ms; 1.40x), integer 1.14x (9.6 ms; 1.13x, the same code path, so this is the run's spread). Lua's parts gain 1 to 5% from the pushes and pops (sort 4%, `string.format` 5%, the integer loop 3%, calls 1%).

Zen+ desktop, the first two changes (`d70bef3` with its experiment switched off, medians of seven) against main before them in the same session: x87 frames 1.04x / 1.01x / 1.02x (1.09x / 1.05x / 1.03x), SSE frames 1.20x / 1.17x / 1.17x (1.29x / 1.24x / 1.21x), integer 1.17x (1.16x), zlib 1.13x and 1.05x (the same), Lua inside its spread (minimums 116 to 120 ms in every setting, 1.5x). A host-to-guest call measured 4 to 8% slower there (122 ns against 115 ns), which the Linux machine does not show. All checks pass there: GCC 16 with `-Werror`, the tests in both pointer modes, 300,000 `b32_jitdiff` programs and the 84,384 live cases in four modes. #42 as a whole (`3363f40`), against main before it in a later session: x87 frames 1.06x / 1.04x / 1.03x (1.13x / 1.09x / 1.04x), SSE frames 1.22x / 1.22x / 1.18x (1.32x / 1.28x / 1.21x), integer 1.17x, zlib 1.14x and 1.07x, Lua 1.51x (all three the same as main). Lua's parts: calls 1.10x (1.11x), the integer loop 1.15x (1.19x), sort 1.59x (1.60x), `string.format` 1.77x (1.78x), math 1.2x on minimums in both builds. So the pushes and pops give the integer loop 3% there and the rest about 1%. A host-to-guest call is 4% slower than main (118 ns against 114 ns). The checks pass on `3363f40` as well. Lua's distance on this machine is in sorting and string formatting, which spend their time in the built-in C runtime.

Tried in this part and dropped:

* **Up to four copies of a one-block integer loop, with the count carried between them** (so three of four iterations are the native loop exactly): no gain on either machine, and the frames 1 to 4% slower on the Zen+ desktop.
* **`strcmp` in eight-byte steps** in the built-in C runtime, for Lua's string compares (4% of its time by samples): no measurable change; the strings Lua's sort compares differ early.

## The plan, and where it stands

1. **Hardware float fast paths (no JIT): done** for SSE and x87 on x86-64 hosts (step 1 above). ARM64 hosts keep the software core, as the backlog requires.
2. **A JIT from x86-32 to x86-64**, in steps:
   * **Integer core, SSE inline, x87 inline: done** (parts 1 to 3).
   * **Calls into the C runtime, `mul`/`div`, transcendentals: done** (part 4).
   * **Less overhead per instruction: done** (parts 5 to 7): lazy-flag stores, state checks, then no memory checks, guest flags and `xmm` registers in the host's, operands in place and direct jumps between blocks.
   * **The edges: done** (part 8): memory operands addressed directly, host calls from translated code, the x87 state kept across the C runtime, math functions without a state save.
   * **The way into the C runtime: done** (parts 9 and 10): built-in functions called straight from translated code, math functions with no x87 state saved.
   * **Jump tables, returns and indirect jumps: done** (parts 11 and 14): the shadow table and the eip map.
   * **The x87 state across an embedder's functions, and runs of pushes and pops: done** (part 17).
   * **Loops: done** (parts 13 and 16): the poll ahead of the compare, blocks translated together, an integer loop that tests for the poll every other time round.
   * **At most 2x: reached** on the Linux Xeon, on the Zen+ desktop and in Windows CI, for every tracked figure.
   * **1.1x on every figure,** the owner's goal after 2x: accepted as it stands for 1.0, and the rest moves to the work on guest threads in parallel after 1.0 (see the roadmap). What is furthest from it is Lua on both machines (1.4x and 1.5x), then the SSE frames on the Zen+ desktop (1.17x to 1.20x), and integer code and zlib's compression there (1.16x and 1.13x) and integer code on the Xeon (1.13x). The frames on the Xeon and the x87 frames on the Zen+ desktop are at the goal.
   * **Benchmark against the same 32-bit code natively** in CI: done, for the kernels on Linux and for the DLL files themselves on Windows.
   * An ARM64 backend comes after version 1.0 (see the roadmap). Until then ARM64 hosts interpret.
3. **Measure the real thing:** a Quake 2 server frame with 16 bots against native 32-bit, in milestone 8. A first measurement exists: quake2-modern's `gamebench`, a scripted player on base1, base2 and jail1, gave 2.6x to 3.1x the native game code's cost with bridge32 at PR #17 ([quake2-modern PR #65](https://github.com/isnotnullable/quake2-modern/pull/65)); it needs repeating on the current `main`.
