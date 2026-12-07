#include "ToneLoadFlow.h"

#include <utility>
#include "core/Help.h"

namespace t3k::ui {

ToneLoadFlow::ToneLoadFlow(ChainStore& chain, ConnectionGate& connection, ToneSession& session,
                           ToneAudition& audition)
    : chain_(chain), connection_(connection), session_(session), audition_(audition) {
  session_.onToneSelected = [this](const Tone& tone) { toneSelected(tone); };
}

ToneLoadFlow::~ToneLoadFlow() { session_.onToneSelected = nullptr; }

void ToneLoadFlow::select(ChainSide side, const std::string& targetId) {
  const auto* item = chain_.state().findBlock(targetId);
  if (item != nullptr && item->isTone()) swapBlock(targetId);
  else addModel(side, targetId);
}

// Add: remember the clicked insert slot, then open the browser. The slot's
// lane goes to native state as the fallback for when the slot id goes stale,
// e.g. undone away mid-flow.
void ToneLoadFlow::addModel(ChainSide side, const std::string& insertBlockId) {
  connection_.requireConnection([this, side, insertBlockId] {
    pendingSwapId_.clear();
    pendingInsertId_ = insertBlockId;
    if (chain_.state().severalLanes()) chain_.setActiveSide(side);
    if (onShowBrowser) onShowBrowser(true);
  });
}

// Swap: remember the target block, then run the same browse flow as add. The
// pending swap id is consumed when the picked tone lands.
void ToneLoadFlow::swapBlock(const std::string& blockId) {
  connection_.requireConnection([this, blockId] {
    pendingInsertId_.clear();
    pendingSwapId_ = blockId;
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
    if (chain_.swapTone(swapId, toneJson)) return;
    DBG("Swap target no longer exists; adding tone as a new block");
  }
  if (chain_.loadTone(toneJson, insertId).empty())
    help::announce("Could not add " + tone.title + " to the signal chain.");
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
  if (!audition_.keep(tone.id)) return false;
  pendingSwapId_.clear();
  pendingInsertId_.clear();
  if (onShowBrowser) onShowBrowser(false);
  return true;
}

}  // namespace t3k::ui
