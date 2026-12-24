# Changes

A changelog for every commit, newest first. Each line gives the short hash, the UTC time, the author and a one-line summary. A merged pull request is listed with the commits it brought in.

A commit can't contain its own hash, so the commit that updates this file appears as `(this)`. Its real hash, and the hash of the merge that lands it, are filled in by the next change.

Every commit is dated in UTC. The merges made with GitHub's merge button (PRs #20, #22 to #25, #27, #40, #45 to #47 and #50), the initial commit and one author date were stamped in a local time zone instead; on 2026-12-18 the history of every branch was rewritten so each of them carries the same instant in UTC, with the code unchanged. That gave every commit a new hash; the hashes in this file, PERFORMANCE.md and `tools/perf_history.py` are the new ones. CI's `Commit dates in UTC` job fails on a commit that isn't dated `+0000`.

## Unreleased

### PR #54: Short type names in the public headers and tests (branch `claude/project-thread-zywbfs`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| (this) | 2026-12-24 | isnotnullable (Opus 5.5) | The short names (`u8`..`u64`, `s8`..`s64`, `f32`, `f64`, `b32`) move to the public `bridge32/types.h`, which `bridge32.h` includes, and the public headers use them; yes/no parameters, returns and fields become `b32` (`b32_cpu_set_soft_fp`, `b32_cpu_set_jit`, `b32_process_is_threaded`, `find_dll`, `b32_exit_info.write` and `exec`, `b32_win32_config.read_only` and `protect_programs`, `b32_win32_event_new`); `BRIDGE32_NO_SHORT_TYPES` leaves the typedefs out for a host with its own; the host-side tests use the names too; README's examples, CONTRIBUTING (type names); the ABI is unchanged; CHANGES, with PR #53's hashes |

### PR #53: Writes confined to one folder, and never to program files (branch `claude/project-thread-smkk1k`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 06d07a6 | 2026-12-22 04:13 | isnotnullable (Opus 5.5) | Merge PR #53 into main |
| 97233e6 | 2026-12-22 04:06 | isnotnullable (Opus 5.5) | `b32_win32_config` gains `write_dir` (writes, creates, renames and deletes only under one folder of `root`; reads still reach all of it) and `protect_programs` (no writing `.exe`, `.dll`, `.so`, `.dylib`, scripts and the like); both zero by default, so existing embedders are unchanged; unit test `win32.write_dir`; README's example uses them; CHANGES, with PR #52's hashes |

### PR #52: Commit dates in UTC: CI check; hashes after the rewrite (branch `claude/project-thread-afo72a`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| e0a56e8 | 2026-12-18 06:24 | isnotnullable (Opus 5.5) | Merge PR #52 into main |
| 74f04b9 | 2026-12-18 06:18 | isnotnullable (Opus 5.5) | CI job `Commit dates in UTC` fails on a commit whose author or committer date isn't `+0000`; CHANGES, PERFORMANCE and `tools/perf_history.py` on the hashes of the history rewritten to UTC; CHANGES, with PRs #50 and #51 |

### PR #51: Merges in UTC; benchmark machines named by kind

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| e3cfa47 | 2026-12-17 14:36 | Claude | Merge PR #51 into main |
| cb2b24d | 2026-12-17 14:30 | Claude | `tools/merge_pr.sh` takes the PR's head from its own fetch, not main's |
| 36fa839 | 2026-12-17 14:22 | Claude | CONTRIBUTING: merge from the command line in UTC (`tools/merge_pr.sh`), not the merge button; machines named by kind, not by part, in README, PERFORMANCE and CHANGES |

### PR #50: Short type names in the library's code (branch `claude/project-thread-zywbfs`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 1dc7401 | 2026-12-17 03:14 | isnotnullable | Merge PR #50 into main |
| 7799c99 | 2026-12-17 | isnotnullable (Opus 5.5) | Merge of main (PR #49) into the branch; CHANGES, with PR #49's hashes |
| e25f329 | 2026-12-17 | isnotnullable (Opus 5.5) | CHANGES, with PR #48's hashes |
| 5034494 | 2026-12-17 | isnotnullable (Opus 5.5) | `src/b32_types.h`: `u8`..`u64`, `s8`..`s64`, `f32`, `f64` and `b32` (a 32-bit truth value) as the `<stdint.h>` types; `src/` and the Winsock add-on use them, and int flags and predicates are `b32`; the public headers keep the `<stdint.h>` names; the ABI is unchanged |

### PR #49: Docs: performance accepted for 1.0 (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 9301b3a | 2026-12-17 03:09 | isnotnullable (Opus 5.5) | Merge PR #49 into main |
| 076e496 | 2026-12-17 | isnotnullable (Opus 5.5) | ROADMAP, README and PERFORMANCE: the owner accepts the performance figures for 1.0; what is left of the 1.1x goal for Lua and integer code moves to the work on guest threads in parallel, after 1.0; CHANGES, with PR #48's hashes |

### PR #48: Translator: MMX instructions on the host's MMX unit (branch `claude/project-thread-iadqss`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| c628514 | 2026-12-17 | isnotnullable (Opus 5.5) | Merge PR #48 into main |
| 02904d7 | 2026-12-17 | isnotnullable (Opus 5.5) | Docs for MMX in the translator: README (banner, timeline, MMX row, the 1.0 suite's timings from this PR's CI run, the gains list, what is left), ROADMAP, PERFORMANCE, TESTING; CHANGES, with PR #44's hashes |
| 25ceed3 | 2026-12-17 | isnotnullable (Opus 5.5) | Translator: MMX instructions run as the host's own on the guest's x87 state (the mm/xmm moves and conversions too; `maskmovq` stays with its handler); an MMX store where TOP is not known to be 0 tests it first, since a faulting store on an Intel host has set it to 0; `b32_jitdiff` covers MMX |

### PR #44: 1.0 beta: the 1.0 test suite (nine libraries against native) and a Quake 2 game DLL smoke test (branch `claude/project-thread-c8zxhx`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 1cc53bc | 2026-12-17 00:56 | isnotnullable (Opus 5.5) | Merge PR #44 into main |
| f835bb0 | 2026-12-17 | isnotnullable (Opus 5.5) | Merge of main (PRs #45 to #47) into the branch: the module API, renames and the Winsock add-on; the suite's tools on the new names; README and ROADMAP on what is still before the release candidate; CHANGES, with PR #47's hashes |
| e274dfe | 2026-12-17 | isnotnullable (Opus 5.5) | Docs for 1.0 beta: README (banner, timeline, feature rows, the suite's timings, what is left), ROADMAP, TESTING (the 1.0 test suite and `b32_q2smoke`), THIRD_PARTY (the suite's libraries); the suite's comments and CI job names say "1.0 test suite"; CHANGES, with PR #43's hashes |
| 0a92364 | 2026-12-17 | isnotnullable (Opus 5.5) | The OpenSSL driver sets CCM up properly (its tag was whatever the buffer held), and decrypts other ciphers at their encrypted length |
| e92f132 | 2026-12-16 | isnotnullable (Opus 5.5) | Windows layer: `ReadFile` and `WriteFile` at an `OVERLAPPED`'s offset, `ERROR_HANDLE_EOF` past the end, a seek between a read and a write (SQLite's file database); the libpng driver zeroes its decode buffer; CI keeps the suite's DLLs before testing them |
| 74bc0fc | 2026-12-16 | isnotnullable (Opus 5.5) | Box2D's `_InterlockedExchangeAdd64` and `__popcnt64` for 32-bit MSVC, without `popcnt` |
| 5d9717a | 2026-12-16 | isnotnullable (Opus 5.5) | Windows layer: `full_path` checks `snprintf`'s result (GCC 16 `-Werror`) |
| ec00235 | 2026-12-16 | isnotnullable (Opus 5.5) | Tests: `b32_q2smoke`, a Quake 2 game DLL smoke test with a minimal server; `BRIDGE32_Q2_DLLS` |
| e807a26 | 2026-12-16 | isnotnullable (Opus 5.5) | The suite's fetch script unpacks SQLite with CMake, not `unzip` |
| 7585bd7 | 2026-12-16 | isnotnullable (Opus 5.5) | Tests: the 1.0 test suite (`tests/realworld/rc`, `b32_rctest`, `b32_rc_native32`) and its CI jobs on Windows and Linux |
| d6c6a23 | 2026-12-16 | isnotnullable (Opus 5.5) | Interpreter: x87 transcendentals on the host's x87, as translated code runs them (ODE's `fsincos` differed in the last bit) |
| 3e7429e | 2026-12-16 | isnotnullable (Opus 5.5) | Windows layer: SRW locks, condition variables, wide-character file calls, file locks, `FormatMessage`, random bytes (`CryptGenRandom`, `BCryptGenRandom`, `RtlGenRandom`), `_aligned_malloc` |

