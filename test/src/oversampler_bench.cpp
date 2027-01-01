// Standalone benchmark for the chain oversampling filters and IR islands.
// Build this same file against each checkout, using the same flags:
//   c++ -std=c++17 -O2 -DNDEBUG -I plugin/include test/src/oversampler_bench.cpp -o os
//   cl /std:c++20 /EHsc /O2 /Ob2 /DNDEBUG /Iplugin/include test/src/oversampler_bench.cpp /Fe:os.exe
//   ./os > before.csv
//   ./os --dump before.f32
// Compare the two dumps byte for byte with cmp or fc /b. They include the
// signal handed to the callback as well as the final output. Timings cover
// both filter directions, with the island's input refreshed for each call.
// No model or convolution runs inside the callback.
#include "ChainOversampler.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <vector>

namespace {

void measure(int factor, int frames, int islandChannels, std::ofstream* dump) {
  const int channels = islandChannels ? islandChannels : 2;
  const int size = islandChannels ? frames * factor : frames;
  ChainOversampler os;
  os.prepare(factor, frames);
  std::mt19937 rng(1);
  std::vector<float> input(2 * size), out(2 * size);
  for (auto& sample : input)
    sample = static_cast<float>(rng() >> 8) * 0x1p-23f - 1.0f;
  float* in[] = {input.data(), input.data() + size};
  float* result[] = {out.data(), out.data() + size};
  auto record = [&](float* const* data, int n) {
    if (dump)
      for (int ch = 0; ch < channels; ++ch)
        dump->write(reinterpret_cast<const char*>(data[ch]), n * sizeof(float));
  };
  auto run = [&] {
    if (islandChannels) {
      std::copy_n(input.data(), channels * size, out.data());
      os.processBaseRateIsland(result, channels, size, record);
    } else {
      os.process(in, result, frames, [&](float**, float** data, int n) { record(data, n); });
    }
    record(result, size);
  };

  for (int i = 0; i < 8; ++i)
    run();
  if (dump)
    return;

  const int blocks = 48000 / frames;
  double times[7]{};
  double checksum = 0.0;
  for (auto& time : times) {
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < blocks; ++i) {
      run();
      checksum += result[i % channels][i % size];
    }
    time = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start)
               .count() / (frames * blocks);
  }
  std::sort(std::begin(times), std::end(times));
  std::printf("%s,%d,%d,%d,%.3f,%.9g\n", islandChannels ? "island" : "chain", channels,
              frames, factor, times[3], checksum);
}

}  // namespace

int main(int argc, char** argv) {
  std::ofstream dump;
  if (argc == 3 && std::strcmp(argv[1], "--dump") == 0) {
    dump.exceptions(std::ios::failbit | std::ios::badbit);
    dump.open(argv[2], std::ios::binary);
  } else if (argc == 1) {
    std::puts("path,channels,frames,factor,median_ns_per_base_frame,checksum");
  } else {
    std::fprintf(stderr, "Usage: %s [--dump file.f32]\n", argv[0]);
    return 1;
  }
  for (int frames : {32, 128, 511})
    for (int factor : {2, 4, 8})
      for (int islandChannels : {0, 1, 2})
        measure(factor, frames, islandChannels, dump.is_open() ? &dump : nullptr);
  if (dump.is_open())
    dump.close();
}
