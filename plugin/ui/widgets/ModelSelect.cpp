#include "ModelSelect.h"
#include "widgets/Accessible.h"

#include "LoadingDots.h"
#include "Popover.h"
#include "core/DelayedCall.h"
#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Icons.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/Clickable.h"
#include "widgets/DragScroller.h"
#include "widgets/TextField.h"

namespace t3k::ui {

namespace {
constexpr int kPadX = 12;
constexpr int kGap = 10;
constexpr int kChevron = 20;
constexpr int kCountWidth = 70;
constexpr int kDividerMarginY = 8;
constexpr float kNameFontPx = 14;
constexpr float kCountFontPx = 13;
constexpr int kCountIcon = 14;
constexpr int kCountGap = 6;
constexpr float kTrackRadius = 8;
constexpr int kListGap = 4;
constexpr int kRowPadX = 16;
// The search field, as the preset browser's: 13px text + 8px padding + 1px
// border, 12px in from the list's edges, with the rows right under it. A
// list of fewer than kSearchMinOptions (nothing to choose between) has none.
constexpr int kSearchHeight = 33;
constexpr int kSearchPad = 12;
constexpr int kSearchArea = kSearchPad + kSearchHeight;
constexpr int kSearchIconPad = 32;  // text clears the magnifier and the ×
constexpr int kSearchClear = 16;
constexpr int kSearchClearRight = 11;
constexpr size_t kSearchMinOptions = 2;
constexpr int kCheck = 14;  // the active row's check, kGap after the name
constexpr int kScrollFade = 16;  // rows slide under the viewport's edges (paint::scrollFades)
constexpr int kDotsRowHeight = 10 + LoadingDots::kDot + 2 * LoadingDots::kMargin + 10;
const juce::Colour kListBg{0xff39393d};
// The track's grey as it shows on the card (kSegmentedTrack over the black
// page), made solid so the field reads the same over the list's lighter fill.
const juce::Colour kSearchBg = theme::kBlack.overlaidWith(theme::kSegmentedTrack);
const juce::Colour kRowActive = juce::Colours::white.withAlpha(0.10f);
const juce::Colour kCountColour = juce::Colours::white.withAlpha(0.60f);
}  // namespace

// ‹ / › stepper: a 20px chevron, DISABLED_OPACITY + not-allowed at the ends.
class ModelSelect::StepButton : public Clickable {
public:
  StepButton(Icon icon, const juce::String& name) : Clickable(name), icon_(icon) {}

  void setEnabledLook(bool enabled) {
    setEnabled(enabled);
    setMouseCursor(enabled ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
    repaint();
  }

  void paintButton(juce::Graphics& g, bool, bool) override {
    const auto box = juce::Rectangle<float>(kChevron, kChevron).withCentre(getLocalBounds().toFloat().getCentre());
    Icons::draw(g, icon_, box, theme::kWhite.withAlpha(isEnabled() ? 1.0f : theme::kDisabledOpacity));
  }

private:
  Icon icon_;
};

// The option list, anchored above the track and as wide as it.
class ModelSelect::Dropdown : public Popover {
public:
  explicit Dropdown(ModelSelect& owner) : owner_(owner) {
    search_.setPlaceholder("Search");
    search_.setAccessibleLabel("Search captures");
    search_.setPadding(8, kSearchIconPad, kSearchIconPad);
    search_.setBackground(kSearchBg);
    search_.setLeadingIcon(Icon::Search, 14, 12, theme::kGray);
    search_.setClearButton(kSearchClear, kSearchClearRight);
    search_.onKey = [this](const juce::KeyPress& key) {
      if (key != juce::KeyPress::downKey && key != juce::KeyPress::upKey) return false;
      moveHighlight(key == juce::KeyPress::downKey ? +1 : -1);
      return true;
    };
    search_.onEnter = [this] {
      if (auto* row = highlighted()) owner_.dismissAndSelect(row->id());
    };
    search_.onChange = [this](const juce::String&) {
      highlightId_.clear();  // a new query: back to its first match
      rebuild();
      searchAnnouncement_.start(350, [this] {
        if (!isOpen()) return;
        help::announce(rows_.empty() ? juce::String("No matching captures")
                                    : juce::String(static_cast<int>(rows_.size())) + " captures found");
      });
    };
    search_.onEscape = [this] { dismiss(); };
    addAndMakeVisible(search_);
    viewport_.setViewedComponent(&content_, false);
    addAndMakeVisible(viewport_);
    empty_.setText("No matches.", juce::dontSendNotification);
    empty_.setFont(Fonts::sans(13));
    empty_.setJustificationType(juce::Justification::centredLeft);
    empty_.setBorderSize(juce::BorderSize<int>(0, kRowPadX, 0, kRowPadX));
    empty_.setColour(juce::Label::textColourId, theme::kGray);
    content_.addChildComponent(empty_);
    dots_.setVisible(false);
    content_.addChildComponent(dots_);
  }

