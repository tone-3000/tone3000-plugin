// The demonstration uses only the existing test fixtures and a synthetic
// plucked riff. Nothing from the player's library is read or copied.
void example(const File& fixtures, const File& out) {
  ValueTree preset("T3KPreset"), params("Params"), gate("Param"), snapshot("ChainSnapshot"), lane("ChainBlocks");
  preset.setProperty("schemaVersion", 1, nullptr);
  preset.setProperty("name", "Amp and cab", nullptr);
  preset.setProperty("id", juce::Uuid().toString(), nullptr);
  gate.setProperty("id", "gateEnabled", nullptr);
  gate.setProperty("value", 0.0, nullptr);
  params.appendChild(gate, nullptr);
  preset.appendChild(params, nullptr);
  for (int i = 0; i < 2; ++i) {
    juce::MemoryBlock bytes;
    check(fixtures.getChildFile(i ? "cab-ir-test.wav" : "a2-amp-test.nam").loadFileAsData(bytes),
          "Run this command at the root of the source tree.");
    ValueTree block("ChainBlock"), cache("ModelCache"), model("CachedModel");
    block.setProperty("id", i ? "cab" : "amp", nullptr);
    block.setProperty("type", i ? "ir" : "nam", nullptr);
    block.setProperty("toneId", i + 1, nullptr);
    block.setProperty("activeModelId", i + 1, nullptr);
    block.setProperty("slimSize", 1.0, nullptr);
    block.setProperty("toneJson", i ? R"({"id":2,"title":"Cab","gear":"cab","format":"ir","models":[{"id":2,"name":"Cab"}]})"
                                    : R"({"id":1,"title":"Amp","format":"nam","models":[{"id":1,"name":"Amp"}]})", nullptr);
    model.setProperty("modelId", i + 1, nullptr);
    model.setProperty("data", juce::var(bytes), nullptr);
    cache.appendChild(model, nullptr);
    block.appendChild(cache, nullptr);
    lane.appendChild(block, nullptr);
  }
  snapshot.appendChild(lane, nullptr);
  preset.appendChild(snapshot, nullptr);
  Audio riff(1, 5 * rate + 37);
  constexpr double notes[] = {82.41, 82.41, 110.0, 123.47, 98.0, 123.47, 146.83, 110.0};
  for (int i = 0; i < riff.getNumSamples(); ++i) {
    const double t = (i % (rate / 4)) / double(rate);
    const double phase = juce::MathConstants<double>::twoPi * notes[(i / (rate / 4)) % 8] * t;
    const double note = std::sin(phase) + 0.35 * std::sin(2 * phase) + 0.1 * std::sin(5 * phase);
    riff.setSample(0, i, float(0.18 * note * std::exp(-14 * t) * std::min(1.0, t * 1000)));
  }
  claim(out);
  check(t3k::presetfile::write(out.getChildFile("Amp and cab.t3kpreset"), preset), "Fixture write failed.");
  writeWav(out.getChildFile("riff.wav"), riff);
}

