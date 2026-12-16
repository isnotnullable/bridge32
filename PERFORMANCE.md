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

These are figures from one Linux machine with a recent Intel CPU. The Windows measurement in the README (AMD Zen+, made after part 6) showed integer code and the SSE frame costing about twice as much there as here. Repeated at `8da48c6`, the same machine gives 1.3x for integer code, 2.3x for Lua, and 1.7x and 1.9x for the x87 and SSE frames, so that gap has closed.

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

## Plan towards 2x

1. **Hardware float fast paths (no JIT): done** for SSE and x87 on x86-64 hosts (see above). ARM64 hosts keep the software core, as the backlog requires.
2. **A JIT from x86-32 to x86-64**, in steps:
   * **Integer core: done** (see above).
   * **SSE inline: done** (see above).
   * **x87 inline: done** (see above).
   * **Calls into the C runtime, `mul`/`div`, transcendentals: done** (see above).
   * **Less overhead per instruction: done** (parts 5 to 7 above): lazy-flag stores, state checks, then no memory checks, guest flags and `xmm` registers in the host's, operands in place and direct jumps between blocks.
   * **The edges: done** (part 8 above): memory operands addressed directly, host calls from translated code, the x87 state kept across the C runtime, math functions without a state save.
   * **Next:** the cost of a call into the C runtime (about 18 ns), `rep stos` inline, then a last pass over integer code.
   * **Older AMD CPUs: measured** (README, Zen+ at `8da48c6`): integer 1.3x, frames 1.7x and 1.9x, zlib 1.2x, Lua 2.3x. Lua there is what is left above the target. Windows itself is measured in CI now.
   * **Benchmark against the same 32-bit code natively** in CI: done for the kernels on Linux (the last step of the real-world job), so that the emulator's own overhead is tracked next to the comparison with a 64-bit build.
   * An ARM64 backend comes after version 1.0 (see the roadmap). Until then ARM64 hosts interpret.
3. **Measure the real thing:** a Quake 2 server frame with 16 bots against native 32-bit, in milestone 8.