  // Rebuild rows for the current options and query, and size to fit (max
  // five rows under the search field).
  void rebuild() {
    rows_.clear();
    const int width = owner_.getWidth();
    const bool searchable = owner_.options_.size() >= kSearchMinOptions;
    if (!searchable) search_.setText({});  // the field goes, and its query with it
    search_.setVisible(searchable);
    int y = 0;
    std::vector<const Option*> matches;
    const auto query = search_.text().trim();
    for (const auto& option : owner_.options_)
      if (query.isEmpty() || option.name.containsIgnoreCase(query)) matches.push_back(&option);
    for (size_t i = 0; i < matches.size(); ++i) {
      const bool last = i + 1 == matches.size();
      auto row = std::make_unique<Row>(*matches[i], matches[i]->id == owner_.value_, !last);
      row->onClick = [this, id = matches[i]->id] { owner_.dismissAndSelect(id); };
      row->setBounds(0, y, width, kRowHeight + (last ? 0 : 1));
      content_.addAndMakeVisible(*row);
      rows_.push_back(std::move(row));
      y += kRowHeight + (last ? 0 : 1);
    }
    // The highlight stays on its row while that still matches; else the
    // first match of a query, or the active row of the full list.
    if (highlighted() == nullptr) {
      highlightId_ = query.isEmpty() ? owner_.value_ : matches.empty() ? juce::String() : matches.front()->id;
    }
    for (auto& row : rows_) row->setHighlighted(row->id() == highlightId_);
    empty_.setVisible(matches.empty() && !owner_.loading_);
    if (empty_.isVisible()) {
      empty_.setBounds(0, y, width, kRowHeight);
      y += kRowHeight;
    }
    dots_.setVisible(owner_.loading_);
    if (owner_.loading_) {
      dots_.setBounds(0, y, width, kDotsRowHeight + 1);
      y += kDotsRowHeight + 1;
    }
    content_.setSize(width, y);
    const int maxHeight = kMaxVisibleRows * kRowHeight + (kMaxVisibleRows - 1);
    setSize(width, (searchable ? kSearchArea : 0) + std::min(y, maxHeight));
    resized();
    if (isOpen()) reposition();
    if (query.isEmpty()) scrollToActive();
    else viewport_.setViewPosition(0, 0);
  }

  void resetSearch() {
    search_.setText({});
    highlightId_.clear();
  }

  void paint(juce::Graphics& g) override {
    paint::fill(g, getLocalBounds().toFloat(), kTrackRadius, kListBg);
  }

  // The viewport runs to the list's rounded bottom corners: clip the fades
  // to the same shape.
  void paintOverChildren(juce::Graphics& g) override {
    juce::Path shape;
    shape.addRoundedRectangle(getLocalBounds().toFloat(), kTrackRadius);
    g.reduceClipRegion(shape);
    const int viewY = viewport_.getViewPositionY();
    paint::scrollFades(g, viewport_.getBounds().toFloat(), kScrollFade, viewY > 0,
                       viewY + viewport_.getViewHeight() < content_.getHeight(), kListBg);
  }

