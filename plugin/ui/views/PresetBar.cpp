#include "PresetBar.h"

#include <algorithm>
#include <cmath>

#include "core/Fonts.h"
#include "core/DelayedCall.h"
#include "core/Help.h"
#include "core/Icons.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/Clickable.h"
#include "widgets/DragScroller.h"
#include "widgets/PillButton.h"
#include "widgets/Popover.h"
#include "widgets/TextField.h"

namespace t3k::ui {

namespace {

// The bar uses GRAY for its muted text (PresetBar.tsx `MUTED = GRAY`).
const juce::Colour kMutedText = theme::kGray;
constexpr int kPanelGap = 10;    // top: calc(100% + 10)
constexpr int kPanelInset = -8;  // left: -8
constexpr int kRowHeight = 32;
constexpr int kSectionHeaderHeight = 32;  // 14px bold + 8px padding top/bottom
constexpr int kListMaxHeight = 362;
constexpr int kListPadTop = 10, kListPadBottom = 12;
const juce::Colour kRowHighlight = juce::Colours::white.withAlpha(0.10f);  // the model list's row fill
constexpr float kRowRadius = 6;
constexpr int kScrollFade = 16;  // rows slide under the list's edges (paint::scrollFades)

// Borderless white icon button with `pad` around an `icon`-px glyph
// (PresetBar.tsx iconButtonStyle: radius 4).
class GlyphButton : public Clickable {
public:
  GlyphButton(Icon icon, int glyph, int pad, help::Key key)
      : Clickable({}), icon_(icon), glyph_(glyph) {
    setSize(glyph + pad * 2, glyph + pad * 2);
    setHelpText(help::text(key));
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }
  void setColour(juce::Colour c) { colour_ = c; repaint(); }
  void setFilled(bool filled) { filled_ = filled; repaint(); }
  void paintButton(juce::Graphics& g, bool, bool) override {
    if (filled_) paint::fill(g, getLocalBounds().toFloat(), 4.0f, juce::Colours::white.withAlpha(0.12f));
    const auto box = juce::Rectangle<float>(static_cast<float>(glyph_), static_cast<float>(glyph_))
                         .withCentre(getLocalBounds().toFloat().getCentre());
    Icons::draw(g, icon_, box, colour_);
  }

private:
  Icon icon_;
  int glyph_;
  juce::Colour colour_ = theme::kWhite;
  bool filled_ = false;
};

// The reorder grip: a drag sorts the row (Row's mouse handlers); the keys
// go to the panel first, for the keyboard move (BrowsePanel::gripKey).
class GripButton : public GlyphButton {
public:
  using GlyphButton::GlyphButton;
  std::function<bool(const juce::KeyPress&)> onKey;
  bool keyPressed(const juce::KeyPress& key) override {
    if (onKey && onKey(key)) return true;  // may have destroyed this button (a drop rebuilds the rows)
    return GlyphButton::keyPressed(key);
  }
};

// Section header / empty-state text.
class Label : public juce::Component {
public:
  Label(juce::String text, juce::Font font, juce::Colour colour, juce::BorderSize<int> pad)
      : text_(std::move(text)), font_(std::move(font)), colour_(colour), pad_(pad) {
    setInterceptsMouseClicks(false, false);
  }
  void paint(juce::Graphics& g) override {
    paint::text(g, text_, pad_.subtractedFrom(getLocalBounds()), font_, colour_);
  }

private:
  juce::String text_;
  juce::Font font_;
  juce::Colour colour_;
  juce::BorderSize<int> pad_;
};

}  // namespace

// Pill buttons
class PresetBar::Chevron : public Clickable {
public:
  Chevron(Icon icon, help::Key key) : Clickable({}), icon_(icon) {
    setHelpText(help::text(key));
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }
  void setLit(bool lit) { lit_ = lit; repaint(); }
  void paintButton(juce::Graphics& g, bool, bool) override {
    const auto box = juce::Rectangle<float>(14, 14).withCentre(getLocalBounds().toFloat().getCentre());
    Icons::draw(g, icon_, box, lit_ ? theme::kWhite : kMutedText);
  }

private:
  Icon icon_;
  bool lit_ = true;
};

class PresetBar::NameButton : public Clickable {
public:
  NameButton() : Clickable({}) {
    setHelpText(help::text(help::Key::presetBrowse));
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }
  void set(const juce::String& text, bool active) {
    text_ = text;
    active_ = active;
    setTitle(active ? "Presets: " + text : juce::String("Presets"));
    repaint();
  }
  void paintButton(juce::Graphics& g, bool, bool) override {
    paint::text(g, text_, getLocalBounds().reduced(6, 0), Fonts::sans(14),
                active_ ? theme::kWhite : kMutedText, juce::Justification::centred);
  }

private:
  juce::String text_;
  bool active_ = false;
};

class PresetBar::SceneButton : public Clickable {
public:
  SceneButton() {
    setHelpText(help::text(help::Key::scenes));
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }

  void set(const juce::String& text, const juce::String& title, bool selected) {
    setButtonText(text);
    setName(title);
    setTitle(title);
    selected_ = selected;
    repaint();
  }

  void paintButton(juce::Graphics& g, bool hover, bool down) override {
    const auto box = getLocalBounds().toFloat();
    paint::fill(g, box, 8, theme::kSegmentedTrack);
    if (hover || down) paint::fill(g, box, 8, down ? theme::kHighlight : kRowHighlight);
    if (hasKeyboardFocus(false)) paint::border(g, box, 8, theme::kWhite, 2);
    paint::text(g, getButtonText(), getLocalBounds(), Fonts::sans(14, selected_),
                selected_ ? theme::kBrandYellow : theme::kWhite, juce::Justification::centred);
  }

private:
  bool selected_ = false;
};

// Scene slots stay mounted across a synchronous ChainStore refresh, including
// when MIDI selects another scene while this panel is open.
class PresetBar::ScenePanel : public Popover {
public:
  explicit ScenePanel(PresetBar& owner) : owner_(owner) {
    setTitle("Preset scenes");
    for (size_t i = 0; i < rows_.size(); ++i) {
      auto& row = rows_[i];
      row.slot.id = letter(i);
      row.slot.onClick = [this, i] {
        if (!owner_.recallScene(i)) edit(i, false);
      };
      describe(row.update, "Update scene " + letter(i), help::Key::sceneUpdate);
      describe(row.clear, "Clear scene " + letter(i), help::Key::sceneClear);
      row.update.onClick = [this, i] { edit(i, false); };
      row.clear.onClick = [this, i] { edit(i, true); };
      addAndMakeVisible(row.slot);
      addAndMakeVisible(row.update);
      addAndMakeVisible(row.clear);
    }
    name_.setPlaceholder("Scene name");
    name_.setAccessibleLabel("Scene name");
    name_.onFocus = [this] { name_.setBorder(theme::kWhite); name_.repaint(); };
    name_.onBlur = [this] { name_.setBorder(theme::kBorder); name_.repaint(); };
    name_.onChange = [this](const juce::String&) { validate(); };
    name_.onEnter = [this] { confirm(); };
    name_.onEscape = [this] { cancel(); };
    addChildComponent(name_);
    describe(cancel_, "Cancel scene edit", help::Key::sceneCancel);
    cancel_.onClick = [this] { cancel(); };
    confirm_.onClick = [this] { confirm(); };
    addChildComponent(cancel_);
    addChildComponent(confirm_);
    setSize(kWidth, kListHeight);
  }