### PR #47: Winsock as an optional add-on module (branch `claude/project-thread-mzl7sl`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 6344563 | 2026-12-17 | isnotnullable (Opus 5.5) | Merge PR #47 into main |
| a374d27 | 2026-12-17 | isnotnullable (Opus 5.5) | `ws2_32` ordinals 10 to 12 are `ioctlsocket`, `inet_addr`, `inet_ntoa` (`wsock32` keeps 10 to 12 as `inet_addr`, `inet_ntoa`, `ioctlsocket`): found by the MSVC-built test DLL, whose `ws2_32.lib` imports by ordinal; the override test covers the ordinal; CHANGES |
| 697d6e3 | 2026-12-17 | isnotnullable (Opus 5.5) | The add-on's Winsock error constants renamed (`G_WSAE*`): `winsock2.h` defines the same names as macros, which broke the MSVC build; CHANGES |
| 59b8d82 | 2026-12-17 | isnotnullable (Opus 5.5) | CHANGES, with this PR's hashes |
| 18ef4f4 | 2026-12-17 | isnotnullable (Opus 5.5) | `netdll`: no loop MSVC turns into `memset` (the DLL has no CRT) |
| d8e3d34 | 2026-12-17 | isnotnullable (Opus 5.5) | CHANGES for PR #47, with PR #46's hashes |
| 5569037 | 2026-12-17 | isnotnullable (Opus 5.5) | Merge of the port onto PR #46's API |
| 8b0160c | 2026-12-17 | isnotnullable (Opus 5.5) | Merge of main (PR #46) into the branch |
| 818d0ff | 2026-12-17 | isnotnullable (Opus 5.5) | The add-on on the module API: sockets as Windows-layer handles, `b32_process_set_last_error`, `b32_process_on_destroy`; one host call, `b32_winsock_add`; tests `needs_win32` and `CloseHandle` on a socket |
| fa04221 | 2026-12-17 | isnotnullable (Opus 5.5) | `addons/winsock`: 31 Winsock calls under `wsock32` and `ws2_32`, by name and ordinal, on the host's sockets, with 32-bit structs, options and errors translated; option `BRIDGE32_WINSOCK`; test DLL `netdll` and `b32_winsocktest`; README, THIRD_PARTY, CI |

### PR #46: Public API for 1.0: what add-on modules need, room in the structs, clearer names (branch `claude/project-thread-pfp0d0`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 3635317 | 2026-12-17 | isnotnullable (Opus 5.5) | Merge PR #46 into main |
| a6647c0 | 2026-12-17 | isnotnullable (Opus 5.5) | README, ROADMAP and CHANGES for the API changes, with PR #45's hashes |
| 7b9ad68 | 2026-12-17 | isnotnullable (Opus 5.5) | `bridge32/win32.h` with shared handles and events; last-error, guest faults, checked access, exits, error text, log and destroy hooks for host functions; `reserved[]` in the public structs; renames with the old names as aliases; test suite `api.*` |

### PR #45: Header: document four behaviours found in the API review (branch `claude/project-thread-pfp0d0`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 062f88c | 2026-12-17 | isnotnullable (Opus 5.5) | Merge PR #45 into main |
| 7abf852 | 2026-12-17 | isnotnullable (Opus 5.5) | Header comments: `B32_ERR_UNSUPPORTED`, `b32_process_str(0)`, the callback area, a NULL log |

### PR #43: Docs: the Zen+ desktop at PR #42 (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 045b675 | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #43 into main |
| 7c9e48b | 2026-12-16 | isnotnullable (Fable 5.2) | PERFORMANCE: the Zen+ desktop's figures for `09f2c0f`, with Lua's parts; README; CHANGES, with PR #42's hashes |

### PR #42: JIT: the x87 state stays put across an embedder's functions; `fip` across blocks; runs of pushes and pops (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 3ee88ad | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #42 into main |
| 09f2c0f | 2026-12-16 | isnotnullable (Fable 5.2) | Merge of main (PR #41) into the branch; CHANGES, with PR #41's hashes |
| 71e0995 | 2026-12-16 | isnotnullable (Fable 5.2) | The pull request's number corrected in the docs (#42) |
| e1661e9 | 2026-12-16 | isnotnullable (Fable 5.2) | Docs for PR #42: PERFORMANCE part 17 (the three changes, both machines, what was dropped), the history row and the Zen+ row, README, ROADMAP, the translator's header comment; CHANGES, with the hashes of PRs #39 and #40 |
| bb94b80 | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: a run of pushes and pops moves `esp` once (`sp_flush`); test `cpu.push_run_fault` |
| 5238cdd | 2026-12-16 | isnotnullable (Fable 5.2) | The four-copies experiment taken out again: no gain on either machine |
| c3483ca | 2026-12-16 | isnotnullable (Fable 5.2) | A call bridge function registered through the public API is called with the guest's x87 state left in place (`b32_hle_entry.park`, `b32_jit_unpark`); test `bridge.callback_x87` |
| c8bea12 | 2026-12-16 | isnotnullable (Fable 5.2) | Experiment: up to four copies of a one-block integer loop with the count carried, with switches for timing (`B32X_*`) |
| b086145 | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: the x87's pending `fip` is carried across jumps and branches inside a unit, as part of a block copy's key |

### PR #41: Docs: Quake 2's first bring-up in quake2-modern (branch `claude/project-thread-h6uknu`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| a5fdf08 | 2026-12-16 | isnotnullable (Opus 5.5) | Merge PR #41 into main |
| 5b9a98c | 2026-12-16 | isnotnullable (Opus 5.5) | README and ROADMAP: M6's first bring-up is done in quake2-modern (its PR #65), with the real game frame's figures and the bridge32 commit that build still fetches; CHANGES, with PR #40's hashes |

### PR #40: Docs: the README as an overview; the performance history and the tests in files of their own (branch `claude/project-thread-nyhvkm`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 8e915c0 | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #40 into main |
| 339dc5b | 2026-12-16 | isnotnullable (Fable 5.2) | README rewritten around what bridge32 is, why it was needed, what can use it, where it runs, its timeline, a performance overview and what is left; its step-by-step history, Windows measurements and "change of direction" move to PERFORMANCE.md unchanged in their figures, and its test instructions to a new TESTING.md; ROADMAP's performance entries, PERFORMANCE's plan and THIRD_PARTY's host dependencies brought up to main; CHANGES, with PR #39's hashes |

### PR #39: Docs: the Zen+ desktop at PR #38 as merged (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| dd97f65 | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #39 into main |
| c7cdf07 | 2026-12-16 | isnotnullable (Fable 5.2) | README and PERFORMANCE part 16: the Zen+ desktop's figures for `dd82724`; CHANGES, with PR #38's hashes |

### PR #38: JIT: an integer loop tests for the poll every other time round; larger units (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| dd82724 | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #38 into main |
| ea30895 | 2026-12-16 | isnotnullable (Fable 5.2) | Docs for PR #38: PERFORMANCE part 16 (the copies, the six settings timed on the Zen+ desktop, Lua's time on the Xeon), README (history row, the Zen+ desktop), ROADMAP, the translator's header comment; CHANGES, with PR #37's hashes |
| 377b541 | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: an integer loop's jump back leaves its step toward the poll to a second copy of the loop (`put_off`); units hold 2048 bytes and 48 blocks; the experiment's switches go |
| ca6d93f | 2026-12-16 | isnotnullable (Fable 5.2) | Experiment: copies of loops so that a loop tests for the poll every other time round, with switches for timing (`B32X_*`) |

### PR #37: JIT: the shorter poll test taken out again; four experiments timed and dropped (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 2812d02 | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #37 into main |
| d76953d | 2026-12-16 | isnotnullable (Fable 5.2) | Docs for PR #37: PERFORMANCE part 15 (the experiments and their figures on both machines, the SSE frames on the Zen+ desktop, Lua part by part), README (history row, the Zen+ desktop at #37), ROADMAP; CHANGES, with PR #36's hashes |
| 7cc948c | 2026-12-16 | isnotnullable (Fable 5.2) | Revert `12a34e8`: a wash on the Zen+ desktop |
| 12a34e8 | 2026-12-16 | isnotnullable (Fable 5.2) | Experiment: `test r12w, r12w` and `jz` as a loop's poll test again, for register and memory compares, with the loop's layout left alone |
| cf23c7e | 2026-12-16 | isnotnullable (Fable 5.2) | Revert `bcc20f6`: no row moved on either machine |
| bcc20f6 | 2026-12-16 | isnotnullable (Fable 5.2) | Experiment: guest SSE code runs with the host's MXCSR as it is when that already matches the guest's |
| ed6ab0c | 2026-12-16 | isnotnullable (Fable 5.2) | Revert `9d95987`: no gain on Lua, the frames 2 to 6% slower on the Zen+ desktop |
| 9d95987 | 2026-12-16 | isnotnullable (Fable 5.2) | Experiment: guest calls and rets as host calls and rets, on a return stack of their own (`BRIDGE32_JIT_HOSTRET`) |
| 4f4b8be | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: one form of the poll test ahead of a loop's compare again (`movzx` and `jrcxz`); the stub, `flag_killer` and the second polled state of `d29bb9a` go |
| a03dad2 | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: `test r12w, r12w` and `jz` in place of `dec r12w` and `jz` (9% slower on the Zen+ desktop, replaced by `4f4b8be`) |

### PR #36: JIT: an eip map for returns and indirect jumps; one count per chain of blocks (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| d1ca020 | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #36 into main |
| 62cf0fe | 2026-12-16 | isnotnullable (Fable 5.2) | Docs for PR #36: README (history row, the Zen+ desktop at #35 and with the map, Windows CI at #35, `BRIDGE32_JIT_EIPMAP`), PERFORMANCE part 14, ROADMAP, the translator's header comment; CHANGES, with PR #35's hashes |
| d264652 | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: where the x87 or MXCSR state is known, a block that goes on inside its unit leaves its instruction count to the next block, so a chain counts once; the eip map is committed one host page (512 eips) at a time |
| d29bb9a | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: the poll test ahead of a loop's compare is `dec r12w` and `jz` where the compare is register-only and sets the flags whatever they were; the stop's stub runs the compare itself. Three more loops in `cpu.loop_slices` |
| cb5daf5 | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: `ret` and indirect `call` and `jmp` go through the eip map, `jmp [emap + eip*8]` (32 GiB reserved, committed on demand, filled from the eip tables, decommitted by a flush); `BRIDGE32_JIT_EIPMAP=0` keeps the eip table. The jump table shadow and the map share their memory handling |

### PR #35: JIT: loops (the poll ahead of the compare, blocks translated together); fast x87 pointers by default (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| aa9b49b | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #35 into main |
| 26c96cd | 2026-12-16 | isnotnullable (Fable 5.2) | Docs for PR #35: README (history row, the Zen+ desktop at `6ae5cda`, the two switches), PERFORMANCE part 13, ROADMAP; CHANGES, with PR #34's hashes |
| 7e5a960 | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: the two experimental forms of the shadow jump (`BRIDGE32_JIT_SHADOW=2` and `3`) removed again; units described in the header comment |
| 19dcc0d | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: a block is translated together with blocks it leads to (a unit): direct jumps inside it, the x87 and MXCSR state known across its blocks, code that counts on no state shared with every other way into its block; `BRIDGE32_JIT_UNITS=0` for block by block, which the instruction tests use. `fop` and `fdp` recorded only while an x87 exception is unmasked by default; `BRIDGE32_X87_POINTERS=exact` for every instruction. Test `cpu.units` |
| 6ae5cda | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: a block that ends in a `jcc` back to a loop's top tests for the poll ahead of the instruction before the `jcc`, and the `jcc` goes to the top itself. Test `cpu.loop_slices` (four kinds of loop in slices of 1 to 40 instructions against single steps) |

### PR #34: Switches for the x87 pointers and the jump table shadow; math on MinGW hosts (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 28cdf58 | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #34 into main |
| 27ca87b | 2026-12-16 | isnotnullable (Fable 5.2) | `BRIDGE32_JIT_SHADOW=0`; on a MinGW x86-64 host the math functions call the Windows C runtime's (each tried once with the x87 register stack full before it is called with no x87 state saved), with `tests/harness/crt_math.h` for the reference side of the tests; `pop` in two host instructions; README (Zen+ desktop figures at #33), PERFORMANCE part 12, ROADMAP; CHANGES, with PR #33's hashes |
| a41c2af | 2026-12-16 | isnotnullable (Fable 5.2) | `BRIDGE32_X87_POINTERS=fault`: `fop` and `fdp` recorded only while an x87 exception is unmasked, as current CPUs do; off by default. Test `fpu.pointers` |

### PR #33: JIT: jump tables through a shadow of host code addresses; more leaves (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| dba7cc7 | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #33 into main |
| 881121c | 2026-12-16 | isnotnullable (Fable 5.2) | README: the Windows CI figures of #33; CHANGES for the merge |
| a680bd1 | 2026-12-16 | isnotnullable (Fable 5.2) | Merge main (PR #32, the build flags) into the branch; this pull request is #33 in the docs; CHANGES: PR #32's hashes |
| 336da1e | 2026-12-16 | isnotnullable (Fable 5.2) | Docs for PR #33: README (history row), PERFORMANCE part 11 (jump tables, and what the per-block costs in tight loops are worth), ROADMAP; CHANGES, with PR #31's hashes |
| 962e8ec | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: `jmp [table + index*4]` and `mov reg, [table + index*4]`; `jmp reg` load the host code's address from a shadow of the guest's table (8 GiB reserved, pages made on demand for read-only guest pages, flushed with the translator); 32-bit host `idiv` after `cdq`. Tests `cpu.jump_tables`, jitdiff `idiv` with a 64-bit dividend |
| b0496da | 2026-12-16 | isnotnullable (Fable 5.2) | Win32: character classification and conversion, integer and string conversions, `MultiByteToWideChar`, `WideCharToMultiByte` and other small kernel32 functions are leaves for the JIT. Test `win32.leaf_calls` |

### PR #32: Builds pin real-world behaviour instead of "undefined behaviour" (branch `claude/project-thread-mew063`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 46570f4 | 2026-12-16 | isnotnullable (Opus 5.5) | Merge PR #32 into main |
| 54da0ea | 2026-12-16 | isnotnullable (Opus 5.5) | CHANGES for the merge |
| b5c59e1 | 2026-12-16 02:32 | isnotnullable (Opus 5.5) | MSVC: the undocumented signed-overflow switch (`/d2UndefIntOverflow-`, `/d2SSAOptimizerUndefinedIntOverflow-`) only if the compiler takes it; Visual Studio 2022 rejects both (C1007) |
| 4382db6 | 2026-12-16 02:31 | isnotnullable (Opus 5.5) | CMake: `-fwrapv`, `-fwrapv-pointer`, `-fno-strict-overflow` (GCC), `-fno-strict-aliasing`, `-fno-delete-null-pointer-checks`, `-fno-finite-loops` on GCC/Clang, `/d2UndefIntOverflow-` on MSVC, C only; README (Building), ROADMAP |

### PR #31: JIT: math functions with no x87 state saved; Lua parts in the benchmark (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| c4729c8 | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #31 into main |
| e0dd2e1 | 2026-12-16 | isnotnullable (Fable 5.2) | README: the Windows CI figures of #31; CHANGES for the merge |
| 9fb19a5 | 2026-12-16 | isnotnullable (Fable 5.2) | Docs for PR #31: README (history row, Zen+ desktop figures at #30 and Lua by part there), PERFORMANCE part 10, ROADMAP; CHANGES |
| e2eae89 | 2026-12-16 | isnotnullable (Fable 5.2) | JIT: math functions whose host side never uses the x87 are called with the guest's x87 state in place (leaf kind 4, `call_fn_fd`); `sqrt` computed with `sqrtsd`; unit test `win32.x87_fp_direct` |
| 2a3640e | 2026-12-16 | isnotnullable (Fable 5.2) | Benchmark: `--lua-script FILE` on `b32_bench` and the two native-32 programs; the Lua script's parts in `tests/bench/lua_parts` |
| 2ab866b | 2026-12-16 | isnotnullable (Fable 5.2) | README: the Windows CI figures of #30; CHANGES: PR #30's hashes |

### PR #30: JIT: direct calls into the C runtime, x87 state kept across heap calls and string instructions (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| e56ed54 | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #30 into main |
| 210f8fe | 2026-12-16 01:26 | isnotnullable (Fable 5.2) | CHANGES wording |
| f850f67 | 2026-12-16 01:23 | isnotnullable (Fable 5.2) | JIT: the x87 control word is kept across a handler that leaves with `longjmp` (Windows restores the one `setjmp` saw; 19 of 20,000 jitdiff programs differed there) |
| d10a40c | 2026-12-16 01:17 | isnotnullable (Fable 5.2) | Docs for PR #30: README (history row, Lua by part, the fixes of #28 confirmed on the Zen+ desktop), PERFORMANCE part 9 and the call/return experiment's result on Zen+, ROADMAP; CHANGES |
| da41e54 | 2026-12-16 01:13 | isnotnullable (Fable 5.2) | JIT: built-in leaves with plain 32-bit stack arguments are called by translated code itself (`call_fn_dir`); the heap functions and `FlsGetValue`/`FlsSetValue` are leaves; string instructions keep the guest's x87 state in the host's, single `movs` and `stos` inline; `strcmp` tests the page flags itself; unit test `win32.direct_call`, jitdiff covers the string instructions |

PR #29 (the call/return pairing experiment behind `BRIDGE32_PAIR=1`) was closed without merging after it was timed on the Zen+ desktop; see PERFORMANCE.md, part 8.

### PR #28: Zen+ figures at 4737bd2; fixes for the two checks that failed there (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 6d0daba | 2026-12-16 | isnotnullable (Fable 5.2) | Merge PR #28 into main |
| 895599b | 2026-12-16 | isnotnullable (Fable 5.2) | Update CHANGES |
| cdc3349 | 2026-12-16 00:37 | isnotnullable (Fable 5.2) | README: the Windows desktop figures (Zen+) measured again at `4737bd2`, and the two checks that failed there with their causes; ROADMAP and PERFORMANCE follow |
| c0df147 | 2026-12-16 00:37 | isnotnullable (Fable 5.2) | Interpreter: the host's x87 control word is loaded again before the math library is called (`fyl2x` and the other transcendentals on MinGW hosts); jitdiff: the whole two-page area is put back and compared between runs (program 154199) |

### PR #27: Guest threads that take turns (branch `claude/project-thread-amankd`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 4737bd2 | 2026-12-16 | Claude (Fable 5.2) | Merge PR #27 into main |
| 82620f4 | 2026-12-16 | Claude (Fable 5.2) | Update CHANGES for the merge |
| e07889b | 2026-12-15 | Claude (Fable 5.2) | CI: the temporary import list removed (the MSVC-built zlib and Lua DLLs import no thread-creating function, so their critical sections stay free); CHANGES |
| 27ccbf9 | 2026-12-15 | Claude (Fable 5.2) | Windows layer: the current TEB's address kept in the process; a short path for critical sections; CI: temporary list of the static CRT's thread imports |
| 932317e | 2026-12-15 | Claude (Fable 5.2) | Docs for PR #27: README (threads row, how it works), ROADMAP (done: threads one at a time; planned: guest threads in parallel), header comments; CHANGES |
| 05e5194 | 2026-12-15 23:47 | Claude (Fable 5.2) | Guest threads: a process becomes multithreaded when the guest calls `CreateThread`/`_beginthread(ex)` or a host thread attaches (`b32_process_thread_attach`), and runs as before until then; each thread has its own `b32_cpu`, stack, TEB, static TLS and `errno`, and the threads take turns holding the process (`src/loader/thread.c`), with time slices in the run loop; kernel32: threads, events, mutexes, semaphores, critical sections, `WaitForSingleObject`/`WaitForMultipleObjects`, `Sleep` (`src/win32/thread.c`); `DLL_THREAD_ATTACH`/`DETACH` and TLS callbacks per thread; `b32_process_blocking_begin`/`end` for host functions that wait; host threads and locks in `src/host.c`; the JIT's arena list is locked; test `b32_threadtest` on `tests/dll/threaddll.c`, with the JIT and interpreted |

### PR #26: JIT: operands in place, host calls and the x87 state at the C runtime; Windows baseline in CI (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| cb1d82c | 2026-12-15 | isnotnullable (Fable 5.2) | Merge PR #26 into main |
| e2982cd | 2026-12-15 | isnotnullable (Fable 5.2) | Update CHANGES for the merge |
| c9a630f | 2026-12-15 21:19 | isnotnullable (Fable 5.2) | Docs for PR #26: README (performance rows for each step, Windows CI figures, change of direction), PERFORMANCE part 8 and plan, ROADMAP; CHANGES |
| 138e654 | 2026-12-15 21:14 | isnotnullable (Fable 5.2) | JIT: C runtime functions that return a float (`sqrt`, `atan2`, `sin`, ...) keep the guest's x87 registers in the host's: `fnstenv`/`fldenv` around the call and the result pushed by translated code, in place of a whole state save and restore; unit test `win32.x87_fp_leaf` |
| 09b9e51 | 2026-12-15 21:06 | isnotnullable (Fable 5.2) | JIT: `fnstenv` and `fldenv` inline; jitdiff covers them |
| 43582fb | 2026-12-15 20:45 | isnotnullable (Fable 5.2) | JIT: `bt`/`bts`/`btr`/`btc` with a register bit offset on memory inline; the guest view's reserved ends grow to 256 MiB; jitdiff covers them |
| e9b8906 | 2026-12-15 20:29 | isnotnullable (Fable 5.2) | JIT: blocks start on a 64-byte boundary; call bridge: short path for calls with plain 32-bit arguments; the flags restored inline after a built-in |
| 02d60c9 | 2026-12-15 20:24 | isnotnullable (Fable 5.2) | JIT: the x87 state stays in the host's x87 across built-ins that do not use it (leaf kind 2); `b32_jit_sync` takes it back after a fault; unit test `win32.x87_across_fault` |
| 01bc066 | 2026-12-15 20:17 | isnotnullable (Fable 5.2) | JIT: calls to host functions that may run guest code stay in translated code (`hle_go`); `b32_cpu_run` budget comment in the header |
| 2837788 | 2026-12-15 20:12 | isnotnullable (Fable 5.2) | JIT: memory operands at a register plus a constant addressed in place, with reserved address space below the guest view and above 4 GiB; `fdp` stored once per run of x87 instructions; software x87 masks reserved control word bits on load; jitdiff: registers near 0 and 4 GiB, `fldcw`/`fnstcw` |
| cd8c8fb | 2026-12-15 19:46 | isnotnullable (Fable 5.2) | CI: the Windows real-world job times the same DLL files loaded natively by a 32-bit process (`b32_bench_native32_dll`) |

### PR #21: JIT: guest memory, flags and xmm registers in the host's; direct operands and block exits (branch `claude/project-thread-h9xkl4`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| b43154e | 2026-12-15 19:45 | isnotnullable (Fable 5.2) | Merge PR #21 into main |
| 48f6b53 | 2026-12-15 19:41 | isnotnullable (Fable 5.2) | Update CHANGES for the merge |
| 8782003 | 2026-12-15 19:39 | isnotnullable (Fable 5.2) | Docs for PR #21: README (how it works, change of direction, performance rows for each step, measured again with the #19 commit), PERFORMANCE part 7 and plan, ROADMAP (ARM64 backend after 1.0), `b32_cpu_run` budget wording; CHANGES |
| 8573998 | 2026-12-15 19:31 | isnotnullable (Fable 5.2) | Software x87: `fyl2xp1` with x <= -1 and a zero or infinite y gives the zero or infinity real CPUs give (found by CI's live comparison on an AMD EPYC, same on an Intel Xeon) |
| 59f59c7 | 2026-12-15 19:27 | isnotnullable (Fable 5.2) | CI: drop the temporary step that dumped the MSVC-built DLLs |
| 0d2fbc4 | 2026-12-15 19:27 | isnotnullable (Fable 5.2) | Merge main (PR #22 to PR #25) |
| 10d0c7d | 2026-12-15 19:27 | isnotnullable (Fable 5.2) | JIT: a second eip table for blocks whose slot is taken; call bridge: arguments read in place (no store-forwarding stall), short path for 32-bit arguments and results |
| 0ff7d0d | 2026-12-15 19:13 | isnotnullable (Fable 5.2) | JIT: `bt`/`bts`/`btr`/`btc`, `bsf`/`bsr`, `shld`/`shrd`, `xlat` and `stmxcsr` inline; jitdiff covers them |
| c4248eb | 2026-12-15 19:10 | isnotnullable (Fable 5.2) | JIT: guest `xmm` registers and MXCSR live in the host's; SSE and SSE2 instructions are emitted as they are; decoder records the F2/F3 prefix of SIMD records; jitdiff: SSE programs, random MXCSR, misaligned operands |
| e68f83f | 2026-12-15 19:01 | isnotnullable (Fable 5.2) | JIT: guest flags live in the host's flags (lazy kind `B32_CC_LAHF` when spilled), operands used in place, blocks jump straight to each other, inline eip table for indirect jumps, budget polled on a countdown, one pass; jitdiff: byte/16-bit/high-byte forms, shifts, mul/div, loops, calls and returns, cross-page accesses, instruction count |
| cd4a172 | 2026-12-15 18:19 | isnotnullable (Fable 5.2) | One 32-bit native baseline program: main's `native32.c`, built by CMake and CI |
| da16c0e | 2026-12-15 18:19 | isnotnullable (Fable 5.2) | Merge main (PR #20) |
| a4ab23e | 2026-12-15 18:19 | isnotnullable (Fable 5.2) | JIT: the instruction count lives in a host register |
| 31be06d | 2026-12-15 18:05 | isnotnullable (Fable 5.2) | JIT: guest memory through a second, host-protected view; no page checks; fault handlers (vectored exception handler, `SIGSEGV`/`SIGBUS`); `BRIDGE32_FASTMEM=0`; CI runs the tests both ways |

### PR #25: Windows: performance against the DLL files loaded natively; GCC 16 build (branch `claude/project-thread-udb7d0`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 9399a3b | 2026-12-15 19:04 | isnotnullable | Merge PR #25 into main |
| f191b39 | 2026-12-15 19:04 | isnotnullable (Fable 5.2) | Update CHANGES for the merge |
| 14c3734 | 2026-12-15 19:01 | isnotnullable (Fable 5.2) | Update CHANGES |
| 5d672e5 | 2026-12-15 19:01 | isnotnullable | `tests/bench/native32_dll.c`: the guest DLLs loaded natively by a 32-bit Windows process; README: Windows figures from a Zen+ desktop; GCC 16 `-Werror` fixes in `cpu.c` and `tests/insn/spec.c` |

### PR #22: Docs: corrections from the survey of existing translators (branch `claude/project-thread-0kk9wt`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| e59b0dd | 2026-12-15 18:54 | isnotnullable | Merge PR #22 into main |
| 876cf55 | 2026-12-15 18:52 | isnotnullable (Fable 5.2) | Merge main (PR #23, PR #24); the corrected paragraphs keep main's current figures |
| afb6c74 | 2026-12-15 18:25 | isnotnullable (Fable 5.2) | README: published translator speeds as their sources give them, and why bridge32 does not run the guest natively; THIRD_PARTY: more projects on the study and no-copy lists |

### PR #24: Docs: stale information in the README and the other docs (branch `claude/project-thread-udb7d0`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 1740c9a | 2026-12-15 18:45 | isnotnullable | Merge PR #24 into main |
| 0d0964e | 2026-12-15 18:44 | isnotnullable (Fable 5.2) | Update CHANGES for the merge |
| 37707d9 | 2026-12-15 18:42 | isnotnullable (Fable 5.2) | README: translator-first wording in the notice, status and overview, `b32_insntest` modes, `BRIDGE32_JIT`; ROADMAP: current figures against 32-bit native; THIRD_PARTY: Python |

### PR #23: README: native 32-bit code as the performance baseline (branch `claude/project-thread-udb7d0`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 2080623 | 2026-12-15 18:41 | isnotnullable (Fable 5.2) | Merge PR #23 into main |
| 1c33662 | 2026-12-15 18:40 | isnotnullable (Fable 5.2) | Update CHANGES for the merge |
| eb222e7 | 2026-12-15 18:38 | isnotnullable (Fable 5.2) | README: the premise (DLLs that cannot be rebuilt); performance table against the same 32-bit code run natively, every row measured again; `native32.c` times Lua; `perf_history.py --native32` |

### PR #20: README: performance history, baseline to main; the change of direction (branch `claude/project-thread-udb7d0`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 1ee4db4 | 2026-12-15 18:12 | isnotnullable (Fable 5.2) | Merge PR #20 into main |
| fa8dcb0 | 2026-12-15 18:12 | isnotnullable (Fable 5.2) | Update CHANGES for the merge |
| 490bc6f | 2026-12-15 18:08 | isnotnullable (Fable 5.2) | README: the change of direction from an interpreter to a translator, and why |
| dc436d0 | 2026-12-15 17:50 | isnotnullable (Opus 5.5) | Merge main (PR #18, PR #19); README rows for both, measured on the same machine |
| 5a1edf8 | 2026-12-15 17:45 | isnotnullable (Opus 5.5) | README: performance history from the baseline to main, measured on one machine; `tools/perf_history.py`, `tests/bench/native32.c`; docs |

### PR #19: Performance: x87 and MXCSR state checks once per block, deferred fip/fop; x87 in the differential test (branch `jit-x87-state`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 32dae27 | 2026-12-15 17:41 | isnotnullable (Opus 5.5) | Merge PR #19 into main |
| 1d388ea | 2026-12-15 17:41 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| 5347a76 | 2026-12-15 17:38 | isnotnullable (Opus 5.5) | Docs for PR #19; CHANGES |
| f1344b4 | 2026-12-15 17:36 | isnotnullable (Opus 5.5) | jitdiff: x87 programs and FXSAVE state, -x HEX; interpreter: fld st(i) underflow keeps C1 clear |
| 6a7bed9 | 2026-12-15 17:33 | isnotnullable (Opus 5.5) | JIT: check the x87 and MXCSR state once per block, defer fip/fop stores |

### PR #18: Performance: dead lazy-flag stores; JIT differential test (branch `jit-overhead`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| a2932fa | 2026-12-15 17:36 | isnotnullable (Opus 5.5) | Merge PR #18 into main |
| 898233c | 2026-12-15 17:28 | isnotnullable (Opus 5.5) | Update CHANGES for the merge; tidy the jitdiff header comment |
| 825ca9d | 2026-12-15 17:28 | isnotnullable (Opus 5.5) | jitdiff: mask AF on the stack copy of pushf too (AMD CI hosts set it differently after shifts) |
| 9524fdd | 2026-12-15 17:24 | isnotnullable (Opus 5.5) | JIT: leave out lazy-flag stores the next flag write overwrites; b32_jitdiff random-program test; docs |

### PR #17: Performance: direct C runtime calls, mul/div and x87 transcendentals (branch `crt-fast`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 7fdeee9 | 2026-12-15 16:24 | isnotnullable (Opus 5.5) | Merge PR #17 into main |
| 9bc1f96 | 2026-12-15 16:24 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| 942282b | 2026-12-15 16:21 | isnotnullable (Opus 5.5) | JIT: leaf built-ins called directly, faster call bridge and string scans, 32-bit mul/div and x87 transcendentals inline; docs |

### PR #16: Performance: the JIT, part 3: x87 inline (branch `jit-x87`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| f756f87 | 2026-12-15 04:05 | isnotnullable (Opus 5.5) | Merge PR #16 into main |
| 60a634d | 2026-12-15 04:05 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| f7d9ee7 | 2026-12-15 04:02 | isnotnullable (Opus 5.5) | JIT: x87 on the host's x87; inc/dec and mov-immediate register forms inline; docs |

### PR #15: Performance: the JIT, part 2: SSE inline (branch `jit-sse`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 8020fa6 | 2026-12-15 03:48 | isnotnullable (Opus 5.5) | Merge PR #15 into main |
| da1b8c7 | 2026-12-15 03:48 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| 16291f2 | 2026-12-15 03:42 | isnotnullable (Opus 5.5) | JIT: SSE moves, arithmetic, logic, compares and conversions inline; docs |

### PR #14: Performance: the JIT, part 1: integer core (branch `jit`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| d91bc31 | 2026-12-15 03:36 | isnotnullable (Opus 5.5) | Merge PR #14 into main |
| 3b8587e | 2026-12-15 03:36 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| 7d1c569 | 2026-12-15 03:34 | isnotnullable (Opus 5.5) | JIT: build with windows.h |
| f6d0f05 | 2026-12-15 03:32 | isnotnullable (Opus 5.5) | Docs: the JIT in PERFORMANCE, README, ROADMAP and THIRD_PARTY |
| 93a76ae | 2026-12-15 03:32 | isnotnullable (Opus 5.5) | JIT: translate the integer core to x86-64 |

### PR #13: Performance: benchmark, profile, hardware float fast paths (branch `perf-bench`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 7456d3a | 2026-12-15 03:04 | isnotnullable (Opus 5.5) | Merge PR #13 into main |
| 35abcb4 | 2026-12-15 03:04 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| 7ac9cb3 | 2026-12-15 03:01 | isnotnullable (Opus 5.5) | Declare the MASM primitives after `<stdint.h>` |
| aac0432 | 2026-12-15 02:59 | isnotnullable (Opus 5.5) | x87 fast path on MSVC hosts through a MASM file |
| b16b916 | 2026-12-15 02:58 | isnotnullable (Opus 5.5) | Hardware float fast paths for SSE and x87, bit-exact; `-soft` instruction tests; PERFORMANCE.md results |
| b842742 | 2026-12-15 02:47 | isnotnullable (Opus 5.5) | PERFORMANCE.md: baseline, profile and plan; the 2x target in README and ROADMAP |
| 5e5fa36 | 2026-12-15 02:47 | isnotnullable (Opus 5.5) | Benchmark: emulated against native |

### PR #12: Milestone 5, part 3: structured exceptions, C++ throws and the Lua check (branch `m5-seh`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 1e36e47 | 2026-12-15 02:25 | isnotnullable (Opus 5.5) | Merge PR #12 into main |
| e49b037 | 2026-12-15 02:25 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| 4d316bc | 2026-12-15 02:23 | isnotnullable (Opus 5.5) | Docs: Lua in the real-world suite; M5 complete in ROADMAP |
| 238d2bc | 2026-12-15 02:22 | isnotnullable (Opus 5.5) | Lua real-world check; fix the continue-execution test |
| 80af793 | 2026-12-15 02:16 | isnotnullable (Opus 5.5) | Docs: exceptions in README, ROADMAP and THIRD_PARTY |
| 20f62df | 2026-12-15 02:16 | isnotnullable (Opus 5.5) | Structured exceptions and C++ throws |

### PR #11: Milestone 5, part 2: the built-in kernel32 and C runtime, and the zlib check (branch `m5-win32`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| d0d081a | 2026-12-15 02:15 | isnotnullable (Opus 5.5) | Merge PR #11 into main |
| f7de552 | 2026-12-15 02:15 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| 4292a02 | 2026-12-15 02:10 | isnotnullable (Opus 5.5) | Update CHANGES |
| 2142006 | 2026-12-15 02:10 | isnotnullable (Opus 5.5) | Win32 layer: no clashes with windows.h names on MSVC |
| 1a0f7bf | 2026-12-15 02:07 | isnotnullable (Opus 5.5) | Docs: the Windows layer and the real-world check in README, ROADMAP and THIRD_PARTY |
| 1bca5d6 | 2026-12-15 02:07 | isnotnullable (Opus 5.5) | A built-in kernel32 and C runtime, and the zlib real-world check |

### PR #10: Milestone 5, part 1: the typed call bridge, guest heap and printf formatting (branch `m5-bridge`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 2e12f51 | 2026-12-15 01:55 | isnotnullable (Opus 5.5) | Merge PR #10 into main |
| 87bae1a | 2026-12-15 01:55 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| 7b1b1c6 | 2026-12-15 01:53 | isnotnullable (Opus 5.5) | Docs: remove stale statements from the README warning, describe typed calls, update THIRD_PARTY |
| 9a3d73c | 2026-12-15 01:29 | isnotnullable (Opus 5.5) | Typed calls both ways, host callbacks, varargs formatting and a guest heap |

### PR #9: Roadmap: older and unusual hardware (branch `roadmap-exotic-hw`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| bba9dbf | 2026-12-15 01:00 | isnotnullable (Opus 5.5) | Merge PR #9 into main |
| 54aff50 | 2026-12-15 01:00 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| 383f4fd | 2026-12-15 00:58 | isnotnullable (Opus 5.5) | Roadmap: split the hardware item into v1 now and opt-in options later |
| d835ada | 2026-12-15 00:57 | isnotnullable (Opus 5.5) | Roadmap: what bridge32 does about older and unusual x86 hardware |

### PR #8: SSE approximations: follow the host CPU, with an API to pick Intel or AMD (branch `host-approx`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| af6fdba | 2026-12-15 00:54 | isnotnullable (Opus 5.5) | Merge PR #8 into main |
| 2fdc2cf | 2026-12-15 00:54 | isnotnullable (Opus 5.5) | Update CHANGES for the merge; note the CPU generations CI checked |
| 3a2cc27 | 2026-12-15 00:52 | isnotnullable (Opus 5.5) | Add b32_cpu_set_fp_model with Intel and AMD tables recorded on real CPUs |
| 1aea919 | 2026-12-15 00:45 | isnotnullable (Opus 5.5) | Use the host's rcpss/rsqrtss on x86 hosts; record CPU tables in CI |

### PR #7: Milestone 4, part 2: MMX, SSE and SSE2 (branch `m4-simd`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| d21827e | 2026-12-15 00:28 | isnotnullable (Opus 5.5) | Merge PR #7 into main |
| 30d7f1f | 2026-12-15 00:28 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| a314a04 | 2026-12-15 00:26 | isnotnullable (Opus 5.5) | MMX, SSE and SSE2, checked against real CPUs |

### PR #6: Milestone 4, part 1: the x87 FPU (branch `m4-fpu-sse`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 54412a9 | 2026-12-14 23:59 | isnotnullable (Opus 5.5) | Merge PR #6 into main |
| c1a79a7 | 2026-12-14 23:59 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| 9e27756 | 2026-12-14 23:58 | isnotnullable (Opus 5.5) | x87 FPU on a software 80-bit float core, checked against real CPUs |

### PR #5: README: feature status table (branch `readme-feature-status`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 74b8243 | 2026-12-14 23:33 | isnotnullable (Opus 5.5) | Merge PR #5 into main |
| 5e7175d | 2026-12-14 23:33 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| d2ade3d | 2026-12-14 23:24 | isnotnullable (Opus 5.5) | README: add a feature status table |

### PR #4: Roadmap: a cleanup pass once feature complete (branch `roadmap-cleanup-pass`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 79823bb | 2026-12-14 23:18 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| 70f0c49 | 2026-12-14 23:18 | isnotnullable (Opus 5.5) | Merge PR #4 into main |
| a6d2083 | 2026-12-14 23:16 | isnotnullable (Opus 5.5) | Roadmap: plan a cleanup and coding-style pass |

### PR #3: README: other projects and the gap bridge32 fills (branch `readme-prior-art`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| bd217ed | 2026-12-14 23:01 | isnotnullable (Opus 5.5) | Merge PR #3 into main |
| c8736d1 | 2026-12-14 23:01 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| 74ae282 | 2026-12-14 23:00 | isnotnullable (Opus 5.5) | README: compare bridge32 with related open-source projects |

### PR #2: Milestone 3: PE loader, process layer and HLE imports (branch `m3-pe-loader`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| f6b32cb | 2026-12-14 23:00 | isnotnullable (Opus 5.5) | Merge PR #2 into main |
| 8592f13 | 2026-12-14 23:00 | isnotnullable (Opus 5.5) | Update CHANGES for the merge |
| e59931f | 2026-12-14 22:57 | isnotnullable (Opus 5.5) | Leave the forwarder out of MSVC test DLL builds |
| 06931a6 | 2026-12-14 22:56 | isnotnullable (Opus 5.5) | Give MSVC the test forwarder as /EXPORT (still failed); plan a real-world DLL suite |
| b698376 | 2026-12-14 22:54 | isnotnullable (Opus 5.5) | Rename the second test DLL (did not fix the MSVC forwarder link) |
| c077325 | 2026-12-14 22:53 | isnotnullable (Opus 5.5) | Update README, ROADMAP, CHANGES and THIRD_PARTY for M3 |
| 76b0b49 | 2026-12-14 22:53 | isnotnullable (Opus 5.5) | Test the loader on DLLs built from source, in CI |
| 807fb8d | 2026-12-14 22:53 | isnotnullable (Opus 5.5) | Add the process layer and the PE32 loader |
| a5bce70 | 2026-12-14 22:53 | isnotnullable (Opus 5.5) | CPU: HLE traps for host functions, and nestable runs |

### PR #1: Milestones 1 and 2: build, CI, hardware test harness, integer interpreter (branch `m1-m2-integer-core`)

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 5b8ad18 | 2026-12-14 22:12 | isnotnullable (Opus 5.5) | Merge PR #1 into main |
| 16be27f | 2026-12-14 22:12 | isnotnullable (Opus 5.5) | Update CHANGES and ROADMAP for the merge |
| fd96d34 | 2026-12-14 22:10 | isnotnullable (Opus 5.5) | refgen: don't set NT in popf cases |
| 2bede62 | 2026-12-14 22:07 | isnotnullable (Opus 5.5) | refgen: add -v to name each case before it runs |
| 69f49e7 | 2026-12-14 22:04 | isnotnullable (Opus 5.5) | refgen on Windows: widen the TEB stack limits while a case runs |
| e135f6b | 2026-12-14 22:00 | isnotnullable (Opus 5.5) | Fix the Windows hang: don't identify handlers by pointer |
| aa4d7d6 | 2026-12-14 21:52 | isnotnullable (Opus 5.5) | Unit runner: print the start line on its own line |
| dfc1464 | 2026-12-14 21:52 | isnotnullable (Opus 5.5) | CI: show which unit test is running and time-box the Windows test steps |
| 8be2f60 | 2026-12-14 21:48 | isnotnullable (Opus 5.5) | Add a work-in-progress notice to the README |
| a5ecd3e | 2026-12-14 21:38 | isnotnullable (Opus 5.5) | Add README, ROADMAP, CHANGES and THIRD_PARTY |
| 1b0ec42 | 2026-12-14 21:38 | isnotnullable (Opus 5.5) | Add CI for Linux x64 and Windows x64 |
| dace40a | 2026-12-14 21:38 | isnotnullable (Opus 5.5) | Add the hardware-differential instruction harness and unit tests |
| afac09c | 2026-12-14 21:38 | isnotnullable (Opus 5.5) | Add the build, public API, guest memory and integer interpreter |

## Before pull requests

| Commit | Time (UTC) | Author | Summary |
|---|---|---|---|
| 5bef8a3 | 2026-12-14 21:14 | isnotnullable | Initial commit (MIT licence) |