  void resized() override {
    auto area = getLocalBounds();
    if (search_.isVisible())
      search_.setBounds(area.removeFromTop(kSearchArea).reduced(kSearchPad, 0).withTrimmedTop(kSearchPad));
    viewport_.setBounds(area);
  }

private:
  class Row : public Clickable {
  public:
    Row(const Option& option, bool active, bool divider)
        : Clickable(option.name), id_(option.id), name_(option.name), active_(active), divider_(divider) {
      setMouseCursor(juce::MouseCursor::PointingHandCursor);
      setToggleable(true);  // the check, to a screen reader
      setToggleState(active, juce::dontSendNotification);
    }
    const juce::String& id() const { return id_; }
    const juce::String& name() const { return name_; }
    bool active() const { return active_; }
    // The search field's highlight: the row Enter loads from there.
    void setHighlighted(bool highlighted) {
      if (highlighted_ == highlighted) return;
      highlighted_ = highlighted;
      repaint();
    }

    void paintButton(juce::Graphics& g, bool over, bool) override {
      auto box = getLocalBounds();
      if (divider_) paint::hairlineH(g, 0, static_cast<float>(box.getWidth()), static_cast<float>(box.getBottom() - 1), theme::kBorder);
      auto row = divider_ ? box.withTrimmedBottom(1) : box;
      if (active_ || highlighted_ || over) {
        g.setColour(kRowActive);
        g.fillRect(row);
      }
      auto area = row.reduced(kRowPadX, 0);
      if (active_) {
        Icons::draw(g, Icon::Check,
                    juce::Rectangle<float>(kCheck, kCheck).withCentre(area.removeFromRight(kCheck).toFloat().getCentre()),
                    theme::kWhite);
        area.removeFromRight(kGap);
      }
      paint::text(g, name_, area, Fonts::sans(kNameFontPx), theme::kWhite);
    }

  private:
    juce::String id_, name_;
    bool active_, divider_;
    bool highlighted_ = false;
  };

  // Dots row: border-top hairline, dots centred under 10px pads.
  class DotsRow : public juce::Component {
  public:
    DotsRow() { addAndMakeVisible(dots_); }
    void paint(juce::Graphics& g) override {
      paint::hairlineH(g, 0, static_cast<float>(getWidth()), 0, theme::kBorder);
    }
    void resized() override {
      dots_.setBounds(juce::Rectangle<int>(LoadingDots::kWidth, LoadingDots::kDot + 2 * LoadingDots::kMargin)
                          .withCentre(getLocalBounds().withTrimmedTop(1).getCentre()));
    }

  private:
    LoadingDots dots_;
  };

  // scrollIntoView({block: 'nearest'}) on the active row.
  void scrollToActive() {
    for (auto& row : rows_)
      if (row->active()) viewport_.reveal(*row, 0);
  }

  Row* highlighted() const {
    if (highlightId_.isEmpty()) return nullptr;
    for (auto& row : rows_)
      if (row->id() == highlightId_) return row.get();
    return nullptr;
  }

  // Up / Down in the search field: the next row, stopping at the ends, kept
  // in view and spoken (focus stays in the field).
  void moveHighlight(int delta) {
    if (rows_.empty()) return;
    int index = delta > 0 ? -1 : static_cast<int>(rows_.size());
    for (size_t i = 0; i < rows_.size(); ++i)
      if (rows_[i]->id() == highlightId_) index = static_cast<int>(i);
    auto& row = *rows_[static_cast<size_t>(juce::jlimit(0, static_cast<int>(rows_.size()) - 1, index + delta))];
    highlightId_ = row.id();
    for (auto& r : rows_) r->setHighlighted(r.get() == &row);
    viewport_.reveal(row, 0);
    help::announce(row.name());
  }

