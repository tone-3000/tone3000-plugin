#include "GalleryLane.h"

#include <algorithm>

#include "GalleryGeometry.h"
#include "core/CustomIcons.h"
#include "core/Design.h"
#include "core/Help.h"
#include "core/Icons.h"
#include "core/Theme.h"
#include "widgets/Clickable.h"

namespace t3k::ui {

namespace {
// Diameter of the routing dots: half the power-button chrome footprint.
constexpr int kRoutingDot = theme::kIconBoxSize / 2;
}  // namespace

// Full-gap hover zone wrapping a routing dot: the whole 24px connector run is
// the hit/hover area; the filled white disc stays hidden until then (always
// shown while the pointer is a finger, which can't hover a 24px gap). Its
// owner decides what a press does: open the routing menu holding `rows`
// (a chain's gap), or remove a routing (a branch or merge point).
class GalleryLane::RoutingGap : public Clickable, private Pointer::Listener {
public:
  // What a chain's gap is and offers: the lane keeps its dots while this
  // holds, so a resync leaves an open menu and the keyboard focus alone.
  struct Spec {
    std::string afterBlockId;
    juce::String title;
    int index = 0, tile = 0;
    bool canBranch = false, canMerge = false;
    bool operator==(const Spec&) const = default;
  };

  RoutingGap(Pointer& pointer, Spec spec, std::vector<ContextMenu::Item> rows)
      : Clickable({}), spec_(std::move(spec)), rows_(std::move(rows)), pointer_(pointer) {
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    pointer_.addListener(this);
    pointerChanged();
  }
  ~RoutingGap() override { pointer_.removeListener(this); }

  const Spec& spec() const { return spec_; }
  const std::vector<ContextMenu::Item>& rows() const { return rows_; }
  // Held lit while its menu is up (the pointer has left for the rows).
  void setMenuOpen(bool open) {
    if (menuOpen_ && !open) closedMs_ = juce::Time::getMillisecondCounter();
    menuOpen_ = open;
    pointerChanged();
  }
  // The press being released is the one that just dismissed this dot's menu
  // (any outside press does): the click closes it rather than reopening it.
  // Asked once per click: the answer is spent.
  bool pressClosedMenu() {
    const auto apart = closedMs_ > downMs_ ? closedMs_ - downMs_ : downMs_ - closedMs_;
    const bool closed = closedMs_ != 0 && downMs_ != 0 && apart < 50;
    closedMs_ = 0;
    return closed;
  }
  void mouseDown(const juce::MouseEvent& e) override {
    downMs_ = juce::Time::getMillisecondCounter();
    Clickable::mouseDown(e);
  }

  void focusGained(FocusChangeType) override { setAlpha(1.0f); }
  void focusLost(FocusChangeType) override { pointerChanged(); }
  void mouseEnter(const juce::MouseEvent&) override { setAlpha(1.0f); }
  void mouseExit(const juce::MouseEvent&) override {
    setAlpha(menuOpen_ || pointer_.coarse() || hasKeyboardFocus(false) ? 1.0f : 0.0f);
  }
  void pointerChanged() override {
    if (isMouseOver()) return;
    setAlpha(menuOpen_ || pointer_.coarse() || hasKeyboardFocus(false) ? 1.0f : 0.0f);
  }

