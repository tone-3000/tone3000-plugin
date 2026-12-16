#include "ChainView.h"

#include <algorithm>
#include <cmath>

#include "GalleryGeometry.h"
#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/Popover.h"

namespace t3k::ui {

namespace {
constexpr int kTitleSize = 16;

template <typename T>
void arrayMove(std::vector<T>& v, int from, int to) {
  if (from == to || from < 0 || to < 0 || from >= static_cast<int>(v.size()) ||
      to >= static_cast<int>(v.size()))
    return;
  T item = std::move(v[static_cast<size_t>(from)]);
  v.erase(v.begin() + from);
  v.insert(v.begin() + to, std::move(item));
}

std::vector<std::string> idsOf(const std::vector<ChainItem>& items) {
  std::vector<std::string> ids;
  ids.reserve(items.size());
  for (const auto& item : items) ids.push_back(item.blockId);
  return ids;
}
}  // namespace

// The tile travelling with the pointer: a snapshot of the tile at the drag
// ghost opacity, on the overlay layer so it rides above both lanes.
class ChainView::Ghost : public juce::Component {
public:
  explicit Ghost(juce::Image image) : image_(std::move(image)) {
    setInterceptsMouseClicks(false, false);
    setAlpha(gallery::kDragGhostOpacity);
    setSize(image_.getWidth(), image_.getHeight());
  }
  void paint(juce::Graphics& g) override { g.drawImageAt(image_, 0, 0); }

private:
  juce::Image image_;
};

// The lanes column inside the scroller: the lanes, and the rails that meet
// at the branch and merge points, drawn with the same lines as the lane
// rails. On a single row (mono) the rows coincide and a point is a straight
// rail. On a frequency split the branch point names the band each row's
// rail carries off it: LO into the Left chain, HI into the Right.
class ChainView::Column : public juce::Component {
public:
  std::array<const Junction*, 2> points{};
  float topRow = 0, bottomRow = 0;  // the rows' centre y
  bool bands = false;

