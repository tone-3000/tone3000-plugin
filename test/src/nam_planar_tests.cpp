// On ARM, and on x86-64 Windows and Linux, NeuralAmpModelerCore runs A2
// models on its planar kernels (NAM/wavenet/a2_planar.h; NEON and SSE2)
// instead of the portable a2_fast model. They are only allowed to be faster:
// the same float bits out, sample for sample. This pins that for every
// submodel in the test files, at block sizes that hit each kernel path (whole
// tiles, four-frame tiles, 1-3 frame tails) and with the block size changing
// mid-stream. Where the kernels are not built (Intel Macs), get_dsp builds
// the portable model and this compares it with itself.
#include "test_helpers.h"

#include "NAM/get_dsp.h"
#include "NAM/wavenet/a2_fast.h"

#include <gtest/gtest.h>

#include <algorithm>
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
      {1}, {2}, {3}, {4}, {5}, {6}, {7}, {8}, {31}, {32}, {33}, {47}, {64}, {256},
      {64, 47, 1, 256, 3, 32, 2}};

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
      }
    }
  }
}
