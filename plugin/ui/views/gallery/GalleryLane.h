// One lane of tiles over its rail (GalleryLane.tsx): plus circles joined by
// connector lines sit behind the (opaque) tiles and show through a slot
// vacated mid-drag or a tile dimmed mid-move; only the line runs inside the
// gaps are visible otherwise. The rail runs on to a lane edge where the
// chain view joins the lane to a branch or merge point there (setRailEnds),
// so the signal path reads unbroken whatever sits in the end slot. Add tiles
// draw the same rail over themselves (railAt is the one rule for both).
// In stereo, hover-revealed routing dots live on the connector gaps of the
// two chains and open a menu that branches or merges the chains at that
// gap. The dots on the branch and merge points themselves belong to no lane
// (makeJunction). Tiles are keyed by block id and reused across resyncs.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "AddTile.h"
#include "ToneTile.h"
#include "model/ChainState.h"
#include "services/Services.h"
#include "widgets/AccessibleGroup.h"
#include "widgets/Clickable.h"

namespace t3k::ui {

// Junctions and gaps use the same white dot and the entire connector as
// their hit target. A dot with a menu can stay lit beyond pointer exit.
class RoutingDot : public Clickable, private Pointer::Listener {
public:
  explicit RoutingDot(Pointer& pointer);
  ~RoutingDot() override;
  void setPinned(bool pinned);
  // A fork can change from a menu to a remove action during a press.
  void mouseDown(const juce::MouseEvent& e) override;
  void triggerClick() override;
  bool sameAction() const { return pinnedAtPress_ == pinned_; }
  void paintButton(juce::Graphics&, bool, bool) override;

private:
  void focusGained(FocusChangeType) override { setAlpha(1.0f); }
  void focusLost(FocusChangeType) override { pointerChanged(); }
  void mouseEnter(const juce::MouseEvent&) override { setAlpha(1.0f); }
  void mouseExit(const juce::MouseEvent&) override;
  void pointerChanged() override;
  bool lit() const { return pinned_ || pointer_.coarse() || hasKeyboardFocus(false); }

  Pointer& pointer_;
  bool pinned_ = false, pinnedAtPress_ = false;
};

class GalleryLane : public juce::Component {
public:
  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override { return a11y::groupHandler(*this); }
  GalleryLane(Services& services, ChainSide side);
  ~GalleryLane() override;

  ChainSide side() const { return side_; }
  int tileSize() const { return tile_; }
  const std::vector<ChainItem>& items() const { return items_; }

  // Rebuild from a lane snapshot (native's, or the optimistic mirror).
  void setItems(const std::vector<ChainItem>& items, int tileSize);
  // The routings this lane's gaps offer: none on a shared lane, in mono
  // mode, while a drag is in flight (gap hit targets would fight drops), or
  // once the rig has that routing (there is one branch and one merge).
  // `bands`: the chains carry a frequency split's bands (the lane's name
  // says which).
  void setRouting(bool stereo, bool canBranch, bool canMerge, bool bands);
  static std::unique_ptr<RoutingDot> makeJunction(Services& services, help::Key hint, const juce::String& title,
                                                 std::function<void()> onPress);
  // Whether the rail runs on past the first slot to the lane's left edge
  // and past the last slot to its right edge: set where a branch or merge
  // point meets that end of the lane.
  void setRailEnds(bool leadIn, bool leadOut);
  void setCanPaste(bool canPaste);
  // Keyboard focus to the routing dot after a block (the lane's first dot
  // for an empty id); false when there is none to take it.
  bool focusGap(const std::string& afterBlockId);
  bool gapFocused() const;
  // The travelling tile's slot: hidden so the rail shows through.
  void setPlaceholder(const std::string& blockId);

  // Hand a tile between lanes: the leaving lane releases it (still parented
  // there until adopted), the entering lane reparents it and reuses it on
  // its next setItems. Mid-drag the dragged tile is the very component the
  // pointer's events are addressed to, so it has to survive the crossing.
  std::unique_ptr<GalleryTile> releaseTile(const std::string& blockId);
  void adoptTile(std::unique_ptr<GalleryTile> tile);

  GalleryTile* tileFor(const std::string& blockId) const;
  int indexOf(const std::string& blockId) const;

  std::function<void(const std::string& blockId)> onOpen, onSwap, onAdd;
  std::function<void(int index)> onPaste;
  std::function<void(const std::string& afterBlockId)> onSetBranch, onSetMerge;

  void paint(juce::Graphics& g) override;
  void resized() override;

private:
  class RoutingGap;

  // The sides the rail reaches slot `index` from.
  AddTile::Routing railAt(int index) const;
  void applyRail();
  // The slots the lane shows: one bare slot stands in for a lane a drag
  // has emptied, so it keeps its place in the layout.
  int slots() const { return std::max(1, static_cast<int>(items_.size())); }
  // Bring the routing dots in line with the items and the routings on offer.
  void syncRoutingGaps();
  void openRoutingMenu(RoutingGap& gap);
  void closeRoutingMenu();
  // Point a tile's callbacks at this lane (re-done on adoption).
  void wire(GalleryTile& tile);

  Services& services_;
  ChainSide side_;
  int tile_ = 0;
  std::vector<ChainItem> items_;
  std::map<std::string, std::unique_ptr<GalleryTile>> tiles_;
  std::string placeholder_;

  bool leadIn_ = false, leadOut_ = false;
  bool canBranch_ = false, canMerge_ = false;
  std::vector<std::unique_ptr<RoutingGap>> gaps_;
  std::unique_ptr<ContextMenu> routingMenu_;
  bool canPaste_ = false;
};

}  // namespace t3k::ui
