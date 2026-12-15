// Auditioning a tone from the browser: its first model plays in the chain,
// where the tone would land if chosen, until the user stops it, starts
// another, or chooses one. Native does the work (Backend::beginAudition:
// the tone is heard but is not part of the chain, so nothing is saved or
// undone into until it is kept); this is the flow around it, and the one
// place the views ask what is auditioning.
//
// The status comes from the chain state (the auditioning block and its
// load), plus the one thing native cannot know yet: a tone still being
// resolved with the catalog.
//
// While a tone is auditioning or on its way, a pinned "Auditioning" toast
// says the chain is not the user's own; it comes down when the audition
// ends (stopped, kept, failed, or restored away).
#pragma once

#include <juce_events/juce_events.h>

#include <optional>
#include <string>

#include "ChainStore.h"
#include "Toast.h"
#include "ToneSession.h"
#include "core/AsyncScope.h"
#include "model/Tone.h"

namespace t3k::ui {

class ToneAudition : private ChainStore::Listener {
public:
  struct Listener {
    virtual ~Listener() = default;
    // A tone started, finished loading, stopped or failed.
    virtual void auditionChanged() = 0;
  };

  enum class Status { off, loading, playing };

  ToneAudition(ChainStore& chain, ToneSession& session, Toast& toast);
  ~ToneAudition() override;

  void addListener(Listener* l) { listeners_.add(l); }
  void removeListener(Listener* l) { listeners_.remove(l); }

  Status status(int toneId) const;
  // The block playing `toneId`, "" while it is not in the chain (off, or
  // still resolving): its meters are the audition's levels.
  std::string blockId(int toneId) const;
  // Whether a tone is auditioning or on its way.
  bool active() const { return resolving_.has_value() || chain_.state().auditionBlock() != nullptr; }
  // Why the last start came to nothing ("" once another starts).
  const juce::String& error() const { return error_; }

  // Hear `tone` at `targetId` (an insert slot or a tone block), in place of
  // whatever is auditioning.
  void start(const Tone& tone, const std::string& targetId);
  // The chain goes back to what it was.
  void stop();
  // `toneId` is the one playing: it stays in the chain as one undo step.
  // False (and nothing changes) when it is not.
  bool keep(int toneId);

private:
  void chainChanged(const ChainState& state) override;
  void fail(const juce::String& title);
  void notify();
  void syncToast();

  ChainStore& chain_;
  ToneSession& session_;
  Toast& toast_;
  bool toastPinned_ = false;      // "Auditioning" went up for this audition
  AsyncScope scope_;            // the resolve in flight
  std::optional<int> resolving_;  // its tone
  juce::String title_;          // the tone last started, for what is said about it
  juce::String error_;
  juce::ListenerList<Listener> listeners_;
};

}  // namespace t3k::ui