  void paint(juce::Graphics& g) override {
    const float w = gallery::kLineWidth;
    const auto rail = [&](int a, int b, float y) {
      g.fillRect(juce::Rectangle<float>(static_cast<float>(std::min(a, b)), y - w / 2,
                                        static_cast<float>(std::abs(b - a)), w));
    };
    g.setColour(theme::kWhite);
    for (const auto* point : points) {
      if (point == nullptr || !point->x) continue;
      const int x = *point->x;
      rail(point->sharedEdge, x, (topRow + bottomRow) / 2);
      if (topRow == bottomRow) {
        rail(x, point->leftEdge, topRow);
        continue;
      }
      // Same bend at both ends, mirrored at the merge. Leave the tile
      // and shared rail endpoints exactly where the lane draws them.
      const float dx = point->leftEdge > x ? kBend : -kBend;
      juce::Path path;
      path.startNewSubPath(static_cast<float>(point->leftEdge), topRow);
      path.lineTo(x + dx, topRow);
      path.quadraticTo(x, topRow, x, topRow + kBend);
      path.lineTo(x, bottomRow - kBend);
      path.quadraticTo(x, bottomRow, x + dx, bottomRow);
      path.lineTo(static_cast<float>(point->rightEdge), bottomRow);
      g.strokePath(path, juce::PathStrokeType(w));
    }
    const auto* branch = points[0];
    if (bands && branch != nullptr && branch->x) {
      const auto font = Fonts::mono(11);
      const int x = *branch->x;
      const int width = branch->leftEdge - x;
      const int gap = 4, height = 14;
      paint::text(g, "LO", {x, juce::roundToInt(topRow) - gap - height, width, height},
                  font, theme::kGray, juce::Justification::centred);
      paint::text(g, "HI", {x, juce::roundToInt(bottomRow) + gap, width, height},
                  font, theme::kGray, juce::Justification::centred);
    }
  }

private:
  static constexpr float kBend = gallery::kTileCorner;
};

ChainView::ChainView(Services& services)
    : services_(services),
      rail_(services),
      scroller_(std::make_unique<DragScroller>(DragScroller::Axis::horizontal)),
      column_(std::make_unique<Column>()) {
  addChildComponent(rail_);

  scroller_->setViewedComponent(column_.get(), false);
  scroller_->setFocusMargin(gallery::kEdgeFadeWidth);  // a focused tile clears the edge fade
  scroller_->onScroll = [this] { saveScroll(); };
  addAndMakeVisible(*scroller_);

  for (const auto side : kChainSides) {
    auto& l = *(laneViews_[static_cast<size_t>(side)] = std::make_unique<GalleryLane>(services_, side));
    column_->addChildComponent(l);
    l.onOpen = [this](const std::string& id) { if (onOpenBlock) onOpenBlock(id); };
    l.onSwap = [this, side](const std::string& id) { if (onSelectTone) onSelectTone(side, id); };
    l.onAdd = [this, side](const std::string& id) { if (onSelectTone) onSelectTone(side, id); };
    l.onPaste = [this, side](int index) { services_.chain.pasteBlock(side, index); };
    l.onSetBranch = [this, side](const std::string& after) {
      const bool keyboard = routingFocused();
      if (services_.chain.setBranch(side, after) && keyboard) focusRouting(branchPoint_, {});
    };
    l.onSetMerge = [this, side](const std::string& after) {
      const bool keyboard = routingFocused();
      if (services_.chain.setMerge(side, after) && keyboard) focusRouting(mergePoint_, {});
    };
  }
  // A removed routing leaves the focus on the dot of the gap it was at: the
  // one after the block that was last ahead of the point.
  branchPoint_.dot = GalleryLane::makeJunction(services_, help::Key::branchJunction, "Remove branch",
                                              [this] { removeBranch(); });
  mergePoint_.dot = GalleryLane::makeJunction(services_, help::Key::mergeJunction, "Remove merge", [this] {
    const bool keyboard = routingFocused();
    const std::vector<std::string> ahead{native_.lastTone(ChainSide::left), native_.lastTone(ChainSide::right)};
    if (services_.chain.clearMerge() && keyboard) focusRouting(mergePoint_, ahead);
  });
  column_->addChildComponent(*branchPoint_.dot);
  column_->addChildComponent(*mergePoint_.dot);
  column_->points = {&branchPoint_, &mergePoint_};
  branchButton_ = std::make_unique<BranchButton>(services_);
  splitPanel_ = std::make_unique<SplitPanel>(services_);
  branchButton_->onClick = [this] { toggleBranchMenu(); };
  splitPanel_->onDismiss = [this] { updateBranchControl(); };
  column_->addChildComponent(*branchButton_);
  // Tab walks the column in signal order.
  int order = 0;
  for (juce::Component* c : std::initializer_list<juce::Component*>{
           &lane(ChainSide::head), branchPoint_.dot.get(), branchButton_.get(), &lane(ChainSide::left),
           &lane(ChainSide::right), mergePoint_.dot.get(), &lane(ChainSide::tail)})
    c->setExplicitFocusOrder(++order);

  services_.prefs.addListener(this);
  services_.chain.addListener(this);
  syncFromNative();
}

ChainView::~ChainView() {
  services_.prefs.removeListener(this);
  services_.chain.removeListener(this);
}

int ChainView::tileSize() const { return gallery::tileSize(stereo()); }

// State
void ChainView::chainChanged(const ChainState&) { syncFromNative(); }

// Resync the optimistic lanes only when native reports new state and no
// drag is in flight.
void ChainView::syncFromNative() {
  const auto& state = services_.chain.state();
  for (const auto side : kChainSides) native_.of(side) = state.lane(side);
  if (rail_.isVisible() != stereo()) {
    // The rail takes (or frees) its column, so the scroller has to move too.
    rail_.setVisible(stereo());
    resized();
  }
  // The chains reach the output as one mono signal: a mono rig, a merge an
  // amp follows, or a frequency split's two bands summing back. Any other
  // merge keeps the pans: they place the chains on the bus the shared
  // blocks process.
  const bool bands = state.stereoOutput && state.splitBands();
  const bool mergedMono = state.stereoEnabled && state.stereoOutput && state.merge && state.merge->mono && !bands;
  rail_.setMonoSum(state.stereoEnabled && (!state.stereoOutput || mergedMono || bands),
                   mergedMono ? StereoPanRail::SumReason::merge
                   : bands    ? StereoPanRail::SumReason::bands
                              : StereoPanRail::SumReason::monoRig);
  if (column_->bands != state.splitBands()) {
    column_->bands = state.splitBands();
    column_->repaint();
  }
  if (!dragging_) {
    lanes_ = native_;
    applyLanes();
  }
}

void ChainView::applyLanes() {
  const auto& state = services_.chain.state();
  const int tile = tileSize();
  // Reparenting a tile across lanes clears JUCE focus, including when a
  // keyboard move is committed or cancelled. Restore the same block.
  std::string focusedId;
  if (auto* focused = dynamic_cast<GalleryTile*>(juce::Component::getCurrentlyFocusedComponent()))
    if (isParentOf(focused)) focusedId = focused->blockId();
  // A block that changed lanes keeps its tile. Mid-drag this is what keeps
  // the gesture alive: the tile under the pointer is the component JUCE
  // delivers the drag to, and rebuilding the lane it left would destroy it
  // (the pointer's events would then go nowhere, the ghost stuck where it
  // crossed). Off-drag it just saves rebuilding a tile the resync moved.
  for (const auto to : kChainSides)
    for (const auto from : kChainSides) {
      if (from == to) continue;
      for (const auto& item : lanes_.of(to))
        if (lane(from).tileFor(item.blockId) != nullptr && lane(to).tileFor(item.blockId) == nullptr)
          lane(to).adoptTile(lane(from).releaseTile(item.blockId));
    }
  for (const auto side : kChainSides) {
    lane(side).setItems(lanes_.of(side), tile);
    lane(side).setVisible(live(side));
    lane(side).setCanPaste(state.canPasteBlock);
  }
  applyRouting(!dragging_);
  describeTiles();
  layoutColumn();
  if (!focusedId.empty())
    if (const auto side = lanes_.sideOf(focusedId))
      if (auto* moved = lane(*side).tileFor(focusedId))
        if (moved->isShowing() && !moved->hasKeyboardFocus(false)) moved->grabKeyboardFocus();
}

std::optional<ChainSide> ChainView::laneBefore(ChainSide side, ChainSide home) const {
  if (side == ChainSide::tail) return home;
  if (isChain(side) && live(ChainSide::head)) return ChainSide::head;
  return std::nullopt;
}

std::optional<ChainSide> ChainView::laneAfter(ChainSide side, ChainSide home) const {
  if (side == ChainSide::head) return home;
  if (isChain(side) && live(ChainSide::tail)) return ChainSide::tail;
  return std::nullopt;
}

// Routing is made and removed in stereo mode, and there is one branch and
// one merge: a chain's gaps offer what the rig does not have yet, and a
// routing that is set shows the dot that removes it.
void ChainView::applyRouting(bool interactive) {
  const bool on = stereo() && interactive;
  const bool branched = live(ChainSide::head), merged = live(ChainSide::tail);
  const bool bands = services_.chain.state().splitBands();
  for (const auto side : kChainSides) lane(side).setRouting(stereo(), on && !branched, on && !merged, bands);
  mergePoint_.dot->setVisible(on && merged);
  updateBranchControl();
}

void ChainView::prefChanged(const juce::String& key) {
  if (key == UiPrefs::kBranchTools) updateBranchControl();
}

void ChainView::updateBranchControl() {
  const bool available = stereo() && live(ChainSide::head) && !dragging_;
  const bool bands = services_.chain.state().splitBands();
  const bool tools = available && (bands || services_.prefs.getBool(UiPrefs::kBranchTools, false));
  if (!available) splitPanel_->close();
  if (branchMenu_ && (!tools || bands != branchButton_->crossover())) branchMenu_->close();

  // Only one hit target at the fork. A recalled crossover is always
  // editable. Keep its anchor until the player closes the power panel.
  const bool showPlus = available && (tools || splitPanel_->isOpen());
  const bool handOff = showPlus ? branchPoint_.dot->hasKeyboardFocus(false) : branchButton_->hasKeyboardFocus(false);
  branchButton_->setCrossover(bands);
  branchButton_->setOpen(splitPanel_->isOpen() || (branchMenu_ && branchMenu_->isOpen()));
  branchButton_->setVisible(showPlus);
  branchPoint_.dot->setVisible(available && !showPlus);
  if (handOff && available) focusRouting(branchPoint_, {});
}

void ChainView::toggleBranchMenu() {
  if (splitPanel_->isOpen()) {
    splitPanel_->dismiss();
    return;
  }
  if (branchMenu_ && branchMenu_->isOpen()) {
    branchMenu_->dismiss();
    return;
  }
  const bool bands = branchButton_->crossover();
  // An empty target asks the normal browser flow to use the chosen
  // lane's first insert, appending when the lane is full.
  const auto add = [this](ChainSide side) {
    if (onSelectTone) onSelectTone(side, {});
  };
  std::vector<ContextMenu::Item> rows{
      {"Frequency split", bands ? Icon::Check : Icon::AudioLines, help::Key::splitButton,
       [this] { openAtBranch(*splitPanel_); }},
      {bands ? "Add to low band" : "Add to Left", Icon::Plus, help::Key::addToChain,
       [add] { add(ChainSide::left); }},
      {bands ? "Add to high band" : "Add to Right", Icon::Plus, help::Key::addToChain,
       [add] { add(ChainSide::right); }},
      {"Swap chains", Icon::ArrowUpDown, help::Key::swapChains, [this] { services_.chain.swapChains(); }},
      {"Remove branch", Icon::X, help::Key::branchJunction, [this] { removeBranch(); }}};
  branchMenu_ = std::make_unique<ContextMenu>(std::move(rows));
  branchMenu_->setSize(184, branchMenu_->getHeight());
  branchMenu_->setTitle("Branch tools");
  branchMenu_->onDismiss = [this] { updateBranchControl(); };
  openAtBranch(*branchMenu_);
}

void ChainView::openAtBranch(Popover& panel) {
  // Keep both outer band labels visible while adjusting the crossover.
  panel.open(*branchButton_, Popover::Align::left, SplitPanel::kGap, 0, Popover::Placement::beside);
  branchButton_->setOpen(panel.isOpen());
}

void ChainView::removeBranch() {
  const bool keyboard = routingFocused();
  const std::vector<std::string> ahead{native_.lastTone(ChainSide::head)};
  if (services_.chain.clearBranch() && keyboard) focusRouting(branchPoint_, ahead);
}

bool ChainView::routingFocused() const {
  return branchButton_->hasKeyboardFocus(false) || branchPoint_.dot->hasKeyboardFocus(false) ||
         mergePoint_.dot->hasKeyboardFocus(false) ||
         std::any_of(laneViews_.begin(), laneViews_.end(), [](const auto& l) { return l->gapFocused(); });
}

// A routing edit made from the keyboard keeps the focus on the routing
// controls: the point's own dot once it is set; once it is removed, the
// chain dot after one of `ahead`, else the first there is.
void ChainView::focusRouting(const Junction& point, const std::vector<std::string>& ahead) {
  if (&point == &branchPoint_ && branchButton_->isShowing()) return branchButton_->grabKeyboardFocus();
  if (point.dot->isShowing()) return point.dot->grabKeyboardFocus();
  for (const auto& id : ahead)
    if (!id.empty())
      for (const auto side : {ChainSide::left, ChainSide::right})
        if (lane(side).focusGap(id)) return;
  if (!lane(ChainSide::left).focusGap({}) && !lane(ChainSide::right).focusGap({})) a11y::focusFirst(*this);
}

void ChainView::focusTile(const std::string& blockId) {
  GalleryTile* tile = nullptr;
  if (const auto side = lanes_.sideOf(blockId)) tile = lane(*side).tileFor(blockId);
  if (tile != nullptr && tile->isShowing()) tile->grabKeyboardFocus();
  else a11y::focusFirst(*this);
}

// What a screen reader reads after a tile's name, on every visit: its lane
// (the lane group's own title), position and state, then the keys. The move
// keys are spoken when a move starts ("Moving ...").
void ChainView::describeTiles() {
  for (const auto side : kChainSides) {
    if (!live(side)) continue;
    const auto& items = lanes_.of(side);
    for (size_t i = 0; i < items.size(); ++i) {
      const auto& item = items[i];
      auto* tile = lane(side).tileFor(item.blockId);
      if (tile == nullptr) continue;
      juce::String text = lane(side).getTitle() + ", position " + juce::String(static_cast<int>(i) + 1) + " of " +
                          juce::String(static_cast<int>(items.size()));
      if (item.isTone()) {
        text << (item.params.enabled ? ", enabled" : ", bypassed")
             << (item.loadFailed ? ", load failed" : item.modelLoading || !item.loaded ? ", loading" : ", loaded");
      } else {
        text << ", add tone slot";
      }
      tile->setDescription(text + ". Enter opens, Space moves, Shift+F10 for more.");
    }
  }
}

std::string ChainView::Lanes::lastTone(ChainSide side) const {
  const auto& itemsOnSide = of(side);
  const auto at = std::find_if(itemsOnSide.rbegin(), itemsOnSide.rend(), [](const ChainItem& i) { return i.isTone(); });
  return at == itemsOnSide.rend() ? std::string() : at->blockId;
}

std::optional<ChainSide> ChainView::Lanes::sideOf(const std::string& id) const {
  for (const auto side : kChainSides)
    if (find(side, id) != nullptr) return side;
  return std::nullopt;
}

const ChainItem* ChainView::Lanes::find(ChainSide side, const std::string& id) const {
  const auto& lane = of(side);
  const auto at = std::find_if(lane.begin(), lane.end(), [&](const ChainItem& i) { return i.blockId == id; });
  return at == lane.end() ? nullptr : &*at;
}

// Layout. The scroller fills the column, so a stretched column (see
// PluginRoot::setStretch) centres the lanes in the extra room (layoutColumn)
// while the title keeps its place under the header.
void ChainView::resized() {
  auto area = getLocalBounds().reduced(kPadX, kPadY);
  if (stereo()) rail_.setBounds(area.removeFromLeft(StereoPanRail::kWidth).withSizeKeepingCentre(
      StereoPanRail::kWidth, rail_.getHeight()));
  scroller_->setBounds(area);
  layoutColumn();
}

// The lanes left to right in signal order: head, chains, tail. The chains
// are the rows (one in mono, two in stereo); a shared lane sits on the
// middle line between them. A branch or merge point is the junction gap
// between a shared lane and the chains, where their rails meet.
void ChainView::layoutColumn() {
  const int tile = tileSize();
  const int gap = gallery::kTileGap;
  const int junction = gallery::kJunctionGap;
  const bool twoRows = stereo();
  const bool branched = live(ChainSide::head), merged = live(ChainSide::tail);
  const int lanesHeight = twoRows ? tile * 2 + gallery::kLaneGap : tile;
  const int height = scroller_->getHeight();
  const int top = (height - lanesHeight) / 2;
  const int bottom = top + lanesHeight - tile;
  const int middle = (top + bottom) / 2;

  auto& head = lane(ChainSide::head);
  auto& left = lane(ChainSide::left);
  auto& right = lane(ChainSide::right);
  auto& tail = lane(ChainSide::tail);
  column_->topRow = top + tile / 2.0f;
  column_->bottomRow = bottom + tile / 2.0f;
  const auto place = [&](Junction& point, int x, int sharedEdge, int leftEdge, int rightEdge) {
    point.x = x;
    point.sharedEdge = sharedEdge;
    point.leftEdge = leftEdge;
    point.rightEdge = rightEdge;
    point.dot->setBounds(x - gap / 2, middle, gap, tile);
  };

  // Each lane's rail runs on to the edge a branch or merge point meets.
  head.setRailEnds(false, branched);
  left.setRailEnds(branched, merged);
  right.setRailEnds(branched, merged);
  tail.setRailEnds(merged, false);

  int x = gallery::kEdgeFadeWidth;
  branchPoint_.x.reset();
  if (branched) {
    head.setTopLeftPosition(x, middle);
    x += head.getWidth();
    place(branchPoint_, x + junction / 2, x, x + junction, x + junction);
    branchButton_->setCentrePosition(branchPoint_.dot->getBounds().getCentre());
    x += junction;
  }
  left.setTopLeftPosition(x, top);
  right.setTopLeftPosition(x, bottom);
  const int leftEnd = x + left.getWidth();
  const int rightEnd = twoRows ? x + right.getWidth() : leftEnd;
  x = std::max(leftEnd, rightEnd);
  mergePoint_.x.reset();
  if (merged) {
    place(mergePoint_, x + junction / 2, x + junction, leftEnd, rightEnd);
    x += junction;
    tail.setTopLeftPosition(x, middle);
    x += tail.getWidth();
  }

  column_->setSize(std::max(scroller_->getWidth(), x + gallery::kEdgeFadeWidth), height);
  column_->repaint();

  // Restore the persisted offset once the scroller has its size (an offset
  // past the end, the chain shrank, clamps on assignment).
  if (restorePending_ && scroller_->getWidth() > 0 && !lanes_.of(ChainSide::left).empty()) {
    restorePending_ = false;
    const int saved = services_.prefs.session[UiPrefs::kChainScroll].getIntValue();
    if (saved > 0) scroller_->setViewPosition(saved, 0);
  }
}

void ChainView::saveScroll() {
  if (restorePending_) return;  // layout clamps before the restore, not the user
  services_.prefs.session[UiPrefs::kChainScroll] = juce::String(scroller_->getViewPositionX());
}

void ChainView::returnToGallery() {
  services_.prefs.session.erase(UiPrefs::kChainScroll);
  scroller_->setViewPosition(0, 0);
}

void ChainView::paint(juce::Graphics& g) {
  if (stereo()) return;
  // Mono-only section title in the top-left dead space, aligned with the
  // first tile (the lane's edge-fade inset).
  const auto font = Fonts::mono(kTitleSize);
  const int x = scroller_->getX() + gallery::kEdgeFadeWidth;
  paint::text(g, "SIGNAL CHAIN", {x, kPadY, 300, juce::roundToInt(kTitleSize * 1.2f)}, font,
              theme::kWhite);
}

// Fade the lanes out under the gutters as they scroll.
void ChainView::paintOverChildren(juce::Graphics& g) {
  paint::edgeFades(g, scroller_->getBounds().toFloat(), gallery::kEdgeFadeWidth, juce::Colours::black);
}

// Sorting: pointer + keyboard
void ChainView::beginSort(GalleryTile& tile, bool pointer) {
  dragging_ = true;
  keyboardSort_ = !pointer;
  activeId_ = tile.blockId();
  originSide_ = native_.sideOf(activeId_).value_or(ChainSide::left);
  lanes_ = native_;
  duplicating_ = false;
  applyRouting(false);
}

void ChainView::tileDragStart(GalleryTile& tile, const juce::MouseEvent& e) {
  if (dragging_) finishSort();
  beginSort(tile, /*pointer=*/true);

  // The tile itself travels with the pointer; a hidden placeholder holds its
  // slot, which reveals the ghost rail behind it.
  auto* host = findParentComponentOfClass<OverlayHost>();
  if (host != nullptr) {
    auto& overlay = host->overlayLayer();
    ghost_ = std::make_unique<Ghost>(tile.createComponentSnapshot(tile.getLocalBounds()));
    const auto tileInOverlay = overlay.getLocalArea(&tile, tile.getLocalBounds());
    grabOffset_ = overlay.getLocalPoint(e.eventComponent, e.getPosition()) - tileInOverlay.getPosition();
    ghost_->setTopLeftPosition(tileInOverlay.getPosition());
    overlay.addAndMakeVisible(*ghost_);
  }
  markActive();
  if (tile.isShowing()) tile.grabKeyboardFocus();  // Escape cancels
  if (e.mods.isAltDown()) setDuplicateStandIn(true);
}

void ChainView::markActive() {
  const auto side = lanes_.sideOf(activeId_);
  if (!side) return;
  if (keyboardSort_) {
    if (auto* tile = lane(*side).tileFor(activeId_)) {
      tile->setTravelling(true);
      if (tile->isShowing()) tile->grabKeyboardFocus();
    }
  } else {
    lane(*side).setPlaceholder(activeId_);
  }
}

// Insert (or remove) the ⌥-duplicate stand-in: an inert copy of the dragged
// block pinned at its home slot. With the home slot visibly occupied the
// same gesture reads as pulling a *copy* out. Rebuilt from native state so
// toggling ⌥ mid-drag also undoes any optimistic cross-lane reflow.
void ChainView::setDuplicateStandIn(bool on) {
  const auto* item = native_.find(originSide_, activeId_);
  if (item == nullptr || item->isInsert) return;  // inserts have nothing to duplicate
  duplicating_ = on;
  lanes_ = native_;
  if (on) {
    auto& home = lanes_.of(originSide_);
    const int index = static_cast<int>(std::find_if(home.begin(), home.end(), [&](const ChainItem& i) {
                                         return i.blockId == activeId_;
                                       }) - home.begin());
    ChainItem standIn = *item;
    standIn.blockId = kStandInId;
    home.insert(home.begin() + index, standIn);
  }
  applyLanes();
  markActive();
}

// Move the active item to `index` in `side` (same-lane sort, or the live
// cross-lane reflow: the target lane parts to make room). On an unrouted
// rig empty slots are lane anchors and never change lanes; on a routed rig
// an empty slot is carried across like a block (that is how room is made in
// a lane that ends on a block at a branch or merge point).
void ChainView::moveActiveTo(ChainSide side, int index) {
  const auto from = lanes_.sideOf(activeId_);
  if (!from) return;
  auto& source = lanes_.of(*from);
  const int oldIndex = static_cast<int>(std::find_if(source.begin(), source.end(), [&](const ChainItem& i) {
                                          return i.blockId == activeId_;
                                        }) - source.begin());
  if (*from == side) {
    const int clamped = juce::jlimit(0, static_cast<int>(source.size()) - 1, index);
    if (clamped == oldIndex) return;
    arrayMove(source, oldIndex, clamped);
  } else {
    const bool routed = live(ChainSide::head) || live(ChainSide::tail);
    if (!live(side) || (source[static_cast<size_t>(oldIndex)].isInsert && !routed)) return;
    ChainItem item = source[static_cast<size_t>(oldIndex)];
    source.erase(source.begin() + oldIndex);
    auto& target = lanes_.of(side);
    const int clamped = juce::jlimit(0, static_cast<int>(target.size()), index);
    target.insert(target.begin() + clamped, item);
    lane(*from).setPlaceholder({});
  }
  applyLanes();
  markActive();
}

void ChainView::tileDragMove(const juce::MouseEvent& e) {
  if (!dragging_ || ghost_ == nullptr) return;
  if (e.mods.isAltDown() != duplicating_) setDuplicateStandIn(e.mods.isAltDown());

  auto& overlay = *ghost_->getParentComponent();
  const auto pointer = overlay.getLocalPoint(e.eventComponent, e.getPosition());
  ghost_->setTopLeftPosition(pointer - grabOffset_);

  // Target by the dragged tile's centre: ahead of the branch point it is
  // over the head, past the merge point over the tail, between them over
  // the chain whose band it is in. Then the slot under it, landing after
  // the hovered tile once the centre has passed the hovered tile's centre.
  const auto centre = column_->getLocalPoint(&overlay, ghost_->getBounds().getCentre());
  const int tile = tileSize();
  ChainSide side = ChainSide::left;
  if (branchPoint_.x && centre.x < *branchPoint_.x) {
    side = ChainSide::head;
  } else if (mergePoint_.x && centre.x >= *mergePoint_.x) {
    side = ChainSide::tail;
  } else if (stereo()) {
    const int seam = lane(ChainSide::left).getBottom() + gallery::kLaneGap / 2;
    side = centre.y < seam ? ChainSide::left : ChainSide::right;
  }
  auto& target = lane(side);
  const int count = static_cast<int>(target.items().size());
  if (count == 0) {
    moveActiveTo(side, 0);  // a lane the drag itself emptied
    return;
  }
  const int localX = centre.x - target.getX();
  const int slot = juce::jlimit(0, count - 1, juce::roundToInt(std::floor(localX / static_cast<float>(tile + gallery::kTileGap))));
  const auto from = lanes_.sideOf(activeId_);
  if (from && *from == side) {
    moveActiveTo(side, slot);
  } else {
    const int hoveredCentre = target.getX() + gallery::tileX(slot, tile) + tile / 2;
    const bool landAfter = centre.x > hoveredCentre;
    moveActiveTo(side, localX >= gallery::laneWidth(count, tile) ? count : slot + (landAfter ? 1 : 0));
  }
}

void ChainView::tileDragEnd(const juce::MouseEvent&) {
  if (!dragging_) return;
  commitSort();
}

// Commit to native: ⌥-drop clones instead of moving; a lane change is one
// moveBlock (exact final index); a same-lane shuffle is one reorder. The
// chainChanged resync converges the optimistic state.
void ChainView::commitSort() {
  const auto side = lanes_.sideOf(activeId_);
  const std::string id = activeId_;
  const bool duplicating = duplicating_;
  const auto origin = originSide_;
  Lanes lanes = lanes_;
  finishSort();
  if (!side) return;

  const auto& items = lanes.of(*side);
  const int finalIndex = static_cast<int>(std::find_if(items.begin(), items.end(), [&](const ChainItem& i) {
                                            return i.blockId == id;
                                          }) - items.begin());
  if (finalIndex >= static_cast<int>(items.size())) return;

  if (duplicating && !items[static_cast<size_t>(finalIndex)].isInsert) {
    services_.chain.duplicateBlock(id, *side, finalIndex);
    return;
  }
  if (origin != *side) {
    services_.chain.moveBlockToChain(id, *side, finalIndex);
    return;
  }
  if (idsOf(native_.of(*side)) != idsOf(items)) services_.chain.reorderBlocks(idsOf(items));
}

void ChainView::finishSort() {
  dragging_ = false;
  keyboardSort_ = false;
  duplicating_ = false;
  ghost_.reset();
  for (const auto side : kChainSides) {
    lane(side).setPlaceholder({});
    // The tile follows the item across lanes, so look for it in each.
    if (auto* tile = lane(side).tileFor(activeId_)) tile->setTravelling(false);
  }
  activeId_.clear();
  lanes_ = native_;
  applyLanes();
}

// Keyboard sorting: Space on a focused tile picks it up (Enter opens),
// arrows snap it one slot per press, Space/Enter drops, Escape cancels.
// Left and right step off a lane's end into the next lane in signal order;
// up and down cross between the chains, and leave a shared lane for the
// Left or the Right chain.
bool ChainView::tileKey(GalleryTile& tile, const juce::KeyPress& key) {
  const bool pick = key == juce::KeyPress::spaceKey || key == juce::KeyPress::returnKey;
  if (dragging_ && key == juce::KeyPress::escapeKey) {
    finishSort();
    help::announce("Move cancelled");
    return true;
  }
  if (!dragging_) {
    if (!pick) return false;
    beginSort(tile, /*pointer=*/false);
    markActive();
    help::announce("Moving " + tile.getTitle() + ". Use arrow keys to move, Space to drop, Escape to cancel.");
    return true;
  }
  if (!keyboardSort_ || tile.blockId() != activeId_) return false;
  if (pick) {
    commitSort();
    help::announce("Move complete");
    return true;
  }
  const auto side = lanes_.sideOf(activeId_);
  if (!side) return false;
  const int index = lane(*side).indexOf(activeId_);
  const bool left = key == juce::KeyPress::leftKey, up = key == juce::KeyPress::upKey;
  const int count = static_cast<int>(lanes_.of(*side).size());
  // Into a lane at its near end: its start coming from a lane ahead of it,
  // its end otherwise.
  const auto enter = [&](ChainSide to, bool atStart) {
    moveActiveTo(to, atStart ? 0 : static_cast<int>(lanes_.of(to).size()));
  };
  // Where two chains are next: the one the block came from.
  const auto home = isChain(originSide_) ? originSide_ : ChainSide::left;
  if (left || key == juce::KeyPress::rightKey) {
    const auto next = left ? laneBefore(*side, home) : laneAfter(*side, home);
    if (next && index == (left ? 0 : count - 1)) enter(*next, !left);
    else moveActiveTo(*side, index + (left ? -1 : 1));
  } else if (up || key == juce::KeyPress::downKey) {
    if (!stereo()) return false;
    const auto chain = up ? ChainSide::left : ChainSide::right;
    if (!isChain(*side)) enter(chain, *side == ChainSide::head);
    else if (*side != chain) moveActiveTo(chain, index);
  } else {
    return false;
  }
  // The travelling tile stays in view, as it would under a finger.
  if (const auto now = lanes_.sideOf(activeId_))
    if (auto* moved = lane(*now).tileFor(activeId_)) {
      scroller_->reveal(*moved, gallery::kEdgeFadeWidth);
      // A lane is only worth naming while there is more than one.
      const auto where = services_.chain.state().severalLanes() ? lane(*now).getTitle().toLowerCase() + ", " : juce::String();
      help::announce(moved->getTitle() + ", " + where + "position " + juce::String(lane(*now).indexOf(activeId_) + 1));
    }
  return true;
}

bool ChainView::keyPressed(const juce::KeyPress& key) {
  if (dragging_ && key == juce::KeyPress::escapeKey) {
    finishSort();
    return true;
  }
  return false;
}

}  // namespace t3k::ui
