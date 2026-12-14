#include "ToneAudition.h"

#include "core/Help.h"

namespace t3k::ui {

namespace {
const juce::String kToastMessage = "Auditioning";
}  // namespace

ToneAudition::ToneAudition(ChainStore& chain, ToneSession& session, Toast& toast)
    : chain_(chain), session_(session), toast_(toast) {
  chain_.addListener(this);
}

ToneAudition::~ToneAudition() {
  chain_.removeListener(this);
  // The editor is going: nothing is left to keep or stop it.
  if (chain_.state().auditionBlock() != nullptr) chain_.cancelAudition();
  if (toastPinned_ && toast_.message() == kToastMessage) toast_.clear();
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

void ToneAudition::notify() {
  syncToast();
  listeners_.call([](Listener& l) { l.auditionChanged(); });
}

// Pinned once as the audition starts (not on every load step, which would
// re-announce it), and taken down only if it is still the toast showing:
// another message that replaced it (an auto-measure, "Preset Saved") stays.
void ToneAudition::syncToast() {
  if (active() == toastPinned_) return;
  toastPinned_ = active();
  if (toastPinned_) toast_.pin(kToastMessage);
  else if (toast_.message() == kToastMessage) toast_.clear();
}

void ToneAudition::fail(const juce::String& title) {
  error_ = juce::String::fromUTF8("Couldn\xe2\x80\x99t audition ") + title + ". Please try again.";
  help::announce(error_);
  notify();
}

}  // namespace t3k::ui
