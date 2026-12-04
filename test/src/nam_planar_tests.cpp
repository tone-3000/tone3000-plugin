// On ARM and x86-64, NeuralAmpModelerCore runs A2 models on its planar
// kernels (NAM/wavenet/a2_planar.h; NEON, SSE2 and AVX) instead of the
// portable a2_fast model. They are only allowed to be faster: the same float
// bits out, sample for sample. This pins that for every submodel in the test
// files, at block sizes that hit each kernel path (whole tiles, four-frame
// tiles, 1-3 frame tails) and with the block size changing mid-stream.
//
// An x86-64 processor with AVX2 runs the eight-lane kernels, which take a
// block in runs of 32, 16 and 8 frames and leave the rest to the four-lane
// ones. Every other x86-64 processor runs four lanes throughout, so on a
// machine that runs eight the four-lane model is built and checked as well:
// both are what users get, and CI only has the one kind of machine.
#include "test_helpers.h"

#include "NAM/get_dsp.h"
#include "NAM/wavenet/a2_fast.h"
#include "NAM/wavenet/a2_planar.h"
#include "NAM/wavenet/model.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace {

// `in` through a freshly prewarmed `model`, in callbacks of the sizes in
// `blocks`, repeated.
std::vector<NAM_SAMPLE> render(nam::DSP& model, const std::vector<NAM_SAMPLE>& in,
                               const std::vector<int>& blocks) {
  model.ResetAndPrewarm(kFs, *std::max_element(blocks.begin(), blocks.end()));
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

TEST(NamPlanarTest, A2ModelsMatchThePortableFastPathBitForBit) {
  const std::vector<std::vector<int>> blockPatterns = {
      {1},  {2},  {3},  {4},  {5},  {6},  {7},  {8},  {9},  {15}, {16},  {17},
      {24}, {31}, {32}, {33}, {40}, {47}, {48}, {63}, {64}, {65}, {256}, {64, 47, 1, 256, 3, 32, 2},
      {9, 48, 7, 16, 63, 8, 25}};

  // Long enough for every layer's history to wrap several times.
  const auto noise = makeNoise(20000, 313, 0.5f);
  const std::vector<NAM_SAMPLE> in(noise.begin(), noise.end());

  for (const char* file : {"a2-amp-test.nam", "a2-amp-cab-test.nam", "a2-am-test-2.nam"}) {
    const auto container = nlohmann::json::parse(testFile(file).loadFileAsString().toStdString());
    for (const auto& entry : container["config"]["submodels"]) {
      const auto& model = entry["model"];
      int channels = 0;
      ASSERT_TRUE(nam::wavenet::a2_fast::is_a2_shape(model["config"], &channels)) << file;
      const auto weights = model["weights"].get<std::vector<float>>();

      for (const auto& blocks : blockPatterns) {
        auto portable =
            nam::wavenet::a2_fast::create_a2_fast_reference_model(channels, weights, kFs);
        auto shipped = nam::get_dsp(model);
        const auto expected = render(*portable, in, blocks);
        const auto actual = render(*shipped, in, blocks);
        EXPECT_EQ(std::memcmp(expected.data(), actual.data(), in.size() * sizeof(NAM_SAMPLE)), 0)
            << file << ", " << channels << " channels, " << blocks.front() << "-frame callbacks"
            << (blocks.size() > 1 ? " (mixed)" : "");

#if defined(NAM_A2_PLANAR)
        if (nam::wavenet::a2_fast::a2_planar_runs_wide()) {
          auto fourLanes = nam::wavenet::a2_fast::create_a2_planar_model(channels, weights, kFs,
                                                                         /*allow_wide=*/false);
          ASSERT_NE(fourLanes, nullptr) << file << ", " << channels << " channels";
          const auto narrow = render(*fourLanes, in, blocks);
          EXPECT_EQ(
              std::memcmp(expected.data(), narrow.data(), in.size() * sizeof(NAM_SAMPLE)), 0)
              << file << ", " << channels << " channels, " << blocks.front()
              << "-frame callbacks" << (blocks.size() > 1 ? " (mixed)" : "") << ", four lanes";
        }
#endif
      }
    }
  }
}

// The test above pins the planar kernels to a2_fast, bit for bit. This one
// closes the chain back to the model a2_fast stands in for: the generic
// WaveNet, built from the same config straight through parse_config_json so
// the A2 dispatch never kicks in. That path sums through Eigen in its own
// order, so this is a tolerance, not bits; 5e-5 is the bound the core's own
// test_a2_fast uses against synthetic weights, held here on real models, at
// the small and odd block sizes that test does not reach.
TEST(NamPlanarTest, A2ModelsMatchTheGenericWaveNet) {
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
      ASSERT_TRUE(nam::wavenet::a2_fast::is_a2_shape(model["config"], &channels)) << file;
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
