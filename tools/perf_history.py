#!/usr/bin/env python3
# Times b32_bench at several commits on this machine, for the performance
# table in README.md. Each commit is checked out into its own worktree and
# built in Release mode; the guest DLLs are built once (see PERFORMANCE.md)
# and shared, so every row runs the same guest code. The runs are
# interleaved, and each figure is the median over the rounds of b32_bench's
# own best-of-three.
#
#   tools/perf_history.py --bench-dll build-bench/bench.dll \
#       --zlib-dll build-zlib32/libzlib.dll --zlib-source zlib-native-src \
#       --lua-dll build-lua32/lua54.dll --lua-source lua-src \
#       ec0476b bd93093 2fc5a3a 41d4389 c3dd4cc 6537904 41af043 bb916ad
#
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 isnotnullable
import argparse, os, re, shutil, statistics, subprocess, sys

LINE = re.compile(r"^(.*?)\s+native\s+([\d.]+) ms\s+emulated\s+([\d.]+) ms")
PER = {"game frame": 100, "calls": 200000}          # b32_bench's counts without --quick


def sh(*cmd):
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)


def fmt(ms, name):
    for key, n in PER.items():
        if key in name:
            ms /= n
    if ms >= 100: return "%.0f ms" % ms
    if ms >= 1: return "%.3g ms" % ms
    if ms >= 1e-3: return "%.3g us" % (ms * 1e3)
    return "%.3g ns" % (ms * 1e6)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bench-dll", required=True)
    ap.add_argument("--zlib-dll"); ap.add_argument("--zlib-source")
    ap.add_argument("--lua-dll"); ap.add_argument("--lua-source")
    ap.add_argument("--rounds", type=int, default=7)
    ap.add_argument("--work", default="build-perf", help="directory for worktrees and builds")
    ap.add_argument("--cpu", help="pin the runs to this CPU with taskset")
    ap.add_argument("commits", nargs="+")
    a = ap.parse_args()
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    work = os.path.abspath(a.work)
    os.makedirs(work, exist_ok=True)
    run = ["taskset", "-c", a.cpu] if a.cpu and shutil.which("taskset") else []
    tail = [os.path.abspath(a.bench_dll)]
    defs = []
    if a.zlib_dll: tail += ["--zlib", os.path.abspath(a.zlib_dll)]
    if a.lua_dll: tail += ["--lua", os.path.abspath(a.lua_dll)]
    if a.zlib_source: defs.append("-DBRIDGE32_ZLIB_SOURCE=" + os.path.abspath(a.zlib_source))
    if a.lua_source: defs.append("-DBRIDGE32_LUA_SOURCE=" + os.path.abspath(a.lua_source))

    exe = {}
    for c in a.commits:
        src, bld = os.path.join(work, "src-" + c), os.path.join(work, "build-" + c)
        if not os.path.isdir(src):
            sh("git", "-C", repo, "worktree", "add", "--detach", src, c)
        sh("cmake", "-S", src, "-B", bld, "-DCMAKE_BUILD_TYPE=Release", *defs)
        sh("cmake", "--build", bld, "--config", "Release", "--target", "b32_bench", "-j")
        found = [p for p in (os.path.join(bld, "tests", "b32_bench"),
                             os.path.join(bld, "tests", "Release", "b32_bench.exe")) if os.path.exists(p)]
        exe[c] = found[0]

    times = {c: {} for c in a.commits}
    for r in range(a.rounds):
        for c in a.commits:
            out = subprocess.run(run + [exe[c]] + tail, capture_output=True, text=True).stdout
            if "different results" in out:
                sys.exit("%s: a benchmark gave a different result than native\n%s" % (c, out))
            for line in out.splitlines():
                m = LINE.match(line)
                if m:
                    times[c].setdefault(m.group(1).strip(), []).append((float(m.group(2)), float(m.group(3))))
        print("round %d of %d done" % (r + 1, a.rounds), file=sys.stderr)

    names = list(times[a.commits[0]])
    print("| Commit | " + " | ".join(names) + " |")
    print("|---|" + "---:|" * len(names))
    for c in a.commits:
        cells = []
        for n in names:
            nat = statistics.median(t[0] for t in times[c][n])
            emu = statistics.median(t[1] for t in times[c][n])
            cells.append("%.3gx (%s)" % (emu / nat, fmt(emu, n)))
        print("| %s | %s |" % (c, " | ".join(cells)))
    c = a.commits[-1]
    print("| native, 64-bit | " + " | ".join(fmt(statistics.median(t[0] for t in times[c][n]), n) for n in names) + " |")


if __name__ == "__main__":
    main()
