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

## Plan towards 2x

1. **Hardware float fast paths (no JIT): done** for SSE and x87 on x86-64 hosts (see above). ARM64 hosts keep the software core, as the backlog requires.
2. **A JIT from x86-32 to x86-64**, in steps:
   * **Integer core: done** (see above).
   * **SSE inline: done** (see above).
   * **x87 inline.** The x87 needs its register stack, tags and status word kept consistent with the handlers; the plan is to load the guest's x87 state into the host's x87 while translated code runs, as is done for MXCSR.
   * **Less overhead per instruction.** Skip lazy-flag stores that a later instruction overwrites, keep the page check out of stack accesses that cannot fault, and predict `ret` targets. Then measure again; if memory checks still dominate, map guest page permissions onto host page protection so that ordinary loads and stores need no check at all.
   * An ARM64 backend would come later.
3. **Measure the real thing:** a Quake 2 server frame with 16 bots against native 32-bit, in milestone 8.