  void show() {
    editing_.reset();
    sync();
    open(*owner_.sceneButton_, Align::right, kPanelGap);
  }

  void sync() {
    const auto& state = owner_.services_.chain.state();
    const auto cancelled = editing_ && editRevision_ != state.revision ? editing_ : std::nullopt;
    if (cancelled) editing_.reset();
    for (size_t i = 0; i < rows_.size(); ++i) {
      auto& row = rows_[i];
      const auto& name = state.sceneNames[i];
      const bool full = name.isNotEmpty(), active = state.activeScene == static_cast<int>(i);
      const auto id = letter(i);
      row.slot.setButtonText(name);
      row.slot.active = full && active;
      describe(row.slot, full ? "Recall scene " + id + ", " + name + (active ? ", active" : "")
                              : "Store scene " + id,
               full ? help::Key::sceneRecall : help::Key::sceneStore);
      row.slot.setVisible(!editing_);
      row.update.setVisible(!editing_ && full);
      row.clear.setVisible(!editing_ && full);
    }
    name_.setVisible(editing_ && !clearing_);
    cancel_.setVisible(editing_.has_value());
    confirm_.setVisible(editing_.has_value());
    const int height = editing_ ? kEditHeight : kListHeight;
    if (getHeight() != height) {
      setSize(kWidth, height);
      reposition();
    } else {
      resized();  // A newly empty slot takes the full row.
    }
    if (cancelled) {
      rows_[*cancelled].focusStore();
      owner_.services_.toast.show("Rig changed. Choose a scene again.");
    }
    repaint();
  }

  void paint(juce::Graphics& g) override {
    const auto box = getLocalBounds().toFloat();
    paint::fill(g, box, theme::kPanelCorner, theme::kPanelBg);
    paint::border(g, box, theme::kPanelCorner, theme::kBorder);
    auto area = contentBounds().reduced(kPad);
    const auto title = editing_ ? confirm_.getTitle() + (editName_.isNotEmpty() ? "?" : "")
                                : juce::String("Preset scenes");
    paint::text(g, title, area.removeFromTop(20), Fonts::sans(14, true), theme::kWhite);
    if (editing_) {
      if (clearing_) paint::text(g, editName_, name_.getBounds(), Fonts::sans(14), theme::kWhite);
      const auto hint = clearing_ ? "Your current sound will stay the same."
                      : editName_.isEmpty() ? "Store your current sound and routing."
                                            : "Replace the saved sound with your current settings.";
      paint::text(g, nameError_.isEmpty() ? juce::String(hint) : nameError_,
                  name_.getBounds().withY(name_.getBottom() + 6).withHeight(18), Fonts::sans(13),
                  nameError_.isEmpty() ? theme::kMuted : theme::kBrandYellow);
      return;
    }
    auto footer = area.removeFromBottom(36);
    const auto rule = footer.toFloat();
    paint::hairlineH(g, rule.getX(), rule.getRight(), rule.getY() - 9, theme::kBorder);
    paint::text(g, "Save the preset to keep your scenes.", footer.removeFromTop(18), Fonts::sans(13),
                theme::kMuted);
    paint::text(g, "Map pedals in Plugin Settings > MIDI Mapping.", footer, Fonts::sans(13), theme::kMuted);
  }

  void resized() override {
    auto area = contentBounds().reduced(kPad);
    if (editing_) {
      area.removeFromTop(32);
      name_.setBounds(area.removeFromTop(36));
      // Avoid placing confirmation directly under the original save or trash press.
      auto actions = area.removeFromBottom(36).withSizeKeepingCentre(176, 36);
      cancel_.setBounds(actions.removeFromLeft(84));
      confirm_.setBounds(actions.removeFromRight(84));
      return;
    }
    area.removeFromTop(28);
    for (auto& row : rows_) {
      auto line = area.removeFromTop(kSlotHeight).reduced(0, 2);
      if (row.update.isVisible()) {
        row.clear.setBounds(line.removeFromRight(line.getHeight()));
        row.update.setBounds(line.removeFromRight(line.getHeight()));
        line.removeFromRight(4);
      }
      row.slot.setBounds(line);
    }
  }

  static juce::String letter(size_t i) {
    return juce::String::charToString(static_cast<juce::juce_wchar>('A' + i));
  }

private:
  static constexpr int kWidth = 360, kPad = 16, kSlotHeight = 40;
  static constexpr int kListHeight = (kBorder + kPad) * 2 + 28 + 4 * kSlotHeight + 16 + 36;
  static constexpr int kEditHeight = (kBorder + kPad) * 2 + 32 + 36 + 36 + 36;

  static void describe(Clickable& button, const juce::String& title, help::Key hint) {
    button.setName(title);
    button.setTitle(title);
    button.setHelpText(help::text(hint));
  }

  struct Slot : Clickable {
    Slot() { setMouseCursor(juce::MouseCursor::PointingHandCursor); }
    juce::String id;
    bool active = false;

    void paintButton(juce::Graphics& g, bool hover, bool down) override {
      const auto box = getLocalBounds().toFloat();
      if (hover || down || active)
        paint::fill(g, box, kRowRadius, down || (active && hover) ? theme::kHighlight : kRowHighlight);
      if (hasKeyboardFocus(false)) paint::border(g, box, kRowRadius, theme::kWhite, 2);
      auto line = getLocalBounds().reduced(6, 0);
      const auto badge = line.removeFromLeft(24).withSizeKeepingCentre(24, 24);
      paint::fill(g, badge.toFloat(), kRowRadius, active ? theme::kBrandYellow : theme::kSegmentedTrack);
      paint::text(g, id, badge, Fonts::mono(13, true), active ? theme::kBlack : theme::kWhite,
                  juce::Justification::centred);
      line.removeFromLeft(10);
      const bool empty = getButtonText().isEmpty();
      if (active || empty) {
        const auto icon = line.removeFromRight(24).withSizeKeepingCentre(16, 16);
        Icons::draw(g, empty ? Icon::Plus : Icon::Check, icon.toFloat(), theme::kWhite);
      }
      paint::text(g, empty ? juce::String("Store current sound") : getButtonText(), line,
                  Fonts::sans(14, active), empty ? theme::kMuted : theme::kWhite);
    }
  };

