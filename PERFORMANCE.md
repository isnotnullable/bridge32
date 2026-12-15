# Performance

Target, set by the owner: **at most 2x slower than native, lower if possible.** Absolute times matter too: a slowdown on work that takes microseconds natively may not matter.

## How it's measured

`b32_bench` (`tests/bench`) runs the same C code natively and through bridge32 and compares the times and the results. The kernels in `tests/bench/kernels.c` and `vec.h` are built twice, into the benchmark itself and as a 32-bit guest DLL (`tests/bench/dll`). The x87 and SSE variants of the game-frame kernel are compiled for the x87 and SSE2 respectively, as game code of those eras was. When the real-world zlib and Lua DLLs are given, they are timed against their native builds. Each figure is the best of three runs. CI runs a quick pass on every push so the benchmark keeps working; its timings on shared runners are only rough.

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

On x86-64 hosts, guest SSE arithmetic (`add`, `sub`, `mul`, `div`, `min`, `max` and `sqrt`, in packed and scalar forms) runs on the host's SSE unit with the guest's rounding, DAZ and FTZ. With GCC and Clang, x87 `+ - * /` runs on the host's x87 with the guest's precision and rounding control.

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

* MSVC hosts get the SSE path; an x87 path needs an assembly file, because MSVC has no inline assembly for x64. That is the next step.
* ARM64 hosts keep the software core.

## Plan towards 2x

1. **Hardware float fast paths (no JIT), done for SSE on x86-64 hosts and for x87 with GCC and Clang (see above).**
   * On x86-64 hosts, run guest SSE arithmetic on the host's SSE with the guest's MXCSR loaded. It is the same instruction set, so results, flags, NaNs, DAZ and FTZ are bit-exact.
   * Run the x87 on the host's x87 (`long double` with GCC and Clang, an assembly file for MSVC).
   * Keep the software core for ARM64 hosts and for hosts without an x87, as the backlog requires.
   * Expected effect: float-heavy code drops from 120x to 300x down to around the integer level (20x to 40x).
2. **A JIT from x86-32 to x86-64** that consumes the decoded `b32_insn` blocks. Most guest instructions map to one or two host instructions; flags come from the host's own flags; and guest memory is a single base register plus offset, because the guest address space is one 4 GiB reservation. Expected effect: 1.5x to 3x on integer and SSE code, which is the only realistic way to get near 2x. An ARM64 backend would come later.
3. **Measure the real thing:** a Quake 2 server frame with 16 bots against native 32-bit, in milestone 8.