  void paintButton(juce::Graphics& g, bool, bool) override {
    g.setColour(theme::kWhite);
    g.fillEllipse(getLocalBounds().toFloat().withSizeKeepingCentre(kRoutingDot, kRoutingDot));
  }

private:
  Spec spec_;
  std::vector<ContextMenu::Item> rows_;
  Pointer& pointer_;
  bool menuOpen_ = false;
  juce::uint32 downMs_ = 0, closedMs_ = 0;
};

GalleryLane::GalleryLane(Services& services, ChainSide side) : services_(services), side_(side) {
  a11y::makeGroup(*this, "Chain");
  setInterceptsMouseClicks(false, true);
}

GalleryLane::~GalleryLane() { closeRoutingMenu(); }

GalleryTile* GalleryLane::tileFor(const std::string& blockId) const {
  const auto it = tiles_.find(blockId);
  return it == tiles_.end() ? nullptr : it->second.get();
}

int GalleryLane::indexOf(const std::string& blockId) const {
  for (size_t i = 0; i < items_.size(); ++i)
    if (items_[i].blockId == blockId) return static_cast<int>(i);
  return -1;
}

void GalleryLane::setItems(const std::vector<ChainItem>& items, int tileSize) {
  items_ = items;
  tile_ = tileSize;

  // Reuse tiles of the same kind; anything else is rebuilt.
  std::map<std::string, std::unique_ptr<GalleryTile>> next;
  for (size_t i = 0; i < items_.size(); ++i) {
    const auto& item = items_[i];
    auto existing = tiles_.find(item.blockId);
    std::unique_ptr<GalleryTile> tile;
    if (existing != tiles_.end()) {
      const bool sameKind = item.isInsert ? dynamic_cast<AddTile*>(existing->second.get()) != nullptr
                                          : dynamic_cast<ToneTile*>(existing->second.get()) != nullptr;
      if (sameKind && existing->second->tileSize() == tile_) tile = std::move(existing->second);
      tiles_.erase(existing);
    }
    if (tile == nullptr) {
      if (item.isInsert)
        tile = std::make_unique<AddTile>(services_, item.blockId, tile_);
      else
        tile = std::make_unique<ToneTile>(services_, item, tile_);
      wire(*tile);
      addAndMakeVisible(*tile);
    }
    if (auto* add = dynamic_cast<AddTile*>(tile.get())) {
      add->setRouting(railAt(static_cast<int>(i)));
      add->setCanPaste(canPaste_);
    } else if (auto* tone = dynamic_cast<ToneTile*>(tile.get())) {
      tone->setBlock(item);
    }
    tile->setVisible(item.blockId != placeholder_);
    next[item.blockId] = std::move(tile);
  }
  tiles_ = std::move(next);  // dropped tiles (and their menus) go here

  setSize(gallery::laneWidth(slots(), tile_), tile_);
  syncRoutingGaps();
  resized();
  repaint();
}

void GalleryLane::setRouting(bool stereo, bool canBranch, bool canMerge, bool bands) {
  canBranch_ = canBranch && isChain(side_);
  canMerge_ = canMerge && isChain(side_);
  const auto title = laneName(side_, stereo, bands);
  if (getTitle() != title) setTitle(title);
  syncRoutingGaps();
}

void GalleryLane::setRailEnds(bool leadIn, bool leadOut) {
  if (leadIn_ == leadIn && leadOut_ == leadOut) return;
  leadIn_ = leadIn;
  leadOut_ = leadOut;
  applyRail();
}

AddTile::Routing GalleryLane::railAt(int index) const {
  const bool left = index > 0 || leadIn_;
  const bool right = index < slots() - 1 || leadOut_;
  return left && right ? AddTile::Routing::both
         : left        ? AddTile::Routing::left
         : right       ? AddTile::Routing::right
                       : AddTile::Routing::none;
}

void GalleryLane::applyRail() {
  for (size_t i = 0; i < items_.size(); ++i)
    if (auto* add = dynamic_cast<AddTile*>(tileFor(items_[i].blockId))) add->setRouting(railAt(static_cast<int>(i)));
  repaint();
}

void GalleryLane::setCanPaste(bool canPaste) {
  canPaste_ = canPaste;
  for (auto& [id, tile] : tiles_)
    if (auto* add = dynamic_cast<AddTile*>(tile.get())) add->setCanPaste(canPaste);
}

void GalleryLane::setPlaceholder(const std::string& blockId) {
  placeholder_ = blockId;
  for (auto& [id, tile] : tiles_) tile->setVisible(id != placeholder_);
  repaint();
}

std::unique_ptr<GalleryTile> GalleryLane::releaseTile(const std::string& blockId) {
  const auto it = tiles_.find(blockId);
  if (it == tiles_.end()) return nullptr;
  auto tile = std::move(it->second);
  tiles_.erase(it);
  return tile;
}

void GalleryLane::adoptTile(std::unique_ptr<GalleryTile> tile) {
  if (tile == nullptr) return;
  addChildComponent(*tile);  // reparents; the next setItems places and shows it
  wire(*tile);
  tiles_[tile->blockId()] = std::move(tile);
}

void GalleryLane::wire(GalleryTile& tile) {
  if (auto* add = dynamic_cast<AddTile*>(&tile)) {
    add->onAdd = [this](const std::string& id) { if (onAdd) onAdd(id); };
    add->onPaste = [this](const std::string& id) {
      if (onPaste) onPaste(indexOf(id));
    };
  } else if (auto* tone = dynamic_cast<ToneTile*>(&tile)) {
    tone->onOpen = [this](const std::string& id) { if (onOpen) onOpen(id); };
    tone->onSwap = [this](const std::string& id) { if (onSwap) onSwap(id); };
  }
}

std::unique_ptr<juce::Component> GalleryLane::makeJunction(Services& services, help::Key hint, const juce::String& title,
                                                           std::function<void()> onClear) {
  auto dot = std::make_unique<RoutingGap>(services.pointer, RoutingGap::Spec{}, std::vector<ContextMenu::Item>{});
  dot->setHelpText(help::text(hint));
  dot->setTitle(title);
  // The click hides the dot itself: act once this call has unwound, if the
  // dot (and so its owner) is still there.
  dot->onClick = [safe = juce::Component::SafePointer<juce::Component>(dot.get()), onClear = std::move(onClear)] {
    juce::MessageManager::callAsync([safe, onClear] {
      if (safe != nullptr) onClear();
    });
  };
  return dot;
}

// A dot on every gap between a tone block and the next slot, opening a menu
// of the routings the rig can still take: "Branch here" shares this chain's
// blocks up to the gap (they become the head), "Merge here" shares the ones
// after it (the tail). The rows are glyphs: the pictures say it, the hint bar
// and the accessible names carry the words.
void GalleryLane::syncRoutingGaps() {
  std::vector<RoutingGap::Spec> wanted;
  if (canBranch_ || canMerge_)
    for (int i = 0; i + 1 < static_cast<int>(items_.size()); ++i)
      if (const auto& item = items_[static_cast<size_t>(i)]; item.isTone())
        wanted.push_back({item.blockId, "Routing after " + item.tone.title, i, tile_, canBranch_, canMerge_});
  if (std::equal(wanted.begin(), wanted.end(), gaps_.begin(), gaps_.end(),
                 [](const RoutingGap::Spec& spec, const auto& gap) { return spec == gap->spec(); }))
    return;

  // The dot of the same gap keeps the keyboard focus across the rebuild.
  std::string focused;
  for (const auto& gap : gaps_)
    if (gap->hasKeyboardFocus(false)) focused = gap->spec().afterBlockId;
  closeRoutingMenu();
  gaps_.clear();
  const auto safe = juce::Component::SafePointer<GalleryLane>(this);
  // The action rebuilds the gaps (and so the menu it came from): it runs
  // once the row's click has unwound.
  const auto row = [safe](const char* name, help::Key hint, const char* glyph, const std::string& id,
                          std::function<void(const std::string&)> GalleryLane::* act) {
    return ContextMenu::Item{name, std::nullopt, hint, [safe, id, act] {
      juce::MessageManager::callAsync([safe, id, act] {
        if (safe != nullptr && safe.getComponent()->*act) (safe.getComponent()->*act)(id);
      });
    }, /*disabled=*/false, glyph};
  };
  for (auto& spec : wanted) {
    const auto& id = spec.afterBlockId;
    std::vector<ContextMenu::Item> rows;
    if (canBranch_) rows.push_back(row("Branch here", help::Key::branchHere, custom_icons::kRouteBranch, id, &GalleryLane::onSetBranch));
    if (canMerge_) rows.push_back(row("Merge here", help::Key::mergeHere, custom_icons::kRouteMerge, id, &GalleryLane::onSetMerge));
    auto gap = std::make_unique<RoutingGap>(services_.pointer, spec, std::move(rows));
    gap->setHelpText(help::text(help::Key::routingGap));
    gap->setTitle(spec.title);
    gap->onClick = [this, g = gap.get()] {
      if (g->pressClosedMenu()) return;
      openRoutingMenu(*g);
    };
    gap->setBounds(design::snap(gallery::gapCentreX(spec.index + 1, tile_) - gallery::kTileGap / 2.0f), 0,
                   gallery::kTileGap, tile_);
    addAndMakeVisible(*gap);
    gaps_.push_back(std::move(gap));
  }
  if (!focused.empty()) focusGap(focused);
}

bool GalleryLane::gapFocused() const {
  return std::any_of(gaps_.begin(), gaps_.end(), [](const auto& gap) { return gap->hasKeyboardFocus(false); });
}

bool GalleryLane::focusGap(const std::string& afterBlockId) {
  for (auto& gap : gaps_) {
    if (!afterBlockId.empty() && gap->spec().afterBlockId != afterBlockId) continue;
    if (!gap->isShowing()) return false;
    gap->grabKeyboardFocus();
    return true;
  }
  return false;
}

void GalleryLane::openRoutingMenu(RoutingGap& gap) {
  closeRoutingMenu();
  routingMenu_ = std::make_unique<ContextMenu>(gap.rows());
  routingMenu_->setTitle("Routing");
  gap.setMenuOpen(true);
  routingMenu_->onDismiss = [g = juce::Component::SafePointer<RoutingGap>(&gap)] {
    if (g != nullptr) g->setMenuOpen(false);
  };
  // Just under the dot, clear of the connector line.
  routingMenu_->openAt(gap, {gap.getWidth() / 2 - ContextMenu::kPad, gap.getHeight() / 2 + kRoutingDot});
}

// The menu may be the caller (a row's click): it is closed now and freed
// once that call has unwound.
void GalleryLane::closeRoutingMenu() {
  if (auto* old = routingMenu_.release()) {
    old->onDismiss = nullptr;
    old->close();
    juce::MessageManager::callAsync([old] { delete old; });
  }
  for (auto& gap : gaps_) gap->setMenuOpen(false);
}

void GalleryLane::resized() {
  for (size_t i = 0; i < items_.size(); ++i)
    if (auto* tile = tileFor(items_[i].blockId))
      tile->setBounds(gallery::tileX(static_cast<int>(i), tile_), 0, tile_, tile_);
}

// The rail: a plus circle per slot and a line into each side of it that
// railAt names, from the neighbouring circle or from the lane's edge. A line
// runs past the icon box by plusCircleInset so it meets the drawn ring.
void GalleryLane::paint(juce::Graphics& g) {
  const int count = slots();
  const int icon = gallery::plusIconSize(tile_);
  const float reach = icon / 2.0f - gallery::plusCircleInset(icon);  // centre to the ring
  const float pitch = static_cast<float>(tile_ + gallery::kTileGap);
  const float cy = tile_ / 2.0f;
  // Tiles repaint on every meter tick; only draw the slots that actually
  // fall in the dirty area rather than re-rendering the SVG for every slot.
  const auto clip = g.getClipBounds().toFloat();
  const auto line = [&](float x0, float x1) {
    const juce::Rectangle<float> r(x0, cy - gallery::kLineWidth / 2, x1 - x0, gallery::kLineWidth);
    if (r.intersects(clip)) g.fillRect(r);
  };
  g.setColour(theme::kWhite);
  for (int i = 0; i < count; ++i) {
    const float cx = gallery::tileX(i, tile_) + tile_ / 2.0f;
    const auto rail = railAt(i);
    if (rail == AddTile::Routing::left || rail == AddTile::Routing::both)
      line(i > 0 ? cx - pitch + reach : 0.0f, cx - reach);
    if (i == count - 1 && (rail == AddTile::Routing::right || rail == AddTile::Routing::both))
      line(cx + reach, static_cast<float>(getWidth()));
    const auto circle = juce::Rectangle<float>(icon, icon).withCentre({cx, cy});
    if (circle.intersects(clip))
      Icons::draw(g, Icon::PlusCircle, circle, theme::kWhite, /*strokeWidth=*/1.0f);
  }
}

}  // namespace t3k::ui
