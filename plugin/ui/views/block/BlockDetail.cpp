#include "BlockDetail.h"

#include <algorithm>

#include "core/Help.h"

namespace t3k::ui {

namespace {
// A tone block, and whether an enabled, loaded NAM follows it: later in its
// lane, or in a lane its signal runs on into (the processor's namFollows).
// With calibration on, such a block hands off at calibrated output level
// instead of normalizing.
struct Found {
  const ChainItem* item = nullptr;
  bool namDownstream = false;
};

Found find(const ChainState& state, const std::string& blockId) {
  const auto side = state.sideOf(blockId);
  if (!side) return {};
  const auto isLiveNam = [](const ChainItem& b) {
    return b.isTone() && b.tone.isNam() && b.loaded && b.params.enabled;
  };
  const auto& lane = state.lane(*side);
  const auto at = std::find_if(lane.begin(), lane.end(), [&](const ChainItem& b) { return b.blockId == blockId; });
  if (at->isInsert) return {};
  Found found{&*at, std::any_of(at + 1, lane.end(), isLiveNam)};
  // ChainSide is in signal order: every later lane is downstream, except
  // one chain of the other.
  for (const auto next : kChainSides) {
    if (next <= *side || (isChain(*side) && isChain(next))) continue;
    const auto& after = state.lane(next);
    found.namDownstream = found.namDownstream || std::any_of(after.begin(), after.end(), isLiveNam);
  }
  return found;
}
}  // namespace

BlockDetail::BlockDetail(Services& services, const std::string& blockId)
    : services_(services),
      blockId_(blockId),
      scroller_(std::make_unique<DragScroller>(DragScroller::Axis::vertical)),
      back_(std::make_unique<BackLink>("BLOCK", help::Key::backToChain)) {
  a11y::makeGroup(*this, "Tone editor");
  back_->onClick = [this] {
    if (onBack) onBack();
  };
  column_.addAndMakeVisible(*back_);
  scroller_->setViewedComponent(&column_, false);
  scroller_->setFocusMargin(kBackGap);  // a focused control clears the row above and below it
  addAndMakeVisible(*scroller_);
  services_.chain.addListener(this);
  sync();
}

BlockDetail::~BlockDetail() { services_.chain.removeListener(this); }

void BlockDetail::chainChanged(const ChainState&) { sync(); }

void BlockDetail::componentMovedOrResized(juce::Component&, bool, bool wasResized) {
  if (wasResized) layout();
}

void BlockDetail::sync() {
  const auto found = find(services_.chain.state(), blockId_);
  if (found.item == nullptr) {
    // Drop a block that vanished: left alone it could reopen a dead view.
    if (onBack) onBack();
    return;
  }
  // Undo or a session restore can reuse a slot id with a different set of
  // controls. Keep the current card (and keyboard focus) on ordinary edits.
  if (!card_ || card_->isPlugin() != found.item->isPlugin()) {
    infoOpen_ = false;
    setTitle(found.item->isPlugin() ? found.item->tone.title + " editor" : "Tone editor");
    card_ = std::make_unique<BlockCard>(services_, *found.item, found.namDownstream);
    card_->onSwap = [this] {
      if (onSwap) onSwap(blockId_);
    };
    card_->onInfoVisible = [this](bool open) {
      infoOpen_ = open;
      layout();
    };
    card_->addComponentListener(this);
    column_.addAndMakeVisible(*card_);
  } else {
    card_->setBlock(*found.item, found.namDownstream);
  }
  layout();
}

void BlockDetail::resized() { layout(); }

void BlockDetail::layout() {
  if (!card_) return;
  scroller_->setBounds(getLocalBounds());
  const int x = (getWidth() - BlockCard::kWidth) / 2;
  // The back link keeps its place under the header; the card fills the
  // design column exactly, so a stretched column (PluginRoot::setStretch)
  // centres it in the room below the link. Info view, or a card grown for
  // a plug-in's editor: the pads live in the scroll content; otherwise the
  // column is pinned under the shared pad and never scrolls.
  back_->setTopLeftPosition(x, kPadY);
  const int cardTop = back_->getBottom() + kBackGap;
  const int room = getHeight() - cardTop - kPadY - card_->getHeight();
  card_->setTopLeftPosition(x, cardTop + std::max(0, room) / 2);
  const bool scrolls = infoOpen_ || card_->getHeight() > BlockCard::kHeight;
  column_.setSize(getWidth(), scrolls ? std::max(card_->getBottom() + kPadY, getHeight()) : getHeight());
  if (!scrolls) scroller_->setViewPosition(0, 0);
}

}  // namespace t3k::ui
