# Contributing and maintaining

## Merging pull requests

Merge from the command line, with the commit times in UTC. Do not use the merge button on github.com: it stamps the merge commit with the time zone of the browser that pressed it.

* `tools/merge_pr.sh N` merges pull request N into `main` as a merge commit (`Merge PR #N: <title>`) with `TZ=UTC`, and pushes it. GitHub then shows the pull request as merged.
* By hand, the same steps are: `export TZ=UTC`, `git fetch origin pull/N/head`, `head=$(git rev-parse FETCH_HEAD)`, `git fetch origin main`, `git checkout -B main origin/main`, `git merge --no-ff -m "Merge PR #N: <title>" "$head"`, `git push origin main`.
* Merge only once CI is green on the pull request. CI's `Commit dates in UTC` job fails on any commit whose author or committer date isn't `+0000`.
* Commits made on the branches should be in UTC as well: run `git commit` with `TZ=UTC` set (for example `export TZ=UTC` in the shell you work in). Check with `git log -1 --format=%ad`; it should end in `+0000`.

## Describing machines

Name the machines that figures were measured on by kind, not by part: "a Zen+ desktop (Windows)", "a Linux Xeon", "Windows CI (AMD EPYC)". Leave out exact CPU models, GPUs, memory size, display resolution, driver versions and OS build numbers, in files and in pull request descriptions alike.

## Type names

Use bridge32's short names for fixed-size types, from `include/bridge32/types.h`: `u8`, `u16`, `u32`, `u64` for unsigned integers, `s8` to `s64` for signed ones, `f32` and `f64` for `float` and `double`, and `b32` for a 32-bit truth value (0 false, anything else true; use it for flags and for functions that answer yes or no). The public headers use them too. Plain `int` stays for counts, indices and status values, and `size_t` for sizes of host memory.

Code built for the 32-bit guest (the test DLLs, `tests/bench/dll`, the native comparison programs and `tests/insn`'s reference generator) keeps the `<stdint.h>` names, since it is written as an ordinary Windows or 32-bit program would be.
