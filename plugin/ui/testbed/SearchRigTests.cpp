#include "services/SearchRig.h"

namespace t3k::ui::testbed {
namespace {
struct SearchRigTests : juce::UnitTest {
  SearchRigTests() : juce::UnitTest("SearchRig", "ui") {}
  void runTest() override {
    auto tone = [](int id, const char* gear) {
      auto t = Tone::parse(juce::JSON::parse(R"({"title":"Test","format":"nam","a2_models_count":1})"));
      t.id = id;
      t.gear = gear;
      return t;
    };
    auto p = tone(1, "pedal"), q = tone(2, "pedal");
    auto a = tone(3, "amp-cab"), b = tone(4, "full-rig");
    beginTest("Rank the amp and cabinet first for tied pairs, then offer a different amp");
    auto r = SearchRig::suggest({p, q}, {a, b}, InstrumentFocus::fullMix);
    expect(r.size() == 3);
    if (r.size() != 3) return;
    expect(r[0].pedalId == 1 && r[0].ampId == 3);
    expect(r[1].pedalId == 2 && r[1].ampId == 3);
    expect(r[2].pedalId == 1 && r[2].ampId == 4);
    beginTest("Reject incomplete, duplicate, non-A2 or mismatched results");
    auto missing = tone(5, "pedal");
    missing.a2ModelsCount = 0;
    expect(SearchRig::suggest({missing}, {a}, InstrumentFocus::bass).empty());
    expect(SearchRig::suggest({a}, {p}, InstrumentFocus::fullMix).empty());
    expect(SearchRig::suggest({p}, {tone(9, "amp")}, InstrumentFocus::guitar).empty());
    expect(SearchRig::suggest({p, p}, {a, a}, InstrumentFocus::fullMix).size() == 1);
    expect(SearchRig::suggest({p}, {tone(1, "amp-cab")}, InstrumentFocus::guitar).empty());
    beginTest("Use explicit tags to break close matches only when focused");
    b.tags = {"Bass"};
    expect(SearchRig::suggest({p}, {a, b}, InstrumentFocus::bass).front().ampId == 4);
    expect(SearchRig::suggest({p}, {a, b}, InstrumentFocus::fullMix).front().ampId == 3);
  }
};
SearchRigTests searchRigTests;
}  // namespace
}  // namespace t3k::ui::testbed
