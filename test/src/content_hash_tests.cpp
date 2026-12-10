// Content hashes (ContentHash.h): the NAM recipe against NAM's own test
// vectors (test/files/nam-content-v1-vectors.json, the file the trainer and
// TONE3000 check their implementations with), the IR recipe against values
// computed independently, and that a local load carries the hash of each of
// its files.

#include "ContentHash.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

std::string readTestFile(const char* name) {
  return testFile(name).loadFileAsString().toStdString();
}

void append(Bytes& out, const Bytes& more) { out.insert(out.end(), more.begin(), more.end()); }
void appendU16(Bytes& out, uint32_t v) {
  for (int i = 0; i < 2; ++i)
    out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void appendU32(Bytes& out, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

Bytes int24(const std::vector<int>& samples) {
  Bytes out;
  for (const int s : samples)
    for (int i = 0; i < 3; ++i)
      out.push_back(static_cast<uint8_t>(static_cast<uint32_t>(s) >> (8 * i)));
  return out;
}

struct Chunk {
  std::string id;
  Bytes body;
};

Bytes chunkBytes(const Chunk& chunk) {
  Bytes out(chunk.id.begin(), chunk.id.end());
  appendU32(out, static_cast<uint32_t>(chunk.body.size()));
  append(out, chunk.body);
  if (chunk.body.size() % 2 != 0)
    out.push_back(0);
  return out;
}

// 24-bit mono PCM format chunk.
Chunk formatChunk(uint32_t sampleRate = 48000) {
  Bytes body;
  appendU16(body, 1);  // PCM
  appendU16(body, 1);  // channels
  appendU32(body, sampleRate);
  appendU32(body, sampleRate * 3);  // byte rate
  appendU16(body, 3);               // block align
  appendU16(body, 24);              // bits
  return {"fmt ", body};
}

Bytes wav(const std::vector<Chunk>& chunks) {
  Bytes body{'W', 'A', 'V', 'E'};
  for (const auto& chunk : chunks)
    append(body, chunkBytes(chunk));
  Bytes out{'R', 'I', 'F', 'F'};
  appendU32(out, static_cast<uint32_t>(body.size()));
  append(out, body);
  return out;
}

std::string irHash(const Bytes& file) { return t3k::content_hash::ir(file.data(), file.size()); }

// The samples below, hashed with Python's hashlib:
// sha256(b"ir-content-v1\0" + data).
const std::vector<int> kSamples{0, 1000, -1000, 8388607, -8388608, 5, 7};
const char* const kSamplesHash =
    "ir-content-v1:6fc5f5c8efd1cf67d700a95c5f955d41709c0098f1a0d00ee593d3e3378d38ce";

juce::var firstToneBlock(TONE3000Processor& proc) {
  const juce::var state = proc.getChainState(-1);
  if (const auto* lane = state["chain"].getArray())
    for (const auto& item : *lane)
      if (item["kind"].toString() == "tone")
        return item;
  return {};
}

}  // namespace

TEST(ContentHashTest, NamMatchesTheReferenceVectors) {
  std::string text = readTestFile("nam-content-v1-vectors.json");

  // One vector holds a literal past the range of a double (the file's notes
  // quote it too). nlohmann refuses such a file outright, so a .nam carrying
  // one never loads and never reaches the hasher; its refusal is that
  // vector's rejection.
  EXPECT_THROW(nlohmann::json::parse(text), nlohmann::json::exception);
  const std::string overflow = "1e309";
  for (size_t at = text.find(overflow); at != std::string::npos; at = text.find(overflow))
    text.replace(at, overflow.size(), "0");

  const auto file = nlohmann::json::parse(text);
  ASSERT_EQ(file["recipe"], "nam-content-v1");
  int checked = 0;
  for (const auto& vector : file["vectors"]) {
    const std::string name = vector["name"];
    if (name == "reject_infinite")
      continue;
    const std::string expected =
        vector["weights_hash"].is_null() ? std::string() : vector["weights_hash"].get<std::string>();
    EXPECT_EQ(t3k::content_hash::nam(vector["model"]), expected) << name;
    ++checked;
  }
  EXPECT_EQ(checked, 23);
}

TEST(ContentHashTest, NamRejectsWhatIsNotAModel) {
  EXPECT_EQ(t3k::content_hash::nam(nlohmann::json()), "");
  EXPECT_EQ(t3k::content_hash::nam(nlohmann::json::array({1, 2})), "");
  EXPECT_EQ(t3k::content_hash::nam(nlohmann::json::parse(R"({"architecture":"WaveNet"})")), "");
  EXPECT_EQ(t3k::content_hash::nam(
                nlohmann::json::parse(R"({"architecture":"WaveNet","config":7,"weights":[1]})")),
            "");

  // A model nested past any real container's depth.
  nlohmann::json deep = nlohmann::json::parse(R"({"architecture":"WaveNet","weights":[1]})");
  for (int i = 0; i < 100; ++i)
    deep = {{"architecture", "Sequential"}, {"config", {{"models", nlohmann::json::array({deep})}}}};
  EXPECT_EQ(t3k::content_hash::nam(deep), "");
}

TEST(ContentHashTest, IrHashesTheDataChunkAsStored) {
  EXPECT_EQ(irHash(wav({formatChunk(), {"data", int24(kSamples)}})), kSamplesHash);
}

TEST(ContentHashTest, IrIgnoresEverythingAroundTheAudio) {
  const Chunk data{"data", int24(kSamples)};
  const Chunk junk{"JUNK", Bytes(28)};
  const Chunk odd{"bext", Bytes(601, 0x20)};  // odd length: padded to a word
  const Chunk list{"LIST", Bytes{'I', 'N', 'F', 'O'}};

  EXPECT_EQ(irHash(wav({junk, formatChunk(), data})), kSamplesHash);
  EXPECT_EQ(irHash(wav({formatChunk(), odd, junk, data})), kSamplesHash);
  EXPECT_EQ(irHash(wav({formatChunk(), data, list})), kSamplesHash);
  // The same samples labelled with another sample rate.
  EXPECT_EQ(irHash(wav({formatChunk(44100), data})), kSamplesHash);
  // A format chunk after the audio still makes it a WAV.
  EXPECT_EQ(irHash(wav({data, formatChunk()})), kSamplesHash);
}

TEST(ContentHashTest, IrChangesWithTheAudio) {
  EXPECT_NE(irHash(wav({formatChunk(), {"data", int24({0, 1000, -1000, 8388607, -8388608, 5, 8})}})),
            kSamplesHash);
  EXPECT_NE(irHash(wav({formatChunk(), {"data", int24({0, 1000, -1000, 8388607, -8388608, 5})}})),
            kSamplesHash);
}

TEST(ContentHashTest, IrReadsAStreamedLengthAsTheRestOfTheFile) {
  for (const uint32_t declared : {0u, 0xffffffffu}) {
    Bytes file = wav({formatChunk(), {"data", int24(kSamples)}});
    // The data chunk is last: its size field sits 4 bytes before its body.
    const size_t sizeAt = file.size() - (kSamples.size() * 3 + 1) - 4;
    for (int i = 0; i < 4; ++i)
      file[sizeAt + static_cast<size_t>(i)] = static_cast<uint8_t>(declared >> (8 * i));
    // The rest of the file is the samples and their pad byte.
    Bytes rest = int24(kSamples);
    rest.push_back(0);
    Bytes exact = wav({formatChunk(), {"data", rest}});
    EXPECT_EQ(irHash(file), irHash(exact)) << declared;
    EXPECT_NE(irHash(file), "");
  }
}

TEST(ContentHashTest, IrRejectsWhatIsNotAWholeWav) {
  const Bytes full = wav({formatChunk(), {"data", int24(kSamples)}});
  EXPECT_EQ(irHash(Bytes(full.begin(), full.end() - 2)), "");            // truncated audio
  EXPECT_EQ(irHash(Bytes(64)), "");                                      // not RIFF
  EXPECT_EQ(irHash(Bytes(full.begin(), full.begin() + 20)), "");         // shorter than a header
  EXPECT_EQ(irHash(wav({{"data", int24(kSamples)}, {"JUNK", Bytes(40)}})), "");  // no format
  EXPECT_EQ(irHash(wav({formatChunk(), {"JUNK", Bytes(40)}})), "");      // no audio
  EXPECT_EQ(t3k::content_hash::ir(nullptr, 0), "");
}

// Values from the reference implementations: nam.models.content_hash for
// the .nam files, hashlib over the data chunk for the IRs.
TEST(ContentHashTest, HashesTheTestAssets) {
  const auto namHash = [](const char* name) {
    return t3k::content_hash::nam(nlohmann::json::parse(readTestFile(name)));
  };
  EXPECT_EQ(namHash("a2-amp-test.nam"),
            "nam-content-v1:393f38d9931146b312f803e9b4a2dba9443fc8dd79a33b3670214ed208349408");
  EXPECT_EQ(namHash("a2-amp-cab-test.nam"),
            "nam-content-v1:250e621fbbd9235641449d6f3166d6c079d0ce6074849aabae16e9b6f04d374d");

  const auto fileIrHash = [](const char* name) {
    juce::MemoryBlock bytes;
    EXPECT_TRUE(testFile(name).loadFileAsData(bytes));
    return t3k::content_hash::ir(bytes.getData(), bytes.getSize());
  };
  EXPECT_EQ(fileIrHash("cab-ir-test.wav"),
            "ir-content-v1:3e2f61b8467e532acec2820e7d7b7507e4862318fa3868a3e39b9ea956a32257");
  EXPECT_EQ(fileIrHash("reverb-ir-stereo-test.wav"),
            "ir-content-v1:96d389a4d2d4a48a4f8c969d38bdbeaa09f6bb4c15d44a8e962286c678b40dcc");
}

TEST(ContentHashTest, LocalLoadCarriesEachFilesHash) {
  TONE3000Processor proc;
  const juce::var res = proc.loadLocalTone(
      "My Pack", filesOf({testFileEntry("a2-amp-test.nam"), testFileEntry("a2-amp-cab-test.nam")}));
  ASSERT_TRUE(res["error"].isVoid()) << res["error"].toString().toStdString();
  ASSERT_TRUE(waitForChainLoaded(proc));

  // In the summary the UI reads, per model, and kept across a model switch.
  const auto hashOf = [&proc](const char* modelName) {
    const juce::var models = firstToneBlock(proc)["tone"]["models"];
    for (int i = 0; i < models.size(); ++i)
      if (models[i]["name"].toString() == modelName)
        return models[i]["content_hash"].toString();
    return juce::String("no such model");
  };
  const juce::String amp = "nam-content-v1:393f38d9931146b312f803e9b4a2dba9443fc8dd79a33b3670214ed208349408";
  const juce::String ampCab = "nam-content-v1:250e621fbbd9235641449d6f3166d6c079d0ce6074849aabae16e9b6f04d374d";
  EXPECT_EQ(hashOf("a2-amp-test"), amp);
  EXPECT_EQ(hashOf("a2-amp-cab-test"), ampCab);

  const juce::var block = firstToneBlock(proc);
  ASSERT_EQ(block["tone"]["models"].size(), 2);
  const juce::var other = block["tone"]["models"][1];
  ASSERT_TRUE(proc.switchModel(block["blockId"].toString().toStdString(), static_cast<int>(other["id"]), other));
  ASSERT_TRUE(waitForChainLoaded(proc));
  EXPECT_EQ(hashOf("a2-amp-test"), amp);
  EXPECT_EQ(hashOf("a2-amp-cab-test"), ampCab);

  TONE3000Processor ir;
  ir.loadLocalTone("cab-ir-test", filesOf({testFileEntry("cab-ir-test.wav")}));
  ASSERT_TRUE(waitForChainLoaded(ir));
  EXPECT_EQ(firstToneBlock(ir)["tone"]["models"][0]["content_hash"].toString(),
            juce::String("ir-content-v1:3e2f61b8467e532acec2820e7d7b7507e4862318fa3868a3e39b9ea956a32257"));
}
