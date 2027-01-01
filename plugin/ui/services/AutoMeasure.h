// Drives a one-shot native measurement (port of useAutoMeasure.ts): auto
// balance listens to the player for ~2 s and matches the two chains' levels;
// auto align runs an internal probe (output muted for under half a second)
// and measures the inter-chain lag; the loudness match's two (see
// Processor.h, startMatchMeasure) listen to ~3 s of playing and either take
// the tone's loudness as the reference or set the trim that levels it to
// the reference. toggle() arms or cancels; while armed we poll until the
// native state machine leaves 'listening' (done, timeout or cancel). The
// toast follows the flow: a pinned "Listening"/"Measuring" while armed, then
// the formatted result on success; cancel and timeout just take it down,
// except for the loudness match, which always says why nothing happened
// (the player is waiting on it with an instrument in hand): it was refused
// (a tone still loading), nothing was played, or the rig changed while it
// listened and the measurement was dropped.
#pragma once

#include <juce_events/juce_events.h>

#include "Toast.h"
#include "backend/Backend.h"
#include "model/ChainState.h"

namespace t3k::ui {

class AutoMeasure : private juce::Timer {
public:
  enum class Kind { balance, align, matchReference, matchLevel };

  struct Listener {
    virtual ~Listener() = default;
    virtual void autoMeasureChanged() = 0;
  };

  AutoMeasure(Backend& backend, Toast& toast, Kind kind);
  ~AutoMeasure() override;

  bool listening() const { return listening_; }
  void toggle();

  // Two measurements that share one native engine (the loudness match's
  // pair): arming this one takes `other` down first.
  void excludes(AutoMeasure& other) { excluded_ = &other; }

  void addListener(Listener* l) { listeners.add(l); }
  void removeListener(Listener* l) { listeners.remove(l); }

  // The result line for a finished measurement.
  static juce::String doneMessage(Kind kind, const AutoMeasureResult& result);

private:
  // Arm the native measurement; false when it refused.
  bool start();
  void cancel();
  juce::var poll();
  void timerCallback() override;
  void setListening(bool listening);

  Backend& backend_;
  Toast& toast_;
  Kind kind_;
  bool listening_ = false;
  AutoMeasure* excluded_ = nullptr;
  juce::ListenerList<Listener> listeners;
};

}  // namespace t3k::ui
