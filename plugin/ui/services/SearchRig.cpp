#include "SearchRig.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "Services.h"

namespace t3k::ui {
namespace {
bool matchesGear(const Tone& t, bool pedal) {
  return t.isNam() && t.id > 0 && (pedal ? t.gear == "pedal" : t.gear == "amp-cab" || t.gear == "full-rig");
}

// The API ranks individual captures, not pairs. Give a small preference to
// an explicit instrument tag, without promoting distant hits past close ones.
void rank(std::vector<Tone>& list, bool pedal, InstrumentFocus focus) {
  std::erase_if(list, [&](const Tone& t) {
    return !matchesGear(t, pedal) || (t.raw.hasProperty("a2_models_count") && t.a2ModelsCount <= 0);
  });
  if (focus == InstrumentFocus::fullMix) return;
  const auto tag = focus == InstrumentFocus::bass ? "bass" : "guitar";
  for (size_t i = 1; i < list.size(); ++i) {
    const auto tagged = [tag](const Tone& tone) {
      return std::any_of(tone.tags.begin(), tone.tags.end(), [tag](const auto& t) { return t.equalsIgnoreCase(tag); });
    };
    if (tagged(list[i]) && !tagged(list[i - 1])) std::swap(list[i], list[i - 1]);
  }
}

juce::String label(const Tone& tone) {
  auto name = tone.title.replaceCharacters("\r\n\t", "   ").trim();
  if (name.isEmpty()) return "Tone " + juce::String(tone.id);
  return name.length() <= 38 ? name : name.substring(0, 35) + "...";
}
}  // namespace

std::vector<SearchRig::Choice> SearchRig::suggest(std::vector<Tone> pedals, std::vector<Tone> amps,
                                               InstrumentFocus focus) {
  rank(pedals, true, focus);
  rank(amps, false, focus);
  std::vector<Choice> out;
  // Enumerate by sum of ranks. Break ties in favour of keeping the
  // highest-ranked amp and cabinet, the foundation of the sound.
  for (size_t sum = 0; sum < pedals.size() + amps.size() && out.size() < 3; ++sum) {
    for (size_t a = 0; a <= sum && a < amps.size() && out.size() < 3; ++a) {
      if (sum - a >= pedals.size()) continue;
      const auto& pedal = pedals[sum - a];
      const auto& amp = amps[a];
      if (pedal.id == amp.id || std::any_of(out.begin(), out.end(), [&](const Choice& c) {
            return c.pedalId == pedal.id && c.ampId == amp.id;
          })) continue;
      const auto title = out.empty() ? "Top pairing" : amp.id == out.front().ampId ? "Different pedal"
                         : pedal.id == out.front().pedalId ? "Different amp and cab" : "Alternative pairing";
      out.push_back({title, label(pedal) + "  >  " + label(amp), pedal.id, amp.id});
    }
  }
  return out;
}

void SearchRig::cancel() {
  scope_.reset();
  if (std::exchange(loading_, false)) services_.backend.cancelSearchRig();
  choices_.clear();
}

void SearchRig::find(const juce::var& embedding, InstrumentFocus focus, Done done) {
  cancel();
  struct Pending {
    std::vector<Tone> parts[2];
    int remaining = 2;
    bool failed = false;
  };
  auto pending = std::make_shared<Pending>();
  for (int i = 0; i < 2; ++i) {
    ToneQuery query;
    query.gear = i == 0 ? "pedal" : "amp-cab";
    services_.session.similarTones(embedding, query, scope_.wrap([this, pending, i, focus, done](Result<std::vector<Tone>> r) {
      if (r) pending->parts[i] = std::move(*r.value);
      else pending->failed = true;
      if (--pending->remaining != 0) return;
      if (pending->failed) return done("Could not search both groups. Try again.");
      choices_ = suggest(std::move(pending->parts[0]), std::move(pending->parts[1]), focus);
      // The browser's Stop button is behind the dialog. Restore the
      // committed chain before the user reviews and approves a replacement.
      if (!choices_.empty()) services_.audition.stop();
      done(choices_.empty() ? "No pedal and amp pair found. Try Tones." : "");
    }));
  }
}

void SearchRig::apply(int index, Done done) {
  if (index < 0 || static_cast<size_t>(index) >= choices_.size() || loading_)
    return done("Choose a rig first.");
  if (services_.audition.active()) return done("Stop auditioning before applying a rig.");
  scope_.reset();
  const auto choice = choices_[static_cast<size_t>(index)];
  loading_ = true;
  const auto load = services_.backend.approveSearchRig(services_.chain.state().revision);
  struct Pending {
    juce::String json[2];
    int remaining = 2;
  };
  auto pending = std::make_shared<Pending>();
  for (int i = 0; i < 2; ++i) {
    const int id = i == 0 ? choice.pedalId : choice.ampId;
    services_.session.resolveTone(id, scope_.wrap([this, pending, id, i, load, done](Result<Tone> r) {
      if (r && r.value->id == id && matchesGear(*r.value, i == 0) && !r.value->models.empty())
        pending->json[i] = r.value->toJson();
      if (--pending->remaining != 0) return;
      if (pending->json[0].isEmpty() || pending->json[1].isEmpty()) {
        loading_ = false;
        return done("One capture is unavailable. Try another rig.");
      }
      load({pending->json[0], pending->json[1]}, scope_.wrap([this, done](juce::String error) {
        loading_ = false;
        done(std::move(error));
      }));
    }));
  }
}
}  // namespace t3k::ui