  ModelSelect& owner_;
  juce::String highlightId_;
  TextField search_;
  DelayedCall searchAnnouncement_;
  DragScroller viewport_{DragScroller::Axis::vertical, DragScroller::Keys::none};  // the arrows walk the rows
  juce::Component content_;
  juce::Label empty_;
  std::vector<std::unique_ptr<Row>> rows_;
  DotsRow dots_;
};

// ModelSelect
namespace {
// The name area between the steppers; a click toggles the list. To the
// keyboard and screen readers it is the "Model" combo box: a Tab stop that
// a click never focuses (the host keeps its keys), Enter opens the list.
// It paints nothing itself, so focus changes nothing on screen.
class Trigger : public juce::Component {
public:
  std::function<void()> onClick;
  std::function<juce::String()> valueText;  // "Clean, 3 of 12"
  std::function<bool()> listOpen;

  Trigger() {
    setTitle("Model");
    setWantsKeyboardFocus(true);
    setMouseClickGrabsKeyboardFocus(false);
  }

  void mouseUp(const juce::MouseEvent& e) override {
    // Local bounds, not Component::contains(): that walks up to the window
    // peer, which an offscreen (testbed) render doesn't have. A press that
    // panned the column around it is not a click.
    if (e.mods.isLeftButtonDown() && getLocalBounds().contains(e.getPosition()) &&
        !e.mouseWasDraggedSinceMouseDown() && onClick)
      onClick();
  }

  // Only reached with keyboard focus, which only Tab or a screen reader gives.
  bool keyPressed(const juce::KeyPress& key) override {
    if (key == juce::KeyPress::returnKey && onClick) {
      onClick();
      return true;
    }
    return false;
  }

