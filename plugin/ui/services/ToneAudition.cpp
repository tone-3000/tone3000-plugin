#include "ToneAudition.h"

#include "core/Help.h"

namespace t3k::ui {

ToneAudition::ToneAudition(ChainStore& chain, ToneSession& session) : chain_(chain), session_(session) {
  chain_.addListener(this);
}

ToneAudition::~ToneAudition() {
  chain_.removeListener(this);
  // The editor is going: nothing is left to keep or stop it.
  if (chain_.state().auditionBlock() != nullptr) chain_.cancelAudition();
}

ToneAudition::Status ToneAudition::status(int toneId) const {
  if (resolving_ == toneId) return Status::loading;
  const auto* block = chain_.state().auditionBlock();
  if (block == nullptr || block->tone.id != toneId) return Status::off;
  return block->modelLoading || !block->loaded ? Status::loading : Status::playing;
}

std::string ToneAudition::blockId(int toneId) const {
  const auto* block = chain_.state().auditionBlock();
  return block != nullptr && block->tone.id == toneId ? block->blockId : std::string();
}

void ToneAudition::start(const Tone& tone, const std::string& targetId) {
  scope_.reset();  // a newer start supersedes a resolve in flight
  resolving_ = tone.id;
  title_ = tone.title;
  error_.clear();
  notify();
  session_.resolveTone(tone.id, scope_.wrap([this, targetId](Result<Tone> resolved) {
    resolving_.reset();
    if (!resolved || resolved->models.empty() || !chain_.beginAudition(resolved->toJson(), targetId)) fail(title_);
    else help::announce("Loading " + title_ + " to audition.");
    notify();
  }));
}

void ToneAudition::stop() {
  if (!active()) return;
  scope_.reset();
  resolving_.reset();
  if (chain_.state().auditionBlock() != nullptr) chain_.cancelAudition();
  help::announce("Audition stopped.");
  notify();
}

bool ToneAudition::keep(int toneId) {
  if (resolving_ || status(toneId) == Status::off) return false;
  return chain_.commitAudition();
}

// The auditioning block's load landed, failed, or the audition ended under
// us (a preset or undo restored the chain).
void ToneAudition::chainChanged(const ChainState& state) {
  const auto* block = state.auditionBlock();
  if (block != nullptr && block->loadFailed) {
    chain_.cancelAudition();  // lands back here with the audition gone
    fail(title_);
    return;
  }
  notify();
}

void ToneAudition::fail(const juce::String& title) {
  error_ = "Couldn\u2019t audition " + title + ". Please try again.";
  help::announce(error_);
  notify();
}

}  // namespace t3k::ui
