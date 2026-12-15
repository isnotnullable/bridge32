# Performance

Target, set by the owner: **at most 2x slower than the same 32-bit code run natively, lower if possible.** bridge32 is for DLLs that cannot be rebuilt, so that is the comparison that counts; the README's table uses it. Most tables below were written with the ratio against a 64-bit build of the same source first, which is a different question (what a port would get), and give the 32-bit ratio in a separate column or table. Absolute times matter too: a slowdown on work that takes microseconds natively may not matter.

The [Performance section of the README](README.md#performance) has the short version: one table from the state before any performance work to current `main`, with every step measured again on one machine. This file is the detail behind it. Its tables were written step by step, on cloud hosts whose speed varied, so compare figures within one table here and use the README's table to compare steps.

## How it's measured

`b32_bench` (`tests/bench`) runs the same C code natively and through bridge32 and compares the times and the results. The kernels in `tests/bench/kernels.c` and `vec.h` are built twice, into the benchmark itself and as a 32-bit guest DLL (`tests/bench/dll`). The x87 and SSE variants of the game-frame kernel are compiled for the x87 and SSE2 respectively, as game code of those eras was. When the real-world zlib and Lua DLLs are given, they are timed against their native builds. Each figure is the best of three runs. `tools/perf_history.py` builds and times several commits in one session and reports medians; the README's table comes from it. `tests/bench/native32.c` times the kernels, and optionally Lua, as native 32-bit code. On Windows, `tests/bench/native32_dll.c` goes one step further: a 32-bit program that loads the guest DLL files themselves (kernels, zlib and Lua) and times them natively. The README has the figures from it. CI runs a quick pass on every push so the benchmark keeps working; its timings on shared runners are only rough.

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

The "before" column was measured again on the same machine for this table. The SSE frame times differ from part 2's table, which came from an earlier run on a different cloud host. The README's later re-run of the merge commits on one machine gives a different picture for these rows: part 2's merge takes 78 µs for the 16-entity x87 frame and 7.2 µs for the SSE one, and part 3's takes 10.2 µs and 10.0 µs. So the "before" column here was not timed on part 2's merge commit, and the SSE frame got slower in part 3, not faster. Part 4 brought it back to 7.6 µs.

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
* **Lua** makes about 1.7 million calls per run. The busiest are `strcoll` (300,000), `memcpy` (130,000), `EnterCriticalSection`/`LeaveCriticalSection` (190,000 each, and both do nothing single-threaded), `strspn`, `strchr`, `strlen`, `realloc`, `memcmp` and `memset`. Together with the way each call is made, they took about 10% of the run.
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

## Plan towards 2x

1. **Hardware float fast paths (no JIT): done** for SSE and x87 on x86-64 hosts (see above). ARM64 hosts keep the software core, as the backlog requires.
2. **A JIT from x86-32 to x86-64**, in steps:
   * **Integer core: done** (see above).
   * **SSE inline: done** (see above).
   * **x87 inline: done** (see above).
   * **Calls into the C runtime, `mul`/`div`, transcendentals: done** (see above).
   * **Less overhead per instruction.** Lazy-flag stores that a later instruction overwrites, x87 and MXCSR state checks once per block, and deferred `fip`/`fop` stores: **done** (see above). Next: one page check for several accesses off the same base register, keep guest `xmm` registers in host `xmm` registers, check the instruction count only on backward jumps and dynamic exits, continue a block across the not-taken side of a conditional jump, keep the page check out of stack accesses that cannot fault, and predict `ret` targets. Then measure again; if memory checks still dominate, map guest page permissions onto host page protection so that ordinary loads and stores need no check at all.
   * **Benchmark against the same 32-bit code natively** in CI, so that the emulator's own overhead is tracked next to the comparison with a 64-bit build.
   * An ARM64 backend would come later.
3. **Measure the real thing:** a Quake 2 server frame with 16 bots against native 32-bit, in milestone 8.