  std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override {
    return a11y::comboBox(
        *this, [this] { return valueText ? valueText() : juce::String(); }, [this] { if (onClick) onClick(); },
        [this] { return listOpen && listOpen(); }, "Enter opens the model list.");
  }
};
}  // namespace

ModelSelect::ModelSelect()
    : prev_(std::make_unique<StepButton>(Icon::ChevronLeft, "Previous model")),
      next_(std::make_unique<StepButton>(Icon::ChevronRight, "Next model")),
      list_(std::make_unique<Dropdown>(*this)) {
  prev_->onClick = [this] { step(-1); };
  next_->onClick = [this] { step(+1); };
  addAndMakeVisible(*prev_);
  addAndMakeVisible(*next_);
  auto trigger = std::make_unique<Trigger>();
  trigger->setName("model select");
  trigger->onClick = [this] { toggleList(); };
  trigger->valueText = [this] { return spokenValue(currentIndex()); };
  trigger->listOpen = [this] { return list_->isOpen(); };
  trigger->setMouseCursor(juce::MouseCursor::PointingHandCursor);
  trigger_ = std::move(trigger);
  addAndMakeVisible(*trigger_);
  setSize(100, kHeight);
  syncSteppers();
}

ModelSelect::~ModelSelect() = default;

int ModelSelect::currentIndex() const {
  for (size_t i = 0; i < options_.size(); ++i)
    if (options_[i].id == value_) return static_cast<int>(i);
  return -1;
}

void ModelSelect::setOptions(std::vector<Option> options) {
  options_ = std::move(options);
  syncSteppers();
  syncList();
  repaint();
}

void ModelSelect::setValue(const juce::String& id) {
  if (value_ == id) return;
  value_ = id;
  syncSteppers();
  syncList();
  repaint();
  a11y::valueChanged(*trigger_);
}

// "Clean, 3 of 12" (the painted name and n/N tally, for screen readers).
juce::String ModelSelect::spokenValue(int index) const {
  if (index < 0 || index >= static_cast<int>(options_.size())) return "No model selected";
  const int total = juce::jmax(total_, static_cast<int>(options_.size()));
  return options_[static_cast<size_t>(index)].name + ", " + juce::String(index + 1) + " of " + juce::String(total);
}

void ModelSelect::setTotalCount(int total) {
  total_ = total;
  repaint();
}

void ModelSelect::setLoading(bool loading) {
  if (loading_ == loading) return;
  loading_ = loading;
  syncList();
}

void ModelSelect::setDisabledLook(bool disabled) {
  setAlpha(disabled ? theme::kDisabledOpacity : 1.0f);
  setInterceptsMouseClicks(!disabled, !disabled);
  trigger_->setEnabled(!disabled);  // nor reachable by keyboard / screen reader press
  if (disabled) list_->close();
}

void ModelSelect::step(int delta) {
  const int from = currentIndex();
  if (from < 0 || !trigger_->isEnabled()) return;
  const int i = juce::jlimit(0, static_cast<int>(options_.size()) - 1, from + delta);
  if (i == from) return;
  help::announce(spokenValue(i));  // the stepper keeps its own name; say where it went
  if (onChange) onChange(options_[static_cast<size_t>(i)].id);
}

void ModelSelect::toggleList() {
  if (list_->isOpen()) {
    list_->close();
    return;
  }
  if (onOpen) onOpen();
  list_->resetSearch();
  list_->rebuild();
  list_->open(*this, Popover::Align::left, kListGap, 0, Popover::Placement::above);
}

void ModelSelect::dismissAndSelect(const juce::String& id) {
  list_->close();
  if (onChange) onChange(id);
}

void ModelSelect::syncSteppers() {
  const int i = currentIndex();
  prev_->setEnabledLook(i > 0);
  next_->setEnabledLook(i >= 0 && i < static_cast<int>(options_.size()) - 1);
}

void ModelSelect::syncList() {
  if (list_->isOpen()) list_->rebuild();
}

void ModelSelect::paint(juce::Graphics& g) {
  const auto box = getLocalBounds().toFloat();
  paint::fill(g, box, kTrackRadius, theme::kSegmentedTrack);

  // Right cluster: divider, then the 70px folder tally.
  auto right = getLocalBounds().reduced(kPadX, 0);
  const auto count = right.removeFromRight(kCountWidth);
  right.removeFromRight(kGap);
  const auto divider = right.removeFromRight(1).reduced(0, kDividerMarginY);
  g.setColour(theme::kBorder);
  g.fillRect(divider);

  const int i = currentIndex();
  const auto tally = juce::String(i + 1) + "/" + juce::String(total_);
  const auto font = Fonts::sans(kCountFontPx);
  const int textW = juce::roundToInt(Fonts::width(font, tally));
  const int total = kCountIcon + kCountGap + textW;
  int x = count.getCentreX() - total / 2;
  Icons::draw(g, Icon::FolderClosed,
              juce::Rectangle<float>(kCountIcon, kCountIcon).withCentre({x + kCountIcon / 2.0f, box.getCentreY()}),
              kCountColour);
  x += kCountIcon + kCountGap;
  paint::text(g, tally, juce::Rectangle<int>(x, 0, textW + 2, getHeight()), font, kCountColour);

  // Name, centred in the trigger area, ellipsised.
  const auto name = i >= 0 ? options_[static_cast<size_t>(i)].name : juce::String("Select models...");
  paint::text(g, name, trigger_->getBounds(), Fonts::sans(kNameFontPx), theme::kWhite, juce::Justification::centred);
}

void ModelSelect::resized() {
  auto area = getLocalBounds().reduced(kPadX, 0);
  area.removeFromRight(kCountWidth + kGap + 1 + kGap);
  prev_->setBounds(area.removeFromLeft(kChevron));
  area.removeFromLeft(kGap);
  next_->setBounds(area.removeFromRight(kChevron));
  area.removeFromRight(kGap);
  trigger_->setBounds(area);
  if (list_->isOpen()) list_->rebuild();
}

}  // namespace t3k::ui