  struct Action : IconButton {
    explicit Action(Icon icon) : IconButton(icon, 36, 16) { setColour(theme::kMuted); }
    void paintButton(juce::Graphics& g, bool hover, bool down) override {
      const auto box = getLocalBounds().toFloat();
      if (hover || down) paint::fill(g, box, kRowRadius, down ? theme::kHighlight : kRowHighlight);
      if (hasKeyboardFocus(false)) paint::border(g, box, kRowRadius, theme::kWhite, 2);
      IconButton::paintButton(g, hover, down);
    }
  };

  struct Confirmation : PillButton {
    Confirmation(const juce::String& label, Style style)
        : PillButton(label, style), ink(style == Style::outline ? theme::kWhite : theme::kBlack) {}
    void paintButton(juce::Graphics& g, bool hover, bool down) override {
      PillButton::paintButton(g, hover, down);
      const auto box = getLocalBounds().toFloat().reduced(3);
      if (hasKeyboardFocus(false)) paint::border(g, box, box.getHeight() / 2, ink, 2);
    }
    const juce::Colour ink;
  };

  void validate() {
    const auto name = name_.text().trim();
    nameError_.clear();
    if (!clearing_) {
      if (name.containsAnyOf("\r\n\t")) nameError_ = "Remove tabs and line breaks from the name.";
      else if (name.isEmpty() || name.length() > 32) nameError_ = "Use a name with 1 to 32 characters.";
    }
    confirm_.setEnabled(nameError_.isEmpty());
    repaint();
  }

  void edit(size_t i, bool clear) {
    editing_ = i;
    clearing_ = clear;
    editRevision_ = owner_.services_.chain.state().revision;
    editName_ = owner_.services_.chain.state().sceneNames[i];
    const bool fresh = editName_.isEmpty();
    name_.setText(fresh ? "Scene " + letter(i) : editName_);
    const juce::String action = clear ? "Clear" : fresh ? "Store" : "Replace";
    confirm_.setLabel(action);
    describe(confirm_, action + " scene " + letter(i),
             clear ? help::Key::sceneClear : fresh ? help::Key::sceneStore : help::Key::sceneUpdate);
    validate();
    sync();
    if (clear) cancel_.grabKeyboardFocus();
    else name_.focus();
    help::announce(action + " scene " + letter(i) + (fresh ? "" : ", " + editName_));
  }

  void cancel() {
    const auto previous = editing_;
    editing_.reset();
    sync();
    if (previous) rows_[*previous].focusStore();
  }

  void confirm() {
    if (!editing_ || !isOpen()) return;
    validate();  // Return can arrive before the text editor's posted change.
    if (!confirm_.isEnabled()) {
      help::announce(nameError_);
      return;
    }
    const auto i = *editing_;
    const int index = static_cast<int>(i);
    // The store refreshes synchronously. A successful write changes the
    // revision too, so only check for cancellation if the write failed.
    editing_.reset();
    const bool ok = clearing_ ? owner_.services_.chain.clearScene(index)
                              : owner_.services_.chain.storeScene(index, name_.text().trim());
    if (!ok) {
      if (!isOpen()) {
        owner_.services_.toast.show("Rig changed. Choose a scene again.");
        return;
      }
      editing_ = i;
      sync();
      if (editing_) owner_.services_.toast.show(ChainStore::sceneFailure(owner_.services_.chain.state()));
      return;
    }
    // Clearing the last scene can close the panel during the store refresh.
    if (isOpen()) {
      sync();
      rows_[i].focusStore();
    }
    help::announce("Scene " + letter(i) + (clearing_ ? " cleared" : " stored"));
  }

  struct Row {
    Slot slot;
    Action update{Icon::Save}, clear{Icon::Trash2};
    void focusStore() {
      if (update.isVisible()) update.grabKeyboardFocus();
      else slot.grabKeyboardFocus();
    }
  };
  PresetBar& owner_;
  std::array<Row, 4> rows_;
  std::optional<size_t> editing_;
  bool clearing_ = false;
  int editRevision_ = 0;
  juce::String editName_, nameError_;
  TextField name_;
  Confirmation cancel_{"Cancel", PillButton::Style::outline}, confirm_{"Store", PillButton::Style::filled};
};

// Save popover
class PresetBar::SavePanel : public Popover {
public:
  static constexpr int kWidth = 280;
  static constexpr int kPad = 16;
  static constexpr int kTitleHeight = 16;
  static constexpr int kInputHeight = 35;  // 13px text + 9px padding + 1px border
  static constexpr int kButtonHeight = 35;

  explicit SavePanel(PresetBar& owner) : owner_(owner) {
    setTitle("Save preset");
    setSize(kWidth, kBorder * 2 + kPad + kTitleHeight + 12 + kInputHeight + 12 + kButtonHeight + kPad);
    name_.setPlaceholder("Name");
    name_.setAccessibleLabel("Preset name");
    name_.onChange = [this](const juce::String&) { repaint(); };
    name_.onEnter = [this] { save(); };
    name_.onEscape = [this] { dismiss(); };
    addAndMakeVisible(name_);
    saveButton_.onClick = [this] { save(); };
    saveButton_.setMouseCursor(juce::MouseCursor::PointingHandCursor);
    addAndMakeVisible(saveButton_);
  }

  void show(const juce::String& prefill) {
    name_.setText(prefill);
    open(owner_, Align::left, kPanelGap, kPanelInset);
    name_.focus();
  }

  void paint(juce::Graphics& g) override {
    const auto box = getLocalBounds().toFloat();
    paint::fill(g, box, theme::kPanelCorner, theme::kPanelBg);
    paint::border(g, box, theme::kPanelCorner, theme::kBorder);
    paint::text(g, "Save Preset", contentBounds().reduced(kPad).removeFromTop(kTitleHeight),
                Fonts::sans(14, true), theme::kWhite);
    // Outline pill: border rgba(235,235,245,0.6), label white / muted.
    const bool enabled = name_.text().trim().isNotEmpty();
    const auto b = saveButton_.getBounds().toFloat();
    paint::border(g, b, b.getHeight() / 2, juce::Colour(235, 235, 245).withAlpha(0.6f));
    paint::text(g, "Save", saveButton_.getBounds(), Fonts::sans(13),
                enabled ? theme::kWhite : kMutedText, juce::Justification::centred);
  }

