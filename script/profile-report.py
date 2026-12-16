#!/usr/bin/env python3
"""Report on a stage-profiler recording (see plugin/include/StageProfiler.h).

  cmake -B build-prof -DCMAKE_BUILD_TYPE=Release -DT3K_PROFILE=ON
  cmake --build build-prof --target TONE3000_Standalone
  T3K_PROFILE_OUT=/tmp/rec.csv build-prof/plugin/TONE3000_artefacts/Release/Standalone/TONE3000
  script/profile-report.py /tmp/rec.csv

Any host works, the plugin records whenever T3K_PROFILE_OUT is set.

Report block times, deadline misses and inclusive stage times per callback
size and deadline. A sample rate change can alter the deadline at the same size.
"""
import collections
import sys


def pct(vals, p):
    return vals[round(p * (len(vals) - 1))]


def main():
    groups = collections.defaultdict(list)
    stages = collections.defaultdict(collections.Counter)
    with open(sys.argv[1]) as recording:
        for line in recording:
            f = line.rstrip("\n").split(",")
            if f[0] == "B":
                block, dur, frames, deadline_ns = map(int, f[1:5])
                groups[frames, deadline_ns].append((block, dur))
            elif f[0] == "S":
                stages[int(f[1])][f[2] + (f"#{f[3]}" if f[3] != "-1" else "")] += int(f[4])

    for (frames, deadline_ns), blocks in sorted(groups.items()):
        durs = sorted(dur / 1e3 for _, dur in blocks)
        misses = sum(dur > deadline_ns for _, dur in blocks)
        print(f"== {frames} frames, deadline {deadline_ns / 1e3:.1f} us, {len(blocks)} blocks, "
              f"{misses} misses ({100 * misses / len(blocks):.2f}%)")
        print(f"   block us  p50 {pct(durs, .5):.1f}  p99 {pct(durs, .99):.1f}  "
              f"p99.9 {pct(durs, .999):.1f}  max {durs[-1]:.1f}")
        series = collections.defaultdict(list)
        for block, _ in blocks:
            for stage, ns in stages[block].items():
                series[stage].append(ns / 1e3)
        print(f"   {'stage (us per block)':24s} {'blocks':>7s} {'mean':>8s} {'p99.9':>8s} {'max':>8s}")
        for stage, v in sorted(series.items(), key=lambda kv: -sum(kv[1]) / len(kv[1])):
            v.sort()
            print(f"   {stage:24s} {len(v):7d} {sum(v) / len(v):8.1f} {pct(v, .999):8.1f} {v[-1]:8.1f}")
        print()


if __name__ == "__main__":
    main()