void selfTest(const File& fixtures) {
  Workspace test;
#if JUCE_WINDOWS
  // GetTempPath consults TMP first. Redirect this short-lived test process
  // before constructing its first processor, so even a regression can only
  // sweep our private directory. Use a file old enough for the legacy GC.
  check(_wputenv_s(L"TMP", test.dir.getFullPathName().toWideCharPointer()) == 0 &&
            File::getSpecialLocation(File::tempDirectory) == test.dir, "Could not isolate the temp directory.");
  const auto sentinel = test.dir.getChildFile("keep_ir.wav");
  check(sentinel.replaceWithText("preserve") &&
            sentinel.setLastModificationTime(juce::Time::getCurrentTime() - juce::RelativeTime::hours(2)),
        "Sentinel setup failed.");
#endif
  const auto demo = test.dir.getChildFile("Demo");
  example(fixtures, demo);
  const File source = demo.getChildFile("Amp and cab.t3kpreset");
  const auto rig = inspect(source, true);
  auto bank = rig.original.createCopy();
  auto amp = bank.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks").getChild(0);
  amp.setProperty("toneId", 0, nullptr);
  amp.setProperty("toneJson", R"({"id":0,"format":"nam","models":[{"id":1},{"id":3}]})", nullptr);
  auto cache = amp.getChildWithName("ModelCache");
  auto extra = cache.getChild(0).createCopy();
  extra.setProperty("modelId", 3, nullptr);
  cache.addChild(extra, 0, nullptr);
  const auto bankFile = demo.getChildFile("Bank.t3kpreset");
  check(t3k::presetfile::write(bankFile, bank), "Could not write the model bank.");
  const auto local = inspect(bankFile, false);
  auto models = [](const ValueTree& preset) {
    return preset.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks")
        .getChild(0).getChildWithName("ModelCache");
  };
  check(models(local.playback).getNumChildren() == 1 &&
            int(models(local.playback).getChild(0)["modelId"]) == 1 &&
            models(variant(local.original, local, Plan{false})).isEquivalentTo(cache),
        "Playback must keep only the active capture and the variant must preserve the bank.");
  const auto di = readDI(demo.getChildFile("riff.wav"), false);
  const auto plans = choices(savedPlan(rig));
  check(plans.size() == 2 && plans[0].plan == Plan{true} && plans[1].plan == Plan{false}, "Tier discovery failed.");
  check(choices({true, true}).size() == 4 && choices({false, false}).size() == 4, "Combined plans missing.");
  const auto full = render(rig, plans[0].plan, di, 128, false);
  const auto lite = render(rig, plans[1].plan, di, 128, false);
  check(full.timing.count == (di.getNumSamples() + 127) / 128, "Final block lost.");
  check(difference(full.audio, lite.audio).relative > 0.001, "Tier toggle had no effect.");
  const auto printed = test.dir.getChildFile("Print");
  print(rig, di, 128, printed);
  const auto wet = readDI(printed.getChildFile("teacher.wav"), true);
  const auto dry = readDI(printed.getChildFile("dry.wav"), true);
  check(wet.getNumSamples() == di.getNumSamples() && dry.getNumSamples() == di.getNumSamples(),
        "Teacher length changed.");
  for (int i = 0; i < di.getNumSamples(); ++i)
    if (dry.getSample(0, i) != di.getSample(0, i) || wet.getSample(0, i) != full.audio.getSample(0, i))
      throw std::runtime_error("Teacher samples differ from the processor.");
  saveCopy(rig, plans[1].plan, test.dir);
  const auto copy = inspect(test.dir.getChildFile("Variant/Performance.t3kpreset"), false);
  check(copy.original["id"] != rig.original["id"] && savedPlan(copy) == plans[1].plan, "Variant identity failed.");
  const auto replay = render(copy, savedPlan(copy), di, 128, false);
  check(difference(lite.audio, replay.audio).relative < 1e-6, "Saved variant differs from the audition.");
  check(rig.original.isEquivalentTo(t3k::presetfile::read(source)), "Original changed.");
  auto refused = [](auto action) {
    try { action(); } catch (const std::runtime_error&) { return true; }
    return false;
  };
  checkDuration(4 * rate, true);
  checkDuration(120 * rate, true);
  checkDuration(2 * rate, false);
  checkDuration(15 * rate, false);
  check(refused([&] { checkDuration(4 * rate - 1, true); }) &&
            refused([&] { checkDuration(120 * rate + 1, true); }) &&
            refused([&] { checkDuration(15 * rate + 1, false); }), "DI length limits changed.");
  {
    const auto* start = static_cast<const uint8_t*>(rig.seed.getData());
    const auto pair = Json::parse(start, start + rig.seed.getSize());
    auto encoded = [](const Json& model) {
      const auto bytes = model.dump();
      return juce::MemoryBlock(bytes.data(), bytes.size());
    };
    auto single = [&](int tier) { return encoded(pair.at("config").at("submodels").at(tier).at("model")); };
    auto checkSkipped = [&](auto change) {
      auto candidate = pair;
      change(candidate);
      const auto capture = inspectCapture(encoded(candidate));
      check(capture.pair && !capture.canSeed, "An incompatible pair was selected for training.");
    };
    checkSkipped([](Json& m) { m["version"] = "0.6.0"; });
    checkSkipped([](Json& m) { m.erase("sample_rate"); });
    checkSkipped([](Json& m) { m["config"]["submodels"][1]["model"]["version"] = "0.6.0"; });
    checkSkipped([](Json& m) { m["config"]["submodels"][0]["model"].erase("sample_rate"); });
    checkSkipped([](Json& m) { m["config"]["submodels"][0]["model"]["weights"].back() = 0.0; });
    checkSkipped([](Json& m) { m["config"]["submodels"][1]["model"]["weights"].back() = -1e-13; });
    checkSkipped([](Json& m) { m["config"]["submodels"][1]["model"]["weights"][0] = 3.401e38; });
    checkSkipped([](Json& m) {
      auto& model = m["config"]["submodels"][0]["model"];
      model["config"]["layers"][0]["activation"][0]["negative_slope"] = 0.01000005;
    });
    auto boundary = pair.at("config").at("submodels").at(0).at("model");
    boundary["weights"].back() = -1e-12;
    check(inspectCapture(encoded(boundary)).canSeed, "Exact output scale boundary refused.");
    boundary["version"] = "0.6.0";
    check(!inspectCapture(encoded(boundary)).canSeed, "Legacy Lite model selected for training.");
    auto mixed = rig.original.createCopy();
    auto lane = mixed.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks");
    auto first = lane.getChild(0);
    auto second = first.createCopy();
    second.setProperty("id", "second", nullptr);
    first.getChildWithName("ModelCache").getChild(0).setProperty("data", juce::var(single(1)), nullptr);
    const auto file = demo.getChildFile("Mixed.t3kpreset");
    auto writeMixed = [&] { check(t3k::presetfile::write(file, mixed), "Cannot write mixed preset."); };
    writeMixed();
    check(refused([&] { inspect(file, true); }), "A Full-only rig cannot seed Lite training.");
    lane.addChild(second, 1, nullptr);
    writeMixed();
    auto withPair = inspect(file, true);
    check(withPair.seed == rig.seed && withPair.active == 3 && savedPlan(withPair) == Plan{true},
          "Keep the Full-only stage and seed from the next Lite + Full capture.");
    first.getChildWithName("ModelCache").getChild(0).setProperty("data", juce::var(encoded(boundary)), nullptr);
    writeMixed();
    check(inspect(file, true).seed == rig.seed, "An older Lite model hid a compatible pair.");
    const auto liteOnly = single(0);
    second.getChildWithName("ModelCache").getChild(0).setProperty("data", juce::var(liteOnly), nullptr);
    auto third = first.createCopy();
    third.setProperty("id", "third", nullptr);
    third.getChildWithName("ModelCache").getChild(0).setProperty("data", juce::var(rig.seed), nullptr);
    lane.addChild(third, 2, nullptr);
    writeMixed();
    check(inspect(file, true).seed == liteOnly, "The first eligible Lite seed must win.");
  }
  check(refused([&] { saveCopy(rig, plans[1].plan, test.dir); }), "Overwrote a variant.");
  check(refused([&] { claim(demo); }), "Reused an existing folder.");
  auto gated = rig;
  gated.playback = rig.playback.createCopy();
  gated.playback.getChildWithName("Params").getChild(0).setProperty("value", 1.0, nullptr);
  check(refused([&] { render(gated, plans[0].plan, di, 128, true); }), "Gate accepted.");
  Audio silence(1, 2 * rate);
  silence.clear();
  writeWav(test.dir.getChildFile("silence.wav"), silence);
  check(refused([&] { readDI(test.dir.getChildFile("silence.wav"), false); }), "Silence accepted.");
  auto invalid = rig.original.createCopy();
  auto block = invalid.getChildWithName("ChainSnapshot").getChildWithName("ChainBlocks").getChild(0);
  block.setProperty("enabled", false, nullptr);
  const auto bad = demo.getChildFile("Bad.t3kpreset");
  auto rejected = [&] {
    check(t3k::presetfile::write(bad, invalid), "Invalid fixture write failed.");
    return refused([&] { inspect(bad, true); });
  };
  check(rejected(), "Bypass accepted.");
  block.setProperty("enabled", true, nullptr);
  invalid.getChildWithName("ChainSnapshot").setProperty("stereoEnabled", true, nullptr);
  check(rejected(), "Stereo teacher accepted.");
  invalid.getChildWithName("ChainSnapshot").setProperty("stereoEnabled", false, nullptr);
  block.setProperty("effectType", "delay", nullptr);
  check(rejected(), "Unknown effect accepted.");
  block.removeProperty("effectType", nullptr);
  auto irData = block.getParent().getChild(1).getChildWithName("ModelCache").getChild(0);
  auto substituteIR = [&](int frames, bool echo) {
    Audio ir(1, frames);
    ir.clear();
    ir.setSample(0, 0, 0.9f);
    if (echo)
      ir.setSample(0, 4096, 0.25f);
    auto file = test.dir.getChildFile(echo ? "echo.wav" : "long.wav");
    writeWav(file, ir);
    juce::MemoryBlock data;
    check(file.loadFileAsData(data), "Could not read the test impulse.");
    irData.setProperty("data", juce::var(data), nullptr);
  };
  substituteIR(rate + 1, false);
  check(rejected(), "Cab tag hid an IR longer than one second.");
  substituteIR(rate / 2, true);
  check(rejected(), "Cab tag hid a late echo.");
  block.removeChild(block.getChildWithName("ModelCache"), nullptr);
  check(rejected(), "Missing capture accepted.");
  auto candidates = choices({true, true});
  for (size_t i = 0; i < candidates.size(); ++i) {
    candidates[i].sound.relative = double(i);
    candidates[i].runs.assign(rounds, Timing{200 - 10.0 * i, 300 - 10.0 * i, 500, 0, 100});
  }
  const auto comfortable = choose(candidates, 600);
  check(comfortable.reason == "Keep the original. It already fits." && comfortable.index == 1,
        "Keep a comfortable rig and offer the smallest change for listening.");
  candidates[0].runs[0].over = 1;
  check(choose(candidates, 600).reason.startsWith("Lite"), "A missed deadline should allow a reduction.");
  candidates[1].runs[0].over = 1;
  check(choose(candidates, 600).index == 2, "A deadline miss should disqualify a choice.");
  check(choose(candidates, 100).reason.startsWith("Keep"), "No headroom should preserve the original.");
  auto upgrades = choices({false});
  for (auto& trial : upgrades)
    trial.runs.assign(rounds, Timing{100, 200, 300, 0, 100});
  check(choose(upgrades, 600).reason.startsWith("Full"), "A Lite rig can still audition Full.");
  auto sameLevel = full.audio;
  sameLevel.applyGain(0.1f);
  check(difference(full.audio, sameLevel).relative < 1e-6, "Matching left a pure gain change.");
  Audio a(2, 9600), b(2, 9600);
  for (int c = 0; c < 2; ++c)
    for (int i = 0; i < 9600; ++i) {
      a.setSample(c, i, i < 4800 ? 0.25f : 1.1f);
      b.setSample(c, i, i < 4800 ? 6.0f : (i < 5040 ? 10.0f : 2.0f));
    }
  const auto clips = listeningClips(a, b, {0.0, 4800, 4800});
  check(std::abs(energy(clips.first) / energy(clips.second) - 1.0) < 1.0e-5,
        "Different dynamics left the faded excerpts at unequal RMS.");
  check(std::abs(clips.second.getMagnitude(0, 4800) - 0.85f) < 1.0e-5f, "Linked peak trim failed.");
#if JUCE_WINDOWS
  check(sentinel.loadFileAsString() == "preserve", "The tool swept an unrelated IR.");
#endif
  std::cout << "PASS  A2 + IR render, Lite/Full plans, dry/wet alignment, variant recall and refusal cases.\n";
}
