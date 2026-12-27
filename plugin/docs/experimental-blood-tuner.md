# Experimental Blood tuner

The opt-in period search runs on the message thread when the tuner needs
a fresh reading. The original C++ detector remains the default. The audio
thread still writes samples to the same ring. The change leaves the display,
thresholds, decimation, interpolation, cache lifetime and state unchanged.

## Try it on native Linux x86-64 or arm64

Use the usual plugin build instructions and add
`-DT3K_EXPERIMENTAL_BLOOD_TUNER=ON` at configure time. Install Blood
0.0.23 on PATH first. Before the first build, run
`(cd experimental/blood/tuner && blood pkg fetch)` from the repository root
to resolve the pinned test package. The runtime has a private prefix. The
plugin and DspTests link the generated static archive. Omit the option
with a fresh build directory to build without the compiler or runtime.

The archive is built with `BLOOD_CPU=generic`. This avoids requiring AVX2
on every x86-64 machine that loads the experimental plugin. The build host
still needs a CPU that can run the Blood compiler.

## Run the standalone comparison

Use a JUCE 9.0.7 checkout. From the repository root, run

```sh
set -e
(cd experimental/blood/tuner && blood pkg fetch)
export CC=clang-18 CXX=clang++-18 BLOOD_CC=clang-18
cmake -G Ninja -S experimental/blood/tuner -B build-tuner \
  -DJUCE_SOURCE_DIR=/path/to/JUCE -DCMAKE_BUILD_TYPE=Release \
  "-DCMAKE_CXX_FLAGS_RELEASE=-O3 -march=native -DNDEBUG"
cmake --build build-tuner --target TunerBloodBench
build-tuner/TunerBloodBench
```

### Windows x64 comparison

The Windows benchmark runs the same detector, input and fallback checks
through a DLL. Blood 0.0.23 cannot emit a Windows static library. The
Windows plug-in keeps using the original detector and needs no DLL.

Use PowerShell 7.4 or newer with the x64 Visual Studio developer environment,
MSVC, Clang, LLD, CMake, Ninja, Blood 0.0.23 and JUCE 9.0.7. Set
`JUCE_SOURCE_DIR` in the environment to the JUCE checkout. Save the whole
block as one `.ps1` file outside the checkout. From the repository root,
run `pwsh -NoProfile -File <path-to-script>`. This stops the benchmark
if a command fails, even when an older executable still exists.

```powershell
#Requires -Version 7.4
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
Push-Location experimental/blood/tuner
try {
  blood pkg fetch
  blood check
  blood lint
  $env:BLOOD_NO_VERDICT_CACHE = '1'
  blood test --release --guard
} finally {
  Pop-Location
}
cmake -G Ninja -S experimental/blood/tuner -B build-tuner `
  "-DCMAKE_C_COMPILER=cl.exe" "-DCMAKE_CXX_COMPILER=cl.exe" `
  "-DJUCE_SOURCE_DIR=$env:JUCE_SOURCE_DIR" -DCMAKE_BUILD_TYPE=Release `
  "-DCMAKE_CXX_FLAGS_RELEASE=/O2 /DNDEBUG /fp:precise"
cmake --build build-tuner --target TunerBloodBench
1..3 | ForEach-Object {
  .\build-tuner\TunerBloodBench.exe
  if ($LASTEXITCODE -ne 0) { throw "Tuner check failed" }
}
```

Keep the generated `t3k_yin.dll` next to the executable. Compare timings
on the same machine. The Windows comparison uses baseline x64 MSVC
settings and a generic Blood build. The Linux example uses a native C++
build and generic Blood. With Ninja Multi-Config, pass `--config Release`
to the build and run `TunerBloodBench-Release.exe`.

### What the comparison covers

The test builds the detector twice and forces an uncached analysis per
simulated 30 Hz UI tick. It compares frequency, confidence and level on
tones, a sweep, harmonics, noise, DC, a quiet tone and silence at six
rates. A separate fault injection clears the scratch array and returns
zero to exercise C++ recovery. During normal measurement a zero return
aborts the comparison.

Blood computes differences for 32 adjacent lags at once and stops at
the first qualifying minimum. It preserves the double-precision sum order
for each lag. It needs about 17 kB of local numeric scratch plus runtime
and compiler stack usage. One extra lag supports interpolation.

Each run measures 20 pairs in alternating order. Each side resets and
warms up, times 256 blocks together, then times 256 blocks individually.
The CSV fields after `RESULT` are case, Hz, frames, median batch time per
block (reference, candidate), individual p50 and p99 (same order), median,
p10 and p90 of paired reference/candidate ratios, and two output checksums.
Times are in nanoseconds. A ratio above 1 favors the candidate.

A block here is a fresh detector reading, including the ring write and
JUCE result object. Warm-up, display drawing and idle ticks are excluded.
Measure on the same machine and repeat the executable at least three times.
Do not infer a change to the audio buffer deadline or the overall plugin CPU
percentage from the detector speedup.

## Compare the search algorithm

The standalone target can run the same 32-lag search in Blood, C++ and Rust.
Each comparison with the original detector measures 32-lag batching and
early exit together. Batching can help even when there is no early exit.
Install a Rust 2024 toolchain and add
`-DT3K_YIN_CONTROLS=ON` to the standalone CMake configuration above.
Rebuild the same target. It links a Rust shared library from the build
directory. Keep this library next to the executable on Windows.

Run the executable with one argument, `blood`, `cpp` or `rust`. Without
an argument it uses Blood. Each invocation compares one implementation
against the original C++ detector. Unknown or disabled choices exit with
status 2. Run each choice first, second and third once to vary process order.

```sh
set -e
for backend in blood cpp rust cpp rust blood rust blood cpp; do
  ./build-tuner/TunerBloodBench "$backend"
done
rustc --edition 2024 --test experimental/blood/tuner/control.rs -o build-tuner/test-yin
./build-tuner/test-yin
```

For baseline x64 comparisons omit `-march=native` on Linux. Compile the C++
control and the original detector with the same flags. The Rust control
uses rustc's default CPU target and Blood uses its generic target.
The C++ control is compiled into the executable. Rust crosses a shared
library boundary. No control runs in a shipping plug-in or on the audio thread.

## Blood verification

The exported kernels declare a zero heap-allocation budget in Blood.
The package grants no host capabilities. The C boundary permits only
the named exports. Inside the boundary typed failures carry input errors.
The wrapper maps failures to zero for C++. The version-matched `verify`
library is pinned in `package.lock` as a test-only dependency.

```sh
cd experimental/blood/tuner
blood pkg fetch
blood check
blood lint
BLOOD_NO_VERDICT_CACHE=1 blood test --release --guard
git diff --exit-code -- package.blood package.lock
```

The tests check invalid ranges, an all-zero window and 64 generated
periodic signals, including a minimum at the last allowed lag. These checks do not prove host ABI safety, runtime
allocation behavior or real-time scheduling guarantees.