  void resized() override {
    auto area = contentBounds().reduced(kPad);
    area.removeFromTop(kTitleHeight + 12);
    name_.setBounds(area.removeFromTop(kInputHeight));
    area.removeFromTop(12);
    saveButton_.setBounds(area.removeFromTop(kButtonHeight));
  }

private:
  // Invisible hit target; the panel paints the pill so the label colour can
  // follow the field without a second component.
  class Hit : public Clickable {
  public:
    Hit() : Clickable("Save") {}
    void paintButton(juce::Graphics&, bool, bool) override {}
  };

  void save() {
    const auto name = name_.text().trim();
    if (name.isEmpty()) return;
    close();
    if (owner_.beforeSave) owner_.beforeSave();
    if (owner_.services_.presets.save(name)) owner_.services_.toast.show("Preset Saved");
  }

  PresetBar& owner_;
  TextField name_;
  Hit saveButton_;
};

// Preset browser
class PresetBar::BrowsePanel : public Popover {
public:
  static constexpr int kWidth = 360;
  static constexpr int kPad = 12;
  static constexpr int kSearchHeight = 33;  // 13px text + 8px padding + 1px border

  explicit BrowsePanel(PresetBar& owner) : owner_(owner) {
    setTitle("Search and load presets");
    search_.setPlaceholder("Search");
    search_.setAccessibleLabel("Search presets");
    search_.onEscape = [this] { dismiss(); };
    search_.setPadding(8, 32, 32);  // text clears the magnifier and the ×
    search_.setLeadingIcon(Icon::Search, 14, 12, kMutedText);
    search_.setClearButton(16, 11);
    search_.onKey = [this](const juce::KeyPress& key) {
      if (key != juce::KeyPress::downKey && key != juce::KeyPress::upKey) return false;
      moveHighlight(key == juce::KeyPress::downKey ? +1 : -1);
      return true;
    };
    search_.onEnter = [this] { loadHighlighted(); };
    search_.onChange = [this](const juce::String&) {
      highlightId_.clear();  // a new query: back to its first match
      rebuild();
      searchAnnouncement_.start(350, [this] {
        if (!isOpen()) return;
        help::announce(rows_.empty() ? juce::String("No matching presets")
                                    : juce::String(static_cast<int>(rows_.size())) + " presets found");
      });
    };
    addAndMakeVisible(search_);

    pcToggle_.onClick = [this] {
      owner_.services_.prefs.setBool(UiPrefs::kShowPresetPcNumbers, !showPc());
    };
    addChildComponent(pcToggle_);
    reorderToggle_.onClick = [this] {
      reordering_ = !reordering_;
      rebuild();
    };
    addChildComponent(reorderToggle_);

    viewport_.setViewedComponent(&content_, false);
    addAndMakeVisible(viewport_);
  }

  void show() {
    search_.setText({});
    highlightId_.clear();
    renamingId_.clear();
    reordering_ = false;
    ordered_.reset();
    rebuild();
    // The field takes focus only when the keyboard opened the panel: a click
    // leaves it unfocused, so the host keeps its keys.
    const bool byKeyboard = owner_.hasKeyboardFocus(true);
    open(owner_, Align::left, kPanelGap, kPanelInset);
    if (byKeyboard) search_.focus();
  }

  // Store refresh: drop the optimistic order unless a drag is in flight.
  void presetsChanged() {
    if (!dragging_) ordered_.reset();
    if (isOpen()) rebuild();
  }

  void paint(juce::Graphics& g) override {
    const auto box = getLocalBounds().toFloat();
    paint::fill(g, box, theme::kPanelCorner, theme::kPanelBg);
    paint::border(g, box, theme::kPanelCorner, theme::kBorder);
  }

  void paintOverChildren(juce::Graphics& g) override {
    const int viewY = viewport_.getViewPositionY();
    paint::scrollFades(g, viewport_.getBounds().toFloat(), kScrollFade, viewY > 0,
                       viewY + viewport_.getViewHeight() < content_.getHeight(), theme::kPanelBg);
  }

  void resized() override {
    auto area = contentBounds().reduced(kPad, 0).withTrimmedTop(kPad);
    auto row = area.removeFromTop(kSearchHeight);
    // Row: search (flex 1) · [PC toggle] · [reorder toggle], gap 6.
    if (reorderToggle_.isVisible())
      reorderToggle_.setBounds(row.removeFromRight(29).withSizeKeepingCentre(29, 29)),
          row.removeFromRight(6);
    if (pcToggle_.isVisible())
      pcToggle_.setBounds(row.removeFromRight(29).withSizeKeepingCentre(29, 29)), row.removeFromRight(6);
    search_.setBounds(row);
    viewport_.setBounds(area);
    content_.setSize(viewport_.getWidth(), content_.getHeight());
  }

private:
  class Row;

  bool showPc() const { return owner_.services_.prefs.getBool(UiPrefs::kShowPresetPcNumbers, false); }
  const std::vector<PresetInfo>& fullList() const {
    return ordered_ ? *ordered_ : owner_.presets();
  }

  // Rebuild the rows from the (optimistically ordered, search-filtered) list
  // and size the panel to fit (max kListMaxHeight of scrolling list).
  void rebuild();
  void layoutRows();

  // The search field's highlight: the row Enter loads from there (the first
  // match of a query, else the active preset). Up / Down in the field move
  // it, stopping at the ends, kept in view and spoken.
  Row* highlighted() const;
  void moveHighlight(int delta);
  void loadHighlighted();

  // Drag-reorder within a section (grip in reorder mode).
  std::vector<Row*> sectionOf(const Row& row) const;
  void beginDrag(Row& row);
  void dragTo(Row& row, int dy);
  void endDrag(Row& row);

  // Keyboard move on a focused grip, as the chain's tiles do it
  // (ChainView::tileKey): Space or Enter picks the row up, the arrows move
  // it one slot, Space or Enter drops it through the same path as a drag
  // (endDrag), Escape cancels. Returns whether the key was used.
  bool gripKey(Row& row, const juce::KeyPress& key);
  void cancelKeyMove();

  // Which control of which row had focus, so a rebuild (rename, delete, a
  // move landing) can put it back on the new rows.
  struct FocusMemory {
    juce::String id;
    int index = -1;  // in rows_
    int part = 0;    // Row::Part
  };
  std::optional<FocusMemory> rememberFocus() const;
  void restoreFocus(const FocusMemory& memory);

