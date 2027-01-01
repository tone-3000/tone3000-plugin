#pragma once

#include "SharedRig.h"
#include "ToneSession.h"
#include "backend/Backend.h"
#include "core/AsyncScope.h"

namespace t3k::ui {

// An offline shelf of recipes. Only the user's file picker supplies an
// external file. Shelf filenames derive from the validated recipe contents.
namespace library {

using Shelf = std::vector<rigs::Recipe>;
juce::Result read(const juce::URL& file, rigs::Recipe& recipe);
juce::Result keep(const juce::File& dir, const rigs::Recipe& recipe);
juce::Result forget(const juce::File& dir, const rigs::Recipe& recipe);
Shelf scan(const juce::File& dir);
juce::Result capture(Backend& backend, const rigs::Credits& credits, rigs::Recipe& recipe);

}  // namespace library

// Catalog access starts only on Download. Missing models never fall back
// to the first model of a tone. An action can be applied only by Load Rig.
class RigResolver {
public:
  RigResolver(ToneSession& session, Backend& backend) : session_(session), backend_(backend) {}
  void start(const rigs::Recipe& recipe, Backend::RigReady ready);
  void cancel();
  const std::vector<Tone>& tones() const { return tones_; }

private:
  void next();
  void fail(const juce::String& reason);

  ToneSession& session_;
  Backend& backend_;
  rigs::Recipe recipe_;
  std::vector<Tone> tones_;
  Backend::RigReady ready_;
  std::shared_ptr<rigs::Request> request_;
  AsyncScope scope_;
};

}  // namespace t3k::ui
