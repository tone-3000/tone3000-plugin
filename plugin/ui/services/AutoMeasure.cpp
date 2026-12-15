#include "AutoMeasure.h"

#include <cmath>

namespace t3k::ui {

namespace {
constexpr int kPollMs = 200;
const juce::String kSeparator = juce::String::fromUTF8(" \xc2\xb7 ");  // " · "

bool isMatch(AutoMeasure::Kind kind) {
  return kind == AutoMeasure::Kind::matchReference || kind == AutoMeasure::Kind::matchLevel;
}

// "+3.2" / "-3.2": a trim's sign is the whole message.
juce::String signedDb(double db) { return (db < 0 ? "-" : "+") + juce::String(std::abs(db), 1); }
}  // namespace

AutoMeasure::AutoMeasure(Backend& backend, Toast& toast, Kind kind)
    : backend_(backend), toast_(toast), kind_(kind) {}

AutoMeasure::~AutoMeasure() {
  stopTimer();
  if (listening_ && isMatch(kind_)) cancel();
}

juce::String AutoMeasure::doneMessage(Kind kind, const AutoMeasureResult& result) {
  if (kind == Kind::balance) {
    // matchedDb is the measured L/R energy diff (positive = left louder), so
    // the correction lifts the quieter side by that amount relative.
    const double db = result.matchedDb.value_or(0.0);
    if (std::abs(db) < 0.05) return "Balanced";
    return "Balanced" + kSeparator + (db > 0 ? "R" : "L") + " +" + juce::String(std::abs(db), 1) + " dB";
  }
  // The loudness match's two. `clips`: the loudest playing heard is over the
  // ceiling even so (a reference taken too hot; a tone the whole trim range
  // could not pull under), which the player should hear about, not find.
  const juce::String clipping = result.clips ? kSeparator + "clipping" : juce::String();
  if (kind == Kind::matchReference)
    return "Reference set" + kSeparator + juce::String(result.loudness.value_or(0.0), 1) + " LUFS" + clipping;
  if (kind == Kind::matchLevel) {
    // shortDb: how far the trim had to stop from the reference, to keep the
    // loudest playing under the ceiling (or at the end of its own range).
    const double shortDb = result.shortDb.value_or(0.0);
    const auto trim = signedDb(result.trimDb.value_or(0.0)) + " dB";
    if (std::abs(shortDb) < 0.05) return "Matched" + kSeparator + trim + clipping;
    return "Limited" + kSeparator + trim + kSeparator + juce::String(std::abs(shortDb), 1) + " dB " +
           (shortDb > 0 ? "under" : "over") + " reference" + clipping;
  }
  // matchedMs is the measured inter-chain lag (positive = the right chain
  // gets delayed); below the native "already aligned" floor no delay
  // correction was applied. Two decimals: the probe measures to sub-sample
  // precision. polarityFlipped reports a chain Ø toggled alongside.
  const double ms = result.matchedMs.value_or(0.0);
  const bool flipped = result.polarityFlipped;
  juce::String line = "Aligned";
  if (std::abs(ms) >= 0.05)
    line += kSeparator + (ms > 0 ? "R" : "L") + " +" + juce::String(std::abs(ms), 2) + " ms";
  if (flipped) line += kSeparator + juce::String::fromUTF8("\xc3\x98 flipped");
  return line;
}

bool AutoMeasure::start() {
  switch (kind_) {
    case Kind::balance: backend_.startAutoBalance(); return true;
    case Kind::align: backend_.startAutoOffset(); return true;
    case Kind::matchReference: return backend_.startMatchMeasure(true);
    case Kind::matchLevel: break;
  }
  return backend_.startMatchMeasure(false);
}

void AutoMeasure::cancel() {
  switch (kind_) {
    case Kind::balance: backend_.cancelAutoBalance(); return;
    case Kind::align: backend_.cancelAutoOffset(); return;
    case Kind::matchReference:
    case Kind::matchLevel: break;
  }
  backend_.cancelMatchMeasure();
}

juce::var AutoMeasure::poll() {
  switch (kind_) {
    case Kind::balance: return backend_.pollAutoBalance();
    case Kind::align: return backend_.pollAutoOffset();
    case Kind::matchReference:
    case Kind::matchLevel: break;
  }
  return backend_.pollMatchMeasure();
}

void AutoMeasure::setListening(bool listening) {
  if (listening_ == listening) return;
  listening_ = listening;
  if (listening)
    startTimer(kPollMs);
  else
    stopTimer();
  listeners.call([](Listener& l) { l.autoMeasureChanged(); });
}

void AutoMeasure::toggle() {
  if (listening_) {
    cancel();
    setListening(false);
    toast_.clear();
    return;
  }
  // The other half of a shared engine stands down before this one arms.
  if (excluded_ != nullptr && excluded_->listening_) excluded_->toggle();
  if (!start()) {
    // Only the loudness match refuses: a tone still loading or a switch
    // under way is not the rig the player means to measure.
    toast_.show("Not ready to listen yet");
    return;
  }
  setListening(true);
  toast_.pin(kind_ == Kind::align ? "Measuring" : "Listening");
}

void AutoMeasure::timerCallback() {
  const auto raw = poll();
  if (raw.isVoid()) return;
  const auto res = AutoMeasureResult::parse(raw);
  if (res.state == AutoMeasureResult::State::listening) return;
  setListening(false);
  if (res.state == AutoMeasureResult::State::done)
    toast_.show(doneMessage(kind_, res));
  else if (res.state == AutoMeasureResult::State::timeout && isMatch(kind_))
    toast_.show("No playing heard");
  else if (res.state == AutoMeasureResult::State::changed)
    toast_.show("Changed while listening");
  else
    toast_.clear();
}

}  // namespace t3k::ui
