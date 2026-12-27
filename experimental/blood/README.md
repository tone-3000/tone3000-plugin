# Experimental stereo sample-rate conversion

This standalone target compares Blood 0.0.23 with TONE3000's real
`ChainBoundaryResampler` from the pinned AudioDSPTools submodule. The normal
plugin build does not use this directory. The experiment keeps the existing
24-tap Lanczos response, the 48 kHz internal rate, channel order, warm-up
and callback boundaries. An identity callback isolates conversion costs.

The two passes retain a 32-frame history and use fixed-point phase counters.
Instead of interpolating the full 8,193-row table per sample they prepare only
the phases reachable at the selected rate. A dot product uses three groups of
eight floats. The timing includes crossing the C ABI in each direction.
This measures an algorithm, data layout and compiler change together.

## Compact C++ control

The standalone build also produces `resampling_cpp_bench`. Both executables
check their own candidate against the stock converter. The C++ control
uses the same 24 taps at every phase, including integer positions, and
the same fixed-point schedule. It uses native vector instructions when
available, sizes scratch buffers at preparation and writes callback output
directly into the return converter. Blood copies that output into its fixed
storage. The timings include these differences and the Blood ABI boundary.

For the C++ control alone, initialize the submodule and run the following
commands. No Blood compiler or runtime is needed in this configuration.

```sh
git submodule update --init plugin/AudioDSPTools
cmake -S experimental/blood -B build-cpp -G Ninja -DCMAKE_BUILD_TYPE=Release -DWITH_BLOOD=OFF
cmake --build build-cpp
ctest --test-dir build-cpp -V
```

## Run on a native Linux host

Install the [Blood 0.0.23 toolchain](https://github.com/anomalyco/blood/releases/tag/v0.0.23)
for the machine, Clang 18, Ninja and CMake 3.22 or later. Run from the repository root.

```sh
git submodule update --init plugin/AudioDSPTools
(cd experimental/blood/resampling && blood pkg fetch)
export CC=clang-18 CXX=clang++-18 BLOOD_CC=clang-18
blood version
cmake -S experimental/blood -B build-rates -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_FLAGS_RELEASE="-O3 -DNDEBUG -march=native"
cmake --build build-rates
ctest --test-dir build-rates -V
```

Omit `-march=native` to test the default Clang target. Record the CPU, compiler
and build flags. Run each executable five times on an idle machine and alternate
which one runs first. The test stops on an invalid result. No model or audio files
are needed.

## Reading the results

- `CHECK` compares the inner callback sizes, samples in both directions,
  impulse peak, stereo isolation, reset and the 48 kHz bypass. It covers
  blocks from 1 to 8,192 frames across multiple history wraps. Warm-up counts
  differ from the physical peak delay. The plugin measures the latter.
- `FOLD` measures the 18 kHz component inside the chain for a 30 kHz input.
  All three implementations pass the folded tone at close to unit amplitude.
  Matching samples provides no evidence of improved stopband rejection.
- `RESOURCE` estimates per-instance storage at 8,192 prepared frames from
  object sizes, capacity and WDL's page rounding. The reference table is
  shared. Exclude it from per-instance savings. These estimates omit allocator
  overhead, library code and runtime state. Both bypass wrappers exist for
  measurement. The actual plugin creates no boundary at 48 kHz.
- `RESULT` fields are case, Hz, frames, median batch time per call, individual
  p50, individual p99, median, p10 and p90 paired speedup, and two consumed
  output sums. Each time pair is stock then candidate, in nanoseconds.
  Speedup is stock time divided by candidate time. Values above 1 favor
  the candidate. A `compact_cpp/` prefix identifies the C++ control.
  Unprefixed rows use Blood. Exclude both bypass rows from speedup claims.

Each of 20 pairs alternates which implementation runs first. After reset and
at least 8,192 warm-up frames, the benchmark times 256 callbacks together,
then 256 individually for the latency distribution. Setup and logging are
outside the timer. The in-place case prepares 512 frames and includes the
same input restoration on both sides. The separate-buffer case prepares
8,192 frames. Both accommodate the reference's longest prefill of 70 frames.
Only 44.1, 48, 88.2, 96, 176.4 and 192 kHz are supported. The 48 kHz control
executes no converter.

The test does not measure a DAW session. Audit first-use thread registration,
runtime traps and library lifetime before considering real-time integration.
See [NOTICE](resampling/NOTICE) for the source licenses.

## Blood verification

The exports declare a zero heap-allocation budget in Blood.
The package grants no host capabilities. The C boundary permits only
the named exports. Inside the boundary typed failures carry input errors.
The wrapper maps failures to zero for C++. The version-matched `verify`
library is pinned in `package.lock` as a test-only dependency.

```sh
cd experimental/blood/resampling
blood pkg fetch
blood check
blood lint
BLOOD_NO_VERDICT_CACHE=1 blood test --release --guard
git diff --exit-code -- package.blood package.lock
```

The model uses the same scheduling function as the converter. At each
of the five active rate ratios, it explores reachable phases from
prefill under ten representative block sizes. It then checks closure
by applying every size from 1 through 8192 to every discovered state.
Each transition must return the requested frame count, fit the prepared
capacity and conserve total lag. This verifies the integer schedule.
The C++ comparison separately tests samples and the actual callback. These checks do not prove host ABI safety, runtime
allocation behavior or real-time scheduling guarantees.
