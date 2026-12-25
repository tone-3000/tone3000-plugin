#include "SharedRig.h"

namespace t3k::rigs {

const std::vector<juce::String>& parameterIds() {
  // chainSolo* stays out on purpose: solo is monitoring state, not tone,
  // and a preset saved mid-audition must not load with a chain muted.
  static const std::vector<juce::String> ids = {
      "inputLevel",     "outputLevel",      "outputBalance",
      "toneBass",       "toneMid",          "toneTreble",
      "gateThreshold",  "gateEnabled",      "gateRelease",
      "gateHold",       "gateRange",        "toneEqEnabled",
      "pitchEnabled",   "pitchSemitones",   "pitchStep",
      "pitchTonality",  "pitchWindow",      "pitchMix",
      "spreadEnabled",  "spreadOffset",     "spreadWobble",
      "spreadWobbleEnabled", "spreadCrossover", "spreadCrossoverEnabled",
      "spreadDiffuseEnabled",
      "alignEnabled",   "alignOffset",      "alignWobble",
      "alignWobbleEnabled", "alignCrossover", "alignCrossoverEnabled",
      "alignDiffuseEnabled",
      "chainPanLeft",   "chainPanRight",    "chainPanLinked",
      "chainInvertLeft", "chainInvertRight",
  };
  return ids;
}

namespace {

using juce::String;
using Tree = juce::ValueTree;
using juce::Result;

constexpr const char* lanes[] = {"HeadChainBlocks", "ChainBlocks", "RightChainBlocks", "TailChainBlocks"};
constexpr const char* digits = "0123456789";

bool label(const String& text, int limit) {
  if (text.length() > limit || text.trim() != text) return false;
  for (auto p = text.getCharPointer(); !p.isEmpty(); ++p)
    if (!juce::CharacterFunctions::isLetterOrDigit(*p) && !String(" -_+&'()#,.").containsChar(*p))
      return false;
  return true;
}

bool flag(const String& field) { return field == "0" || field == "1"; }

bool id(const String& field) {
  return field.length() <= 10 && field.containsOnly(digits) && field.getLargeIntValue() > 0 &&
         field.getLargeIntValue() <= 2147483647;
}

bool number(const String& field, double lo, double hi) {
  const auto magnitude = field.startsWithChar('-') ? field.substring(1) : field;
  const auto whole = magnitude.upToFirstOccurrenceOf(".", false, false);
  const auto fraction = magnitude.fromFirstOccurrenceOf(".", false, false);
  return field.length() <= 18 && whole.isNotEmpty() && whole.containsOnly(digits) &&
         fraction.containsOnly(digits) && field.getDoubleValue() >= lo && field.getDoubleValue() <= hi;
}

bool side(const String& s) { return s == "-" || s == "left" || s == "right"; }

bool parseBlock(const juce::StringArray& f, Tree block) {
  // Lane, format, tone and model, three switches, four unit values, EQ
  // switches, then six bands each with a shape, frequency, gain and Q.
  if (f.size() != 37 || (f[1] != "nam" && f[1] != "ir") || !id(f[2]) || !id(f[3]))
    return false;
  block.setProperty("type", f[1], nullptr);
  block.setProperty("toneId", f[2].getIntValue(), nullptr);
  block.setProperty("activeModelId", f[3].getIntValue(), nullptr);
  int i = 4;
  for (auto key : {"enabled", "normalize", "irStereo"}) {
    if (!flag(f[i])) return false;
    block.setProperty(key, f[i++] == "1", nullptr);
  }
  for (auto key : {"inputGain", "outputGain", "mix", "slimSize"}) {
    if (!number(f[i], 0, 1)) return false;
    block.setProperty(key, f[i++].getDoubleValue(), nullptr);
  }
  Tree eq("Eq");
  for (auto key : {"enabled", "pre"}) {
    if (!flag(f[i])) return false;
    eq.setProperty(key, f[i++] == "1", nullptr);
  }
  for (int b = 0; b < 6; ++b) {
    Tree band("Band");
    const auto type = f[i++];
    if (b == 0 ? type != "lowshelf" && type != "lowcut"
               : b == 5 ? type != "highshelf" && type != "highcut" : type != "bell")
      return false;
    if (!number(f[i], 20, 20000) || !number(f[i + 1], -15, 15) || !number(f[i + 2], 0.1, 10))
      return false;
    band.setProperty("type", type, nullptr);
    for (auto key : {"freqHz", "gainDb", "q"})
      band.setProperty(key, f[i++].getDoubleValue(), nullptr);
    eq.appendChild(band, nullptr);
  }
  block.appendChild(eq, nullptr);
  return true;
}

}  // namespace

bool officialDownload(const String& url, int modelId) {
  const auto path = "/api/v1/models/" + String(modelId) + "/download/";
  return modelId > 0 && (url.startsWith("https://www.tone3000.com" + path) ||
                         url.startsWith("https://tone3000.com" + path));
}

bool validHandle(const String& handle) {
  return handle.isNotEmpty() && handle.length() <= 40 && handle != "." && handle != ".." &&
         handle.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.");
}

bool Recipe::matches(const String& search, const String& filter) const {
  if ((filter == "Mono" && stereo()) || (filter == "Stereo" && !stereo())) return false;
  String terms = credits.name + " " + credits.creator + " " + credits.style;
  for (const auto& block : blocks)
    terms << " " << block["type"].toString() << " " << block["toneId"].toString()
          << " " << block["activeModelId"].toString();
  for (const auto& term : juce::StringArray::fromTokens(search, false))
    if (!terms.containsIgnoreCase(term)) return false;
  return true;
}

Result parse(const String& text, Recipe& recipe) {
  const auto bad = Result::fail("Invalid or incomplete rig recipe.");
  if (text.getNumBytesAsUTF8() > maxBytes) return Result::fail("Recipes must be under 32 KB.");
  const auto lines = juce::StringArray::fromLines(text.replace("\r\n", "\n").trimEnd());
  if (lines[0] != "T3K-RIG|1") return Result::fail("Choose a version 1 .t3krig recipe.");
  if (lines[lines.size() - 1] != "END") return bad;
  const auto credits = juce::StringArray::fromTokens(lines[1], "|", "");
  if (credits.size() != 3 || credits[0].isEmpty() || !label(credits[0], 60) ||
      (!credits[1].isEmpty() && !validHandle(credits[1])) || !label(credits[2], 40))
    return Result::fail("Check the rig name, public handle and style.");
  const auto routing = juce::StringArray::fromTokens(lines[2], "|", "");
  if (routing.size() != 4 || !flag(routing[0]) || !flag(routing[1]) || !side(routing[2]) || !side(routing[3]))
    return bad;
  Recipe out;
  out.credits = {credits[0], credits[1], credits[2]};
  out.text = lines.joinIntoString("\n");
  out.preset = Tree("T3KPreset");
  out.preset.setProperty("name", out.credits.name, nullptr);
  Tree snapshot("ChainSnapshot"), params("Params");
  snapshot.setProperty("stereoEnabled", routing[0] == "1", nullptr);
  snapshot.setProperty("spreadPre", routing[1] == "1", nullptr);
  if (routing[2] != "-") {
    snapshot.setProperty("branched", true, nullptr);
    snapshot.setProperty("branchSide", routing[2], nullptr);
  }
  if (routing[3] != "-") {
    snapshot.setProperty("merged", true, nullptr);
    snapshot.setProperty("mergeSide", routing[3], nullptr);
  }
  for (int lane = 0; lane < 4; ++lane)
    if ((lane != 0 || routing[2] != "-") && (lane != 3 || routing[3] != "-"))
      snapshot.appendChild(Tree(lanes[lane]), nullptr);

  int row = 3;
  for (const auto& key : parameterIds()) {
    const auto f = juce::StringArray::fromTokens(lines[row++], "|", "");
    if (f.size() != 2 || f[0] != key || !number(f[1], 0, 1)) return bad;
    Tree param("Param");
    param.setProperty("id", key, nullptr);
    param.setProperty("normalized", f[1].getDoubleValue(), nullptr);
    params.appendChild(param, nullptr);
  }

  int previous = 0;
  if (lines.size() - row - 1 > maxBlocks + 20) return bad;
  for (; row < lines.size() - 1; ++row) {
    const auto f = juce::StringArray::fromTokens(lines[row], "|", "");
    if (f[0].length() != 1 || !f[0].containsOnly("0123")) return bad;
    const int lane = f[0].getIntValue();
    auto parent = snapshot.getChildWithName(lanes[lane]);
    if (lane < previous || !parent.isValid()) return bad;
    previous = lane;
    Tree block("ChainBlock");
    block.setProperty("id", juce::Uuid().toString(), nullptr);
    if (f.size() == 2 && f[1] == "insert") {
      block.setProperty("type", "insert", nullptr);
    } else {
      if (!parseBlock(f, block)) return bad;
      out.blocks.push_back(block);
      if (out.blocks.size() > maxBlocks) return Result::fail("Share up to 16 models per rig.");
    }
    parent.appendChild(block, nullptr);
  }
  out.preset.appendChild(snapshot, nullptr);
  out.preset.appendChild(params, nullptr);
  recipe = std::move(out);
  return Result::ok();
}

Result encode(const Credits& credits, const Tree& snapshot, const std::vector<float>& normalized, Recipe& recipe) {
  if (!snapshot.hasType("ChainSnapshot") || normalized.size() != parameterIds().size())
    return Result::fail("Could not read the current rig.");
  if (!label(credits.name, 60) || credits.name.isEmpty() || !label(credits.style, 40))
    return Result::fail("Use a short name and style without paths or URLs.");
  if (credits.creator.isNotEmpty() && !validHandle(credits.creator))
    return Result::fail("Enter a public handle without @, or leave it empty.");
  String text;
  text << "T3K-RIG|1\n" << credits.name << "|" << credits.creator << "|" << credits.style << "\n"
       << int(bool(snapshot["stereoEnabled"])) << "|" << int(bool(snapshot["spreadPre"])) << "|"
       << snapshot.getProperty("branchSide", "-").toString() << "|"
       << snapshot.getProperty("mergeSide", "-").toString();
  for (size_t i = 0; i < normalized.size(); ++i)
    text << "\n" << parameterIds()[i] << "|" << String(normalized[i], 9);

  for (int lane = 0; lane < 4; ++lane) {
    for (const auto& block : snapshot.getChildWithName(lanes[lane])) {
      text << "\n" << lane << "|";
      if (block["type"].toString() == "insert") {
        text << "insert";
        continue;
      }
      const auto tone = juce::JSON::parse(block["toneJson"].toString());
      if (!tone.isObject() || bool(tone["local"]) || !bool(tone.getProperty("is_public", true)) ||
          int(block["toneId"]) <= 0 || int(block["activeModelId"]) <= 0)
        return Result::fail("Replace local or private tones with public TONE3000 tones.");
      // During a swap the engine may still be playing the old tone. The IDs
      // already describe the new one, so take the format from it too.
      auto format = tone["format"].toString();
      if (format.isEmpty()) format = tone["platform"].toString();
      if (format.isEmpty()) format = block["type"].toString();
      if (!format.equalsIgnoreCase("nam") && !format.equalsIgnoreCase("ir"))
        return Result::fail("Only NAM and IR tones can be shared.");
      text << format.toLowerCase() << "|" << int(block["toneId"]) << "|" << int(block["activeModelId"]);
      for (auto key : {"enabled", "normalize", "irStereo"})
        text << "|" << int(bool(block[key]));
      for (auto key : {"inputGain", "outputGain", "mix", "slimSize"})
        text << "|" << String(double(block[key]), 9);
      const auto eq = block.getChildWithName("Eq");
      text << "|" << int(bool(eq["enabled"])) << "|" << int(bool(eq["pre"]));
      for (const auto& band : eq) {
        text << "|" << band["type"].toString();
        for (auto key : {"freqHz", "gainDb", "q"})
          text << "|" << String(double(band[key]), 9);
      }
    }
  }
  return parse(text + "\nEND", recipe);
}

}  // namespace t3k::rigs