  PresetBar& owner_;
  juce::String highlightId_;
  TextField search_;
  DelayedCall searchAnnouncement_;
  GlyphButton pcToggle_{Icon::MidiPort, 15, 7, help::Key::presetPcToggle};
  GlyphButton reorderToggle_{Icon::ArrowUpDown, 15, 7, help::Key::presetReorder};
  DragScroller viewport_{DragScroller::Axis::vertical, DragScroller::Keys::none};  // the arrows walk the rows
  juce::Component content_;
  std::vector<std::unique_ptr<juce::Component>> items_;  // headers, rows, empty text
  std::vector<Row*> rows_;
  juce::String renamingId_;
  // The rename began from a focused pencil, which gets the focus back when
  // it ends; one begun with a click leaves nothing focused.
  bool renameFromKeyboard_ = false;
  bool reordering_ = false;
  std::optional<std::vector<PresetInfo>> ordered_;
  bool dragging_ = false;
  int dragStartY_ = 0, dragSectionTop_ = 0, dragTarget_ = 0;
  juce::String keyMoveId_;  // the row a keyboard move holds, if any
};

class PresetBar::BrowsePanel::Row : public juce::Component {
public:
  Row(BrowsePanel& panel, PresetInfo preset, int sectionIndex, bool active, bool sortable,
      std::optional<int> pc, bool renaming)
      : panel_(panel), preset_(std::move(preset)), sectionIndex_(sectionIndex), active_(active),
        sortable_(sortable), pc_(pc), renaming_(renaming) {
    name_.onClick = [this] { panel_.owner_.loadAndClose(preset_.id); };
    name_.setMouseCursor(juce::MouseCursor::PointingHandCursor);
    addAndMakeVisible(name_);

    if (renaming_) {
      rename_ = std::make_unique<TextField>();
      rename_->setAccessibleLabel("Preset name");
      rename_->setPadding(4, 8, 8);
      rename_->setCornerRadius(6);
      rename_->setText(preset_.name);
      rename_->onEnter = [this] { commitRename(); };
      rename_->onBlur = [this] { commitRename(); };
      rename_->onEscape = [this] {
        panel_.renamingId_.clear();
        panel_.rebuild();
      };
      addAndMakeVisible(*rename_);
      name_.setVisible(false);
    }

    if (sortable_) {
      grip_ = std::make_unique<GripButton>(Icon::GripVertical, 14, 3, help::Key::presetDrag);
      grip_->setTitle("Move " + preset_.name);
      grip_->setDescription("Space to move.");
      grip_->onKey = [this](const juce::KeyPress& key) { return panel_.gripKey(*this, key); };
      grip_->setMouseCursor(juce::MouseCursor::DraggingHandCursor);
      grip_->setViewportIgnoreDragFlag(true);  // a drag on the grip sorts the row; the list does not pan
      grip_->addMouseListener(this, false);
      addAndMakeVisible(*grip_);
    } else if (!preset_.factory && !renaming_) {
      pencil_ = std::make_unique<GlyphButton>(Icon::Pencil, 13, 3, help::Key::presetRename);
      pencil_->setTitle("Rename " + preset_.name);
      pencil_->onClick = [this] {
        panel_.renameFromKeyboard_ = pencil_->hasKeyboardFocus(false);
        panel_.renamingId_ = preset_.id;
        panel_.rebuild();
      };
      addAndMakeVisible(*pencil_);
      trash_ = std::make_unique<GlyphButton>(Icon::Trash2, 13, 3, help::Key::presetDelete);
      trash_->setTitle("Delete " + preset_.name);
      trash_->onClick = [this] {
        // The store refresh rebuilds the rows, this one included: copy first.
        const juce::String id = preset_.id, name = preset_.name;
        if (panel_.owner_.services_.presets.remove(id)) help::announce("Deleted " + name);
      };
      addAndMakeVisible(*trash_);
    }
    setSize(0, kRowHeight);
  }

  const PresetInfo& preset() const { return preset_; }
  int sectionIndex() const { return sectionIndex_; }
  void setHighlighted(bool highlighted) {
    if (highlighted_ == highlighted) return;
    highlighted_ = highlighted;
    repaint();
  }

  // The row's controls, for putting focus back after a rebuild.
  enum Part { none = 0, name, rename, grip, pencil, trash };
  int focusedPart() const {
    if (rename_ && rename_->hasKeyboardFocus(true)) return rename;
    if (grip_ && grip_->hasKeyboardFocus(true)) return grip;
    if (pencil_ && pencil_->hasKeyboardFocus(true)) return pencil;
    if (trash_ && trash_->hasKeyboardFocus(true)) return trash;
    if (name_.hasKeyboardFocus(true)) return name;
    return none;
  }
  // Focus `part`, or the nearest this row has: a rename that ended goes
  // back to its pencil; anything else missing, the preset's name.
  void focusPart(int part) {
    if (part == rename && rename_) {
      rename_->focus();
      return;
    }
    juce::Component* target = nullptr;
    if (part == grip) target = grip_.get();
    if (part == pencil || part == rename) target = pencil_.get();
    if (part == trash) target = trash_.get();
    if (target == nullptr) target = &name_;
    if (target->isShowing()) target->grabKeyboardFocus();
  }
  void focusRename() {
    if (rename_) rename_->focus();
  }
  void setDragging(bool dragging) { setAlpha(dragging ? 0.75f : 1.0f); }

  void paint(juce::Graphics& g) override {
    if (highlighted_) paint::fill(g, getLocalBounds().toFloat(), kRowRadius, kRowHighlight);
    // padding 0 4, gap 8: check slot (16) · name · [PC] · actions.
    auto area = getLocalBounds().reduced(4, 0);
    const auto check = area.removeFromLeft(16);
    if (active_)
      Icons::draw(g, Icon::Check, juce::Rectangle<float>(14, 14).withCentre(check.toFloat().getCentre()),
                  theme::kWhite);
    if (pc_)
      paint::text(g, "PC " + juce::String(*pc_), pcArea_, Fonts::mono(kPcLabelPx), kMutedText);
  }

  void resized() override {
    auto area = getLocalBounds().reduced(4, 0);
    area.removeFromLeft(16 + 8);
    // Trailing actions, right to left.
    auto takeRight = [&](juce::Component& c) {
      c.setBounds(area.removeFromRight(c.getWidth()).withSizeKeepingCentre(c.getWidth(), c.getHeight()));
      area.removeFromRight(8);
    };
    if (grip_) takeRight(*grip_);
    if (trash_) takeRight(*trash_);
    if (pencil_) takeRight(*pencil_);
    if (pc_) {
      pcArea_ = area.removeFromRight(pcLabelWidth(*pc_));
      area.removeFromRight(8);
    }
    if (rename_) rename_->setBounds(area.withSizeKeepingCentre(area.getWidth(), 25));
    name_.setBounds(area);
  }

  // Grip drag (events forwarded from the grip button).
  void mouseDown(const juce::MouseEvent& e) override {
    if (grip_ && e.eventComponent == grip_.get()) panel_.beginDrag(*this);
  }
  void mouseDrag(const juce::MouseEvent& e) override {
    if (grip_ && e.eventComponent == grip_.get())
      panel_.dragTo(*this, e.getDistanceFromDragStartY());
  }
  void mouseUp(const juce::MouseEvent& e) override {
    if (grip_ && e.eventComponent == grip_.get()) panel_.endDrag(*this);
  }

private:
  class NameButton : public Clickable {
  public:
    NameButton(const juce::String& text, bool active) : Clickable(text), text_(text), active_(active) {
      setToggleable(true);
      setToggleState(active, juce::dontSendNotification);
    }
    void paintButton(juce::Graphics& g, bool, bool) override {
      paint::text(g, text_, getLocalBounds(), Fonts::sans(14), active_ ? theme::kWhite : kMutedText);
    }

