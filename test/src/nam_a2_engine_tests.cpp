// A2 models run on the simd engine of nam-a2-engine, which NamA2Engine.cpp
// registers as NeuralAmpModelerCore's A2 implementation. These tests hold
// that the registration is in place, and that the engine computes the model:
// every submodel in the test files against core's generic WaveNet, at small,
// odd and large block sizes and with the block size changing mid-stream.
#include "test_helpers.h"

#include "NAM/get_dsp.h"
#include "NAM/standard/a2/model.h"
#include "NAM/wavenet/model.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

// `in` through a freshly prewarmed `model`, in callbacks of the sizes in
// `blocks`, repeated.
std::vector<NAM_SAMPLE> render(nam::DSP& model, const std::vector<NAM_SAMPLE>& in,
                               const std::vector<int>& blocks) {
  model.Reset(kFs, *std::max_element(blocks.begin(), blocks.end()));
  std::vector<NAM_SAMPLE> out(in.size(), 0.0);
  const int total = static_cast<int>(in.size());
  for (int off = 0, call = 0; off < total; ++call) {
    const int frames = std::min(blocks[static_cast<size_t>(call) % blocks.size()], total - off);
    NAM_SAMPLE* inputPtrs[] = {const_cast<NAM_SAMPLE*>(in.data()) + off};
    NAM_SAMPLE* outputPtrs[] = {out.data() + off};
    model.process(inputPtrs, outputPtrs, frames);
    off += frames;
  }
  return out;
}

}  // namespace

TEST(NamA2EngineTest, TheEngineIsRegisteredWithCore) {
  auto registered = nam::a2::set_factory(nullptr);
  EXPECT_TRUE(static_cast<bool>(registered));
  nam::a2::set_factory(std::move(registered));
}

// The generic WaveNet is built from the same config through
// parse_config_json, which never takes the A2 path. It sums through Eigen in
// its own order, so the bound is a tolerance: 5e-5, the one core's
// test_a2_fast uses.
TEST(NamA2EngineTest, A2ModelsMatchTheGenericWaveNet) {
  const std::vector<std::vector<int>> blockPatterns = {
      {1}, {2}, {3}, {4}, {7}, {64}, {256}, {64, 47, 1, 256, 3, 32, 2}};
  constexpr double kTolerance = 5e-5;

  const auto noise = makeNoise(20000, 313, 0.5f);
  const std::vector<NAM_SAMPLE> in(noise.begin(), noise.end());

  for (const char* file : {"a2-amp-test.nam", "a2-amp-cab-test.nam", "a2-am-test-2.nam"}) {
    const auto container = nlohmann::json::parse(testFile(file).loadFileAsString().toStdString());
    for (const auto& entry : container["config"]["submodels"]) {
      const auto& model = entry["model"];
      int channels = 0;
      ASSERT_TRUE(nam::a2::is_a2_shape(model["config"], &channels)) << file;
      const auto weights = model["weights"].get<std::vector<float>>();

      for (const auto& blocks : blockPatterns) {
        auto genericConfig = nam::wavenet::parse_config_json(model["config"], kFs);
        auto generic = genericConfig.create(weights, kFs);
        auto shipped = nam::get_dsp(model);
        const auto expected = render(*generic, in, blocks);
        const auto actual = render(*shipped, in, blocks);
        double maxDiff = 0.0;
        for (size_t i = 0; i < in.size(); ++i)
          maxDiff = std::max(maxDiff, std::abs(static_cast<double>(expected[i]) - actual[i]));
        EXPECT_LT(maxDiff, kTolerance)
            << file << ", " << channels << " channels, " << blocks.front() << "-frame callbacks"
            << (blocks.size() > 1 ? " (mixed)" : "");
      }
    }
  }
}
