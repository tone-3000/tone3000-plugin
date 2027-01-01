#include "ToneLoadFlow.h"

#include <algorithm>
#include <utility>
#include "core/Help.h"
#include "core/Labels.h"

namespace t3k::ui {

namespace {

// The gear chip a tone's gear falls under; "" when the filter row offers
// none for it (a local file, an IR's "ir").
juce::String gearFilterFor(const juce::String& gear) {
  const auto id = gear == "full-rig" ? juce::String("amp-cab") : gear;  // the deprecated name
  const auto& filters = labels::gearFilters();
  const bool offered = std::any_of(filters.begin(), filters.end(), [&](const auto& f) { return id == f.id; });
  return offered ? id : juce::String();
}

// Where a swap of `block` opens the browser; nullopt leaves it as it is.
std::optional<BrowserView> swapView(const BrowserState& browser, const ChainItem& block) {
  if (const auto* origin = browser.originOf(block.blockId, block.tone.id)) return *origin;
  const auto gear = gearFilterFor(block.tone.gear);
  if (gear.isEmpty()) return std::nullopt;
  BrowserView view;
  view.query.gear = gear;
  return view;
}

}  // namespace

ToneLoadFlow::ToneLoadFlow(ChainStore& chain, ConnectionGate& connection, ToneSession& session,
                           ToneAudition& audition, BrowserState& browser)
    : chain_(chain), connection_(connection), session_(session), audition_(audition), browser_(browser) {
  session_.onToneSelected = [this](const Tone& tone) { toneSelected(tone); };
}

ToneLoadFlow::~ToneLoadFlow() { session_.onToneSelected = nullptr; }

void ToneLoadFlow::select(ChainSide side, const std::string& targetId, bool offerPlugins) {
  const auto* item = chain_.state().findBlock(targetId);
  if (item != nullptr && item->isPlugin()) return;
  if (item != nullptr && item->isTone()) swapBlock(targetId);
  else addModel(side, targetId, offerPlugins);
}

// Add: remember the clicked insert slot, then open the browser. The slot's
// lane goes to native state as the fallback for when the slot id goes stale,
// e.g. undone away mid-flow.
void ToneLoadFlow::addModel(ChainSide side, const std::string& insertBlockId, bool offerPlugins) {
  auto open = [this, side, insertBlockId] {
    pendingSwapId_.clear();
    pendingInsertId_ = insertBlockId;
    if (chain_.state().severalLanes()) chain_.setActiveSide(side);
    if (onShowBrowser) onShowBrowser(true);
  };
  if (offerPlugins && !insertBlockId.empty() && !session_.online()) open();
  else connection_.requireConnection(std::move(open));
}

std::string ToneLoadFlow::pickPlugin(const juce::File& file, juce::String& error) {
  if (!hasInsertTarget()) return {};
  const juce::WeakReference<ToneLoadFlow> alive(this);
  audition_.stop();
  if (alive == nullptr) return {};
  const auto slot = pendingInsertId_;
  auto id = chain_.addPlugin(file, slot, error);
  if (alive == nullptr) return {};
  if (!id.empty()) {
    pendingInsertId_.clear();
    if (onShowBrowser) onShowBrowser(false);
  }
  return id;
}

// Swap: remember the target block, stand the browser where its tone came
// from, then run the same browse flow as add. The pending swap id is
// consumed when the picked tone lands.
void ToneLoadFlow::swapBlock(const std::string& blockId) {
  connection_.requireConnection([this, blockId] {
    pendingInsertId_.clear();
    pendingSwapId_ = blockId;
    if (const auto* block = chain_.state().findBlock(blockId))
      if (const auto view = swapView(browser_, *block)) browser_.show(*view);
    if (onShowBrowser) onShowBrowser(true);
  });
}

// If a swap was pending, replace that block in place; otherwise add the tone
// at the remembered insert slot.
void ToneLoadFlow::toneSelected(const Tone& tone) {
  if (tone.models.empty()) {
    help::announce("Could not load " + tone.title + ": no compatible models.");
    DBG("Tone has no models");
    return;
  }
  // Another tone was auditioning: the chain goes back first, so the pick
  // lands on the target as it was.
  audition_.stop();
  // Consume the pending targets up front so they can never leak into a
  // later selection. (Each flow clears the other's before starting.)
  const auto swapId = std::exchange(pendingSwapId_, {});
  const auto insertId = std::exchange(pendingInsertId_, {});
  const auto toneJson = tone.toJson();
  if (onShowBrowser) onShowBrowser(false);

  if (!swapId.empty()) {
    if (chain_.swapTone(swapId, toneJson)) {
      browser_.rememberOrigin(swapId, tone.id);
      return;
    }
    DBG("Swap target no longer exists; adding tone as a new block");
  }
  const auto blockId = chain_.loadTone(toneJson, insertId);
  if (blockId.empty()) help::announce("Could not add " + tone.title + " to the signal chain.");
  else browser_.rememberOrigin(blockId, tone.id);
}

void ToneLoadFlow::clearPendingTargets() {
  audition_.stop();
  pendingSwapId_.clear();
  pendingInsertId_.clear();
}

void ToneLoadFlow::toggleAudition(const Tone& tone) {
  if (audition_.status(tone.id) != ToneAudition::Status::off) audition_.stop();
  else audition_.start(tone, pendingSwapId_.empty() ? pendingInsertId_ : pendingSwapId_);
}

bool ToneLoadFlow::pickAuditioned(const Tone& tone) {
  const auto blockId = audition_.blockId(tone.id);  // kept under the same id
  if (!audition_.keep(tone.id)) return false;
  browser_.rememberOrigin(blockId, tone.id);
  pendingSwapId_.clear();
  pendingInsertId_.clear();
  if (onShowBrowser) onShowBrowser(false);
  return true;
}

}  // namespace t3k::ui