  private:
    juce::String text_;
    bool active_;
  };

  void commitRename() {
    if (!rename_) return;
    const auto value = rename_->text().trim();
    auto& panel = panel_;
    panel.renamingId_.clear();
    if (value.isNotEmpty() && value != preset_.name) {
      const juce::String id = preset_.id;
      if (panel.owner_.services_.presets.rename(id, value))  // rebuilds via store listener
        help::announce("Renamed to " + value);
    } else {
      panel.rebuild();
    }
  }

  BrowsePanel& panel_;
  PresetInfo preset_;
  int sectionIndex_;
  bool active_, sortable_;
  bool highlighted_ = false;
  std::optional<int> pc_;
  bool renaming_;
  NameButton name_{preset_.name, active_};
  std::unique_ptr<TextField> rename_;
  std::unique_ptr<GripButton> grip_;
  std::unique_ptr<GlyphButton> pencil_, trash_;
  juce::Rectangle<int> pcArea_;
};

void PresetBar::BrowsePanel::rebuild() {
  // A focused row control is destroyed below: note it to put focus back.
  const auto focus = rememberFocus();
  // A rename begun with a click ends with nothing focused: JUCE hands the
  // destroyed field's focus up to the panel, which drops it below.
  const bool dropFocus = !focus && content_.hasKeyboardFocus(true);
  // A keyboard move does not survive its rows (a drop has already ended it).
  if (keyMoveId_.isNotEmpty()) {
    keyMoveId_.clear();
    dragging_ = false;
  }
  // Keep the search field's text; everything below it is regenerated.
  items_.clear();
  rows_.clear();

  const auto& presets = owner_.presets();
  const auto& list = fullList();
  const auto query = search_.text().trim().toLowerCase();
  std::vector<PresetInfo> filtered;
  for (const auto& p : list)
    if (query.isEmpty() || p.name.toLowerCase().contains(query)) filtered.push_back(p);

  pcToggle_.setVisible(!presets.empty());
  pcToggle_.setColour(showPc() ? theme::kWhite : kMutedText);
  pcToggle_.setFilled(showPc());
  reorderToggle_.setVisible(presets.size() > 1);
  reorderToggle_.setColour(reordering_ ? theme::kWhite : kMutedText);
  reorderToggle_.setFilled(reordering_);

  // Grips only on the full list: a filter's indices don't match the
  // persisted order, and moves never cross the factory/user boundary.
  const bool canDrag = reordering_ && query.isEmpty();
  // PC n loads the nth preset of the full list; the wire only carries 0-127.
  std::map<juce::String, int> pcById;
  for (size_t i = 0; i < list.size() && i <= 127; ++i) pcById[list[i].id] = static_cast<int>(i);

  const auto activeId = owner_.active() ? owner_.active()->id : juce::String();
  auto addSection = [&](const char* title, bool factory) {
    int index = 0;
    bool any = false;
    for (const auto& p : filtered) {
      if (p.factory != factory) continue;
      if (!any) {
        items_.push_back(std::make_unique<Label>(title, Fonts::sans(14, true), theme::kGray,
                                                 juce::BorderSize<int>(8, 4, 8, 4)));
        any = true;
      }
      std::optional<int> pc;
      if (showPc())
        if (auto it = pcById.find(p.id); it != pcById.end()) pc = it->second;
      auto row = std::make_unique<Row>(*this, p, index++, p.id == activeId, canDrag, pc,
                                       renamingId_ == p.id);
      rows_.push_back(row.get());
      items_.push_back(std::move(row));
    }
  };
  addSection("Your Presets", false);
  addSection("TONE3000", true);
  if (filtered.empty())
    items_.push_back(std::make_unique<Label>(
        presets.empty() ? "No presets yet. Save one to get started." : "No matches.", Fonts::sans(13),
        kMutedText, juce::BorderSize<int>(12, 4, 12, 4)));

  // The highlight stays on its row while that still matches.
  if (highlighted() == nullptr)
    highlightId_ = query.isEmpty() ? activeId : rows_.empty() ? juce::String() : rows_.front()->preset().id;
  for (auto* row : rows_) row->setHighlighted(row->preset().id == highlightId_);

  for (auto& item : items_) content_.addAndMakeVisible(*item);
  layoutRows();

  const int listHeight = std::min(kListMaxHeight, content_.getHeight());
  setSize(kWidth, kBorder * 2 + kPad + kSearchHeight + listHeight);
  resized();
  reposition();
  if (dropFocus) giveAwayKeyboardFocus();
  for (auto* row : rows_)
    if (row->preset().id == renamingId_) row->focusRename();
  if (focus && !content_.hasKeyboardFocus(true)) restoreFocus(*focus);
}

PresetBar::BrowsePanel::Row* PresetBar::BrowsePanel::highlighted() const {
  if (highlightId_.isEmpty()) return nullptr;
  for (auto* row : rows_)
    if (row->preset().id == highlightId_) return row;
  return nullptr;
}

void PresetBar::BrowsePanel::loadHighlighted() {
  if (auto* row = highlighted()) owner_.loadAndClose(row->preset().id);
}

void PresetBar::BrowsePanel::moveHighlight(int delta) {
  if (rows_.empty()) return;
  int index = delta > 0 ? -1 : static_cast<int>(rows_.size());
  for (size_t i = 0; i < rows_.size(); ++i)
    if (rows_[i]->preset().id == highlightId_) index = static_cast<int>(i);
  auto* target = rows_[static_cast<size_t>(juce::jlimit(0, static_cast<int>(rows_.size()) - 1, index + delta))];
  highlightId_ = target->preset().id;
  for (auto* row : rows_) row->setHighlighted(row == target);
  viewport_.reveal(*target, kScrollFade);
  help::announce(target->preset().name);
}

std::optional<PresetBar::BrowsePanel::FocusMemory> PresetBar::BrowsePanel::rememberFocus() const {
  for (size_t i = 0; i < rows_.size(); ++i)
    if (const int part = rows_[i]->focusedPart(); part != Row::none && (part != Row::rename || renameFromKeyboard_))
      return FocusMemory{rows_[i]->preset().id, static_cast<int>(i), part};
  return std::nullopt;
}

void PresetBar::BrowsePanel::restoreFocus(const FocusMemory& memory) {
  if (!isShowing()) return;
  for (auto* row : rows_)
    if (row->preset().id == memory.id) {
      row->focusPart(memory.part);
      return;
    }
  // The row went (deleted): the one now in its place, else the one before,
  // on its name; with none left, the search field.
  if (rows_.empty()) {
    search_.focus();
    return;
  }
  const auto index = static_cast<size_t>(juce::jlimit(0, static_cast<int>(rows_.size()) - 1, memory.index));
  rows_[index]->focusPart(Row::name);
}

void PresetBar::BrowsePanel::layoutRows() {
  const int width = std::max(0, viewport_.getWidth() > 0 ? viewport_.getWidth() : kWidth - 2 * kPad);
  int y = kListPadTop;
  for (auto& item : items_) {
    const bool isRow = dynamic_cast<Row*>(item.get()) != nullptr;
    const int h = isRow ? kRowHeight
                        : (dynamic_cast<Label*>(item.get()) != nullptr &&
                                   items_.size() == 1  // empty-state text: 13px + 12px padding
                               ? 39
                               : kSectionHeaderHeight);
    item->setBounds(0, y, width, h);
    y += h;
  }
  content_.setSize(width, y + kListPadBottom);
}

std::vector<PresetBar::BrowsePanel::Row*> PresetBar::BrowsePanel::sectionOf(const Row& row) const {
  std::vector<Row*> section;
  for (auto* r : rows_)
    if (r->preset().factory == row.preset().factory) section.push_back(r);
  return section;
}

void PresetBar::BrowsePanel::beginDrag(Row& row) {
  if (keyMoveId_.isNotEmpty() && keyMoveId_ != row.preset().id) cancelKeyMove();
  dragging_ = true;
  row.setDragging(true);
  row.toFront(false);
  dragStartY_ = row.getY();
  dragSectionTop_ = dragStartY_ - row.sectionIndex() * kRowHeight;
  dragTarget_ = row.sectionIndex();
}

void PresetBar::BrowsePanel::dragTo(Row& row, int dy) {
  // Follow the pointer, clamped to the row's own section; slide siblings
  // out of the way so the drop position reads live.
  const auto section = sectionOf(row);
  const int maxY = dragSectionTop_ + kRowHeight * (static_cast<int>(section.size()) - 1);
  const int y = juce::jlimit(dragSectionTop_, maxY, dragStartY_ + dy);
  row.setTopLeftPosition(row.getX(), y);
  dragTarget_ = (y - dragSectionTop_ + kRowHeight / 2) / kRowHeight;
  int slot = 0;
  for (auto* r : section) {
    if (r == &row) continue;
    if (slot == dragTarget_) ++slot;
    r->setTopLeftPosition(r->getX(), dragSectionTop_ + slot * kRowHeight);
    ++slot;
  }
}

void PresetBar::BrowsePanel::endDrag(Row& row) {
  dragging_ = false;
  row.setDragging(false);
  const int from = row.sectionIndex();
  const int to = dragTarget_;
  // Everything needed from the row, taken now: rebuild() below destroys
  // every Row including this one, so `row` is dead from that point on.
  const juce::String id = row.preset().id;
  const bool factory = row.preset().factory;
  if (to == from) {
    layoutRows();
    return;
  }
  // Optimistic order until the native list refresh; user section first,
  // then factory, matching the native list (PC labels index into it).
  auto list = fullList();
  std::vector<PresetInfo> section, others;
  for (const auto& p : list) (p.factory == factory ? section : others).push_back(p);
  auto item = section[static_cast<size_t>(from)];
  section.erase(section.begin() + from);
  section.insert(section.begin() + to, item);
  // Factory presets list after the user's; the moved section keeps its place.
  auto& first = factory ? others : section;
  auto& second = factory ? section : others;
  first.insert(first.end(), second.begin(), second.end());
  ordered_ = std::move(first);
  rebuild();
  // The store refresh inside move() drops ordered_ and rebuilds from the
  // persisted order, so a failed move snaps the rows back.
  owner_.services_.presets.move(id, to - from);
}

// Keyboard sorting, as ChainView::tileKey: Space on a focused grip picks
// the row up (Enter too), the arrows move it one slot within its section,
// Space/Enter drops, Escape cancels. The drop is the drag's own endDrag.
bool PresetBar::BrowsePanel::gripKey(Row& row, const juce::KeyPress& key) {
  const bool pick = key == juce::KeyPress::spaceKey || key == juce::KeyPress::returnKey;
  const bool moving = keyMoveId_.isNotEmpty();
  if (moving && key == juce::KeyPress::escapeKey) {
    cancelKeyMove();
    help::announce("Move cancelled");
    return true;
  }
  if (!moving) {
    if (!pick || dragging_) return false;
    beginDrag(row);
    keyMoveId_ = row.preset().id;
    help::announce("Moving " + row.preset().name + ". Use arrow keys to move, Space to drop, Escape to cancel.");
    return true;
  }
  if (row.preset().id != keyMoveId_) return false;
  if (pick) {
    keyMoveId_.clear();
    endDrag(row);  // rebuilds the rows: `row` is gone, focus lands on its grip again
    help::announce("Move complete");
    return true;
  }
  int step = 0;
  if (key == juce::KeyPress::upKey || key == juce::KeyPress::leftKey) step = -1;
  else if (key == juce::KeyPress::downKey || key == juce::KeyPress::rightKey) step = 1;
  else return false;
  const int last = static_cast<int>(sectionOf(row).size()) - 1;
  const int target = juce::jlimit(0, last, dragTarget_ + step);
  // The drag's own slide: the row sits in the target slot, its neighbours
  // make room, and the moved row stays in view.
  dragTo(row, (target - row.sectionIndex()) * kRowHeight);
  viewport_.reveal(row, 0);
  help::announce(row.preset().name + ", position " + juce::String(dragTarget_ + 1));
  return true;
}

void PresetBar::BrowsePanel::cancelKeyMove() {
  const auto id = keyMoveId_;
  keyMoveId_.clear();
  dragging_ = false;
  for (auto* r : rows_)
    if (r->preset().id == id) r->setDragging(false);
  layoutRows();  // every row back in its slot
}

// Bar
PresetBar::PresetBar(Services& services)
    : services_(services),
      prev_(std::make_unique<Chevron>(Icon::ChevronLeft, help::Key::presetPrev)),
      next_(std::make_unique<Chevron>(Icon::ChevronRight, help::Key::presetNext)),
      name_(std::make_unique<NameButton>()),
      savePanel_(std::make_unique<SavePanel>(*this)),
      browsePanel_(std::make_unique<BrowsePanel>(*this)),
      sceneButton_(std::make_unique<SceneButton>()),
      scenePanel_(std::make_unique<ScenePanel>(*this)) {
  a11y::makeGroup(*this, "Presets");
  prev_->onClick = [this] { step(-1); };
  next_->onClick = [this] { step(1); };
  name_->onClick = [this] { openBrowsePanel(); };
  addAndMakeVisible(*prev_);
  addAndMakeVisible(*name_);
  addAndMakeVisible(*next_);

  save_.setCornerRadius(4);
  save_.setHelpText(help::text(help::Key::presetSave));
  save_.onClick = [this] { openSavePanel(); };
  addAndMakeVisible(save_);

  newButton_.setHelpText(help::text(help::Key::presetNew));
  newButton_.onClick = [this] {
    closePanels();
    if (onReset) onReset();
  };
  addAndMakeVisible(newButton_);
  sceneButton_->onClick = [this] {
    const bool showing = scenePanel_->isOpen();
    closePanels();
    if (!showing && sceneButton_->isVisible()) scenePanel_->show();
  };
  addChildComponent(*sceneButton_);

  services_.presets.addListener(this);
  services_.chain.addListener(this);
  services_.prefs.addListener(this);
  setSize(kWidth, kHeight);
  refreshChrome();
}

PresetBar::~PresetBar() {
  services_.prefs.removeListener(this);
  services_.chain.removeListener(this);
  services_.presets.removeListener(this);
  closePanels();
}

void PresetBar::presetsChanged(const std::vector<PresetInfo>&) {
  refreshChrome();
  browsePanel_->presetsChanged();
}

void PresetBar::chainChanged(const ChainState&) {
  refreshChrome();
  browsePanel_->presetsChanged();
}

void PresetBar::prefChanged(const juce::String& key) {
  if (key == UiPrefs::kShowPresetPcNumbers) browsePanel_->presetsChanged();
  if (key == UiPrefs::kShowScenes) refreshChrome();
}

void PresetBar::refreshChrome() {
  const bool any = !presets().empty();
  prev_->setLit(any);
  next_->setLit(any);
  name_->set(active() ? active()->name : juce::String("Presets"), active().has_value());
  newButton_.setEnabled(!services_.chain.state().atDefault);
  const auto& state = services_.chain.state();
  const bool showScenes = services_.prefs.getBool(UiPrefs::kShowScenes, false) ||
      std::any_of(state.sceneNames.begin(), state.sceneNames.end(), [](const auto& s) { return s.isNotEmpty(); });
  if (showScenes != sceneButton_->isVisible()) {
    if (!showScenes) {
      scenePanel_->close();
      if (sceneButton_->hasKeyboardFocus(false) && name_->isShowing()) name_->grabKeyboardFocus();
    }
    sceneButton_->setVisible(showScenes);
    // PluginHeader lays the bar out from the right, next to the stereo toggle.
    const int width = kWidth + (showScenes ? 8 + kSceneWidth : 0);
    setBounds(getRight() - width, getY(), width, getHeight());
  }
  if (!showScenes) return;
  const auto slot = static_cast<size_t>(state.activeScene);
  const bool selected = slot < state.sceneNames.size();
  const auto label = selected ? "Scene " + ScenePanel::letter(slot) : juce::String("Scenes");
  sceneButton_->set(label, selected ? label + ", " + state.sceneNames[slot] : label, selected);
  if (scenePanel_->isOpen()) scenePanel_->sync();
}

bool PresetBar::recallScene(size_t index) {
  const auto& names = services_.chain.state().sceneNames;
  if (index >= names.size() || names[index].isEmpty()) return false;
  const auto label = ScenePanel::letter(index) + ", " + names[index];
  if (services_.chain.recallScene(static_cast<int>(index)))
    help::announce("Recalled scene " + label);
  else
    services_.toast.show(ChainStore::sceneFailure(services_.chain.state()));
  return true;
}

void PresetBar::step(int direction) {
  const auto& list = presets();
  if (list.empty()) return;
  int index = -1;
  if (active())
    for (size_t i = 0; i < list.size(); ++i)
      if (list[i].id == active()->id) index = static_cast<int>(i);
  const int n = static_cast<int>(list.size());
  // Wrap at the ends; with no active preset, › starts at the first, ‹ at the last.
  const int next = index < 0 ? (direction > 0 ? 0 : n - 1) : (index + direction + n) % n;
  loadAndClose(list[static_cast<size_t>(next)].id);
}

void PresetBar::loadAndClose(const juce::String& id) {
  // The id can belong to a row destroyed when the panel rebuilds.
  const juce::String presetId = id;
  juce::String presetName = id;
  for (const auto& preset : presets())
    if (preset.id == presetId) presetName = preset.name;
  closePanels();
  if (beforeLoad) beforeLoad();
  const bool loaded = services_.presets.load(presetId);
  help::announce((loaded ? "Preset selected: " : "Could not load preset: ") + presetName);
}

int PresetBar::pcLabelWidth(int pc) {
  // Rounded up: a box narrower than the text draws as "PC...".
  return static_cast<int>(std::ceil(Fonts::width(Fonts::mono(kPcLabelPx), "PC " + juce::String(pc))));
}

void PresetBar::openSavePanel() {
  scenePanel_->close();
  if (savePanel_->isOpen()) {
    savePanel_->close();
    return;
  }
  browsePanel_->close();
  // Prefill with the active user preset's name: saving it again is the
  // one-click "update" path (same name overwrites in place).
  juce::String prefill;
  if (active())
    for (const auto& p : presets())
      if (p.id == active()->id && !p.factory) prefill = p.name;
  savePanel_->show(prefill);
}

void PresetBar::openBrowsePanel() {
  scenePanel_->close();
  if (browsePanel_->isOpen()) {
    browsePanel_->close();
    return;
  }
  savePanel_->close();
  browsePanel_->show();
}

void PresetBar::closePanels() {
  scenePanel_->close();
  savePanel_->close();
  browsePanel_->close();
}

void PresetBar::paint(juce::Graphics& g) {
  // The ‹ name › pill: SEGMENTED_TRACK fill, radius 8.
  paint::fill(g, juce::Rectangle<float>(0, 0, kPillWidth, kHeight), 8.0f, theme::kSegmentedTrack);
}

void PresetBar::resized() {
  auto pill = getLocalBounds().removeFromLeft(kPillWidth).reduced(4, 0);
  prev_->setBounds(pill.removeFromLeft(22));
  next_->setBounds(pill.removeFromRight(22));
  name_->setBounds(pill);
  save_.setBounds(kPillWidth + 8, (kHeight - 28) / 2, 28, 28);
  newButton_.setBounds(kPillWidth + 8 + 28 + 8, (kHeight - 28) / 2, 28, 28);
  if (sceneButton_->isVisible()) sceneButton_->setBounds(getLocalBounds().removeFromRight(kSceneWidth));
}

}  // namespace t3k::ui
