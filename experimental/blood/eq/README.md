# Experimental Blood block EQ

This standalone target compares the plugin's actual `BlockEq.cpp` with
a Blood implementation. It does not change the plugin or load a library
in a host. Blood computes RBJ coefficients when settings change. The hot
loop processes stereo channels in parallel and groups up to three
consecutive active stages. In mono with just one or two active
bands, a scalar C++ loop uses the same Blood coefficients and state. No
second channel or full group is available to parallelize in that case.
Delay state stays attached to the original
band index, including when a mono block leaves the right channel idle.

## Reproduce

Use a native Linux x86-64 or arm64 machine, Blood 0.0.23 on PATH, CMake,
Ninja and a JUCE 9.0.7 checkout. From the repository root, run

```sh
(cd experimental/blood/eq && blood pkg fetch)
export CC=clang-18 CXX=clang++-18 BLOOD_CC=clang-18
cmake -G Ninja -S experimental/blood/eq -B build-eq \
  -DJUCE_SOURCE_DIR=/path/to/JUCE -DCMAKE_BUILD_TYPE=Release \
  "-DCMAKE_CXX_FLAGS_RELEASE=-O3 -march=native -DNDEBUG"
cmake --build build-eq --parallel 3
ctest --test-dir build-eq -V
```

Record CPU and compiler versions. Repeat the last step three times. Report
the median per configuration and flag any slower runs. Clang 18 uses its
normal within-expression contraction (`-ffp-contract=on`). On native FMA
x86 and AArch64 builds the Blood kernel fuses the same products. To check
separate rounding, configure with `-DT3K_EQ_SEPARATE_OPS=ON` and rebuild.
The MSVC control uses its default precise mode. Other compilers use
separate operations. Blood uses `--release --opt 3`.

Each run measures 20 pairs in alternating order. Each side resets and
warms up, times 256 blocks together, then times 256 blocks individually.
The CSV fields after `RESULT` are case, Hz, frames, median batch time per
block (reference, candidate), individual p50 and p99 (same order), median,
p10 and p90 of paired reference/candidate ratios, and two output checksums.
Times are in nanoseconds. A ratio above 1 favors the candidate.

## Scope

- Verification runs from 44.1 to 384 kHz. It covers transitions between
  mono and stereo, changing sizes, all filter types, activation at 0.05 dB,
  clamping, bypass, pre/post changes, reset and moving parameters. Both
  peak error and relative RMS must stay at or below 1e-5.
- Timings cover steady active filtering at 48 kHz, with one to six
  active bands, mono and stereo, at 32, 64, 128 and 512 frames. Both paths
  read the same input sequence. Preparation, edits and input restoration
  are outside the timed interval. No model or graph is active.
- `RESOURCE` measures C++ object sizes only. The Blood shared library,
  stack, runtime bookkeeping and any first-use costs are separate.
- A failed processing call clears the experimental block and delay state
  and fails the test. The adapter is for measurement only. Host integration
  would require a real-time audit of runtime entry, errors and teardown.
  These numbers compare two implementations, not languages in isolation.

## Blood verification

The exported kernels declare a zero heap-allocation budget in Blood.
The package grants no host capabilities. The C boundary permits only
the named exports. Inside the boundary typed failures carry input errors.
The wrapper maps failures to zero for C++. The version-matched `verify`
library is pinned in `package.lock` as a test-only dependency.

```sh
cd experimental/blood/eq
blood pkg fetch
blood check
blood lint
BLOOD_NO_VERDICT_CACHE=1 blood test --release --guard
git diff --exit-code -- package.blood package.lock
```

Blood tests cover unity gain, malformed layouts and invalid indices without
partial mutation, and 512 generated stability checks at 48 kHz. The C++
harness passes NaN and both infinities into each design parameter and
checks that rejection preserves the coefficients. It also checks that a
rejected edit or sample rate leaves the last configuration usable.
These checks do not
prove host ABI safety, runtime allocation behavior or real-time scheduling
guarantees.
