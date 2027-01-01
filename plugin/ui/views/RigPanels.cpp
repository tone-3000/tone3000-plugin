#include "RigPanels.h"

#include "core/Help.h"
#include "core/Paint.h"
#include "core/Theme.h"

#if JUCE_LINUX || JUCE_BSD
#include <X11/keysym.h>
#endif

namespace t3k::ui {
namespace {

using juce::String;

void background(juce::Graphics& g, juce::Component& panel) {
  const auto box = panel.getLocalBounds().toFloat();
  paint::fill(g, box, theme::kPanelCorner, theme::kPanelBg);
  paint::border(g, box, theme::kPanelCorner, theme::kBorder);
}

void field(juce::Component& parent, TextField& input, const String& label, const String& placeholder,
           juce::Rectangle<int> bounds) {
  input.setAccessibleLabel(label);
  input.setPlaceholder(placeholder);
  input.setBounds(bounds);
  parent.addAndMakeVisible(input);
}

void button(juce::Component& parent, FormButton& control, juce::Rectangle<int> bounds,
            std::function<void()> action) {
  control.onClick = std::move(action);
  control.setBounds(bounds);
  parent.addAndMakeVisible(control);
}

void caption(FormButton& control, const String& label) {
  control.setLabel(label);
  control.setTitle(label);
}

juce::Component* chooserParent(juce::Component& panel) {
  return juce::SystemStats::isRunningInAppExtensionSandbox() ? panel.getTopLevelComponent() : nullptr;
}

void profile(const String& handle) {
  if (rigs::validHandle(handle))
    juce::URL("https://www.tone3000.com/" + juce::URL::addEscapeChars(handle, false)).launchInDefaultBrowser();
}

// A row in the offline library, or the link to one source tone.
class RigRow : public Clickable {
public:
  RigRow(String title, String subtitle, bool link)
      : Clickable(title), title_(std::move(title)), subtitle_(std::move(subtitle)), link_(link) {
    setDescription(subtitle_);
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }

  void paintButton(juce::Graphics& g, bool hover, bool down) override {
    auto r = getLocalBounds().reduced(0, 2);
    if (getToggleState() || hover || down)
      paint::fill(g, r.toFloat(), 8, getToggleState() ? theme::kHighlight : theme::kSegmentedTrack);
    r.reduce(10, 4);
    paint::text(g, title_, r.removeFromTop(19), Fonts::sans(14, true), link_ ? theme::kLinkBlue : theme::kWhite);
    paint::text(g, subtitle_, r, Fonts::sans(12), theme::kMuted);
  }

private:
  String title_, subtitle_;
  bool link_;
};

String routingLabel(const rigs::Recipe& recipe) {
  const auto snapshot = recipe.preset.getChildWithName("ChainSnapshot");
  String label = recipe.stereo() ? "Stereo" : "Mono";
  if (bool(snapshot["branched"])) label << "  /  Split";
  if (bool(snapshot["merged"])) label << "  /  Merge";
  if (bool(snapshot["spreadPre"])) label << "  /  Pre";
  return label;
}

}  // namespace

ShareRigPanel::ShareRigPanel(Services& services) : services_(services) {
  setTitle("Share Rig");
  setSize(476, 312);
  field(*this, name_, "Public rig name", "Rig name", {20, 98, 436, 36});
  field(*this, creator_, "Public TONE3000 username", "Username without @", {20, 168, 210, 36});
  field(*this, style_, "Style or inspiration", "Genre or artist", {246, 168, 210, 36});
  button(*this, cancel_, {20, 252, 92, 40}, [this] { dismiss(); });
  button(*this, keep_, {156, 252, 150, 40}, [this] { save(true); });
  button(*this, export_, {318, 252, 138, 40}, [this] { save(false); });
  name_.onChange = [this](const String&) {
    keep_.setEnabled(name_.text().trim().isNotEmpty());
    export_.setEnabled(keep_.isEnabled());
  };
  for (auto* editor : {&name_, &creator_, &style_})
    editor->onEscape = [this] { dismiss(); };
  onDismiss = [this] { scope_.reset(); };
}

void ShareRigPanel::show(juce::Component& anchor) {
  scope_.reset();
  name_.setText({});
  creator_.setText({});
  style_.setText({});
  name_.onChange({});
  status_.clear();
  open(anchor, Align::left, 10, -8);
}

void ShareRigPanel::paint(juce::Graphics& g) {
  background(g, *this);
  paint::text(g, "Share Rig", {20, 16, 436, 24}, Fonts::sans(18, true), theme::kWhite);
  paint::text(g, "Export the current settings and model IDs. Model files stay here.",
              {20, 44, 436, 20}, Fonts::sans(13), theme::kMuted);
  for (const auto* input : {&name_, &creator_, &style_}) {
    const auto title = input == &name_ ? "Rig name" : input == &creator_ ? "TONE3000 handle (optional)"
                                                                         : "Style (optional)";
    paint::text(g, title, input->getBounds().translated(0, -23).withHeight(20), Fonts::sans(13, true), theme::kWhite);
  }
  paint::text(g, status_.isEmpty() ? "Anyone with the recipe can read these fields." : status_,
              {20, 213, 436, 24}, Fonts::sans(13), status_.isEmpty() ? theme::kMuted : theme::kWhite);
}

void ShareRigPanel::status(const String& text) {
  status_ = text;
  help::announce(text);
  repaint();
}

void ShareRigPanel::save(bool keep) {
  rigs::Recipe recipe;
  const auto capture = library::capture(services_.backend,
      {name_.text().trim(), creator_.text().trim(), style_.text().trim()}, recipe);
  if (capture.failed()) return status(capture.getErrorMessage());
  if (keep) {
    const auto result = library::keep(services_.backend.sharedRigDirectory(), recipe);
    return status(result.wasOk() ? "Saved to Community Rigs on this device." : result.getErrorMessage());
  }

  // iOS exports a copy of an existing document, as in preset backup.
#if JUCE_IOS
  const auto temp = std::make_shared<juce::TemporaryFile>(".t3krig");
  const auto suggested = temp->getFile();
  if (!suggested.replaceWithData(recipe.text.toRawUTF8(), recipe.text.getNumBytesAsUTF8()))
    return status("Could not prepare the recipe.");
#else
  const auto suggested = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                             .getChildFile("Shared Rig.t3krig");
#endif
  // The native picker can outlive the popover. Limit just the status
  // message to this opening of the panel so the export can still finish.
  auto report = scope_.wrap([this](const String& message) { status(message); });
  chooser_ = std::make_unique<juce::FileChooser>("Export Rig", suggested, "*.t3krig", true, false, chooserParent(*this));
  chooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
                            juce::FileBrowserComponent::warnAboutOverwriting,
      [report,
#if JUCE_IOS
       temp
#else
       text = recipe.text
#endif
      ](const juce::FileChooser& picker) {
        if (picker.getURLResult().isEmpty()) return;
#if JUCE_IOS
        juce::ignoreUnused(temp);
#else
        auto file = picker.getResult();
        if (file.getFileExtension().isEmpty()) {
          file = file.withFileExtension("t3krig");
          if (file.exists()) return report("File already exists. Choose another name.");
        }
        if (!file.hasFileExtension("t3krig")) return report("Choose a filename ending in .t3krig.");
        if (!file.replaceWithData(text.toRawUTF8(), text.getNumBytesAsUTF8()))
          return report("Could not save the recipe.");
#endif
        report("Recipe exported. Send the .t3krig file to share it.");
      });
}

CommunityRigsPanel::CommunityRigsPanel(Services& services)
    : services_(services), resolver_(services.session, services.backend) {
  setTitle("Community Rigs");
  setSize(694, 425);
  field(*this, search_, "Search community rigs", "Rig, creator, style", {18, 68, 172, 34});
  search_.setPadding(8, 10, 27);
  search_.setClearButton(15, 8);
  search_.onChange = [this](const String&) { rebuild(); };
  search_.onEscape = [this] { dismiss(); };
  button(*this, filterButton_, {198, 68, 76, 34}, [this] {
    filter_ = filter_ == "All" ? "Mono" : filter_ == "Mono" ? "Stereo" : "All";
    caption(filterButton_, filter_);
    rebuild();
  });
  filterButton_.setHelpText("Filter by channel layout. Cycle through All, Mono and Stereo.");
  button(*this, open_, {470, 15, 110, 36}, [this] { choose(); });
  button(*this, close_, {590, 15, 84, 36}, [this] { dismiss(); });
  button(*this, creator_, {302, 99, 363, 22}, [this] {
    if (const auto* rig = selected()) profile(rig->credits.creator);
  });
  creator_.setHelpText("Open the supplied profile on TONE3000. Authorship is unverified.");
  button(*this, store_, {302, 366, 143, 40}, [this] { store(); });
  // Preparation can finish between pressing Cancel and releasing it.
  const juce::Rectangle<int> actionBounds{457, 366, 217, 40};
  button(*this, prepare_, actionBounds, [this] { prepare(); });
  button(*this, cancel_, actionBounds, [this] { if (downloading_) select(selection_); });
  button(*this, load_, actionBounds, [this] { load(); });
  listView_.setViewedComponent(&list_, false);
  listView_.setBounds(18, 112, 256, 294);
  addAndMakeVisible(listView_);
  detailView_.setViewedComponent(&details_, false);
  detailView_.setBounds(292, 153, 383, 153);
  addAndMakeVisible(detailView_);
  onDismiss = [this] { stop(); };
}

bool CommunityRigsPanel::keyPressed(const juce::KeyPress& key) {
  if (returnHeld_ && key.isKeyCode(juce::KeyPress::returnKey)) return true;
  return Popover::keyPressed(key);
}

bool CommunityRigsPanel::keyStateChanged(bool down) {
  if (down || !returnHeld_ || juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::returnKey)) return false;
#if JUCE_LINUX || JUCE_BSD
  // JUCE maps both Enter keys to Return for presses, but X11 tracks them separately.
  if (juce::KeyPress::isKeyCurrentlyDown(XK_KP_Enter)) return false;
#endif
  returnHeld_ = false;
  return false;
}

void CommunityRigsPanel::focusOfChildComponentChanged(FocusChangeType) {
  if (!hasKeyboardFocus(true)) returnHeld_ = false;
}

void CommunityRigsPanel::stop() {
  returnHeld_ = false;
  resolver_.cancel();
  scope_.reset();
  apply_ = {};
  downloading_ = false;
  close();
}

void CommunityRigsPanel::show(juce::Component& anchor) {
  stop();
  search_.setText({});
  filter_ = "All";
  caption(filterButton_, filter_);
  open(anchor, Align::left, 10, -175);
  refresh();
}

void CommunityRigsPanel::refresh() {
  scope_.reset();
  shelf_.clear();
  pendingCopy_ = false;
  rebuild();
  open_.setEnabled(false);
  status("Reading your library.");
  auto loaded = scope_.wrap([this](library::Shelf shelf) {
    open_.setEnabled(true);
    shelf_ = std::move(shelf);
    rebuild();
  });
  const auto dir = services_.backend.sharedRigDirectory();
  if (!juce::Thread::launch([dir, loaded] {
        juce::MessageManager::callAsync([loaded, shelf = library::scan(dir)]() mutable { loaded(std::move(shelf)); });
      })) {
    open_.setEnabled(true);
    status("Could not read the library. You can still open a recipe.");
  }
}

const rigs::Recipe* CommunityRigsPanel::selected() const {
  return selection_ < 0 ? nullptr : &shelf_[static_cast<size_t>(selection_)];
}

void CommunityRigsPanel::rebuild() {
  rows_.clear();
  int first = -1;
  for (size_t i = 0; i < shelf_.size(); ++i) {
    const auto& rig = shelf_[i];
    if (!rig.matches(search_.text(), filter_)) continue;
    if (first < 0) first = static_cast<int>(i);
    auto info = pendingCopy_ && i == 0 ? String("Preview") : routingLabel(rig);
    if (rig.credits.style.isNotEmpty()) info << "  /  " << rig.credits.style;
    if (rig.credits.creator.isNotEmpty()) info << "  /  @" << rig.credits.creator;
    auto* row = rows_.add(new RigRow(rig.credits.name, info, false));
    row->setComponentID(String(static_cast<int>(i)));
    row->onClick = [this, i] { select(static_cast<int>(i)); };
    row->setBounds(0, (rows_.size() - 1) * 51, 256, 51);
    list_.addAndMakeVisible(row);
  }
  list_.setSize(256, rows_.size() * 51);
  listView_.setViewPosition(0, 0);
  select(first);
}

void CommunityRigsPanel::select(int index) {
  resolver_.cancel();
  downloading_ = confirmingRemove_ = false;
  apply_ = {};
  selection_ = index;
  for (auto* row : rows_)
    row->setToggleState(row->getComponentID().getIntValue() == index, juce::dontSendNotification);
  status_.clear();
  updatePreview();
}

void CommunityRigsPanel::updatePreview() {
  const auto* rig = selected();
  store_.setVisible(rig != nullptr);
  // An Enter meant for Cancel must never activate Load when preparation finishes.
  if (rig && !apply_ && (prepare_.hasKeyboardFocus(false) || cancel_.hasKeyboardFocus(false))) {
    auto& action = downloading_ ? cancel_ : prepare_;
    action.setVisible(true);
    action.grabKeyboardFocus();
  }
  prepare_.setVisible(rig && !downloading_ && !apply_);
  cancel_.setVisible(rig && downloading_);
  load_.setVisible(rig && apply_);
  creator_.setVisible(rig != nullptr && rig->credits.creator.isNotEmpty());
  detailView_.setVisible(rig != nullptr);
  links_.clear();
  repaint();
  if (!rig) return;
  caption(creator_, "@" + rig->credits.creator + "  (unverified)");
  caption(store_, pendingCopy_ && selection_ == 0 ? "Keep in Library" : confirmingRemove_ ? "Remove Copy" : "Remove");
  caption(prepare_, rig->blocks.empty() ? "Prepare Rig" : "Download Models");

  int y = 0;
  for (size_t i = 0; i < rig->blocks.size(); ++i) {
    const auto& block = rig->blocks[i];
    const int id = block["toneId"];
    const auto lane = block.getParent().getType().toString();
    const auto side = lane == "HeadChainBlocks" ? "Head" : lane == "TailChainBlocks" ? "Tail"
                    : lane == "RightChainBlocks" ? "R" : "L";
    const auto* tone = i < resolver_.tones().size() ? &resolver_.tones()[i] : nullptr;
    const auto title = String(side) + "   " + (tone ? tone->title : block["type"].toString().toUpperCase() +
                                               " tone " + String(id));
    String info = "Model " + block["activeModelId"].toString();
    if (tone && tone->user) info << "  /  @" << tone->user->username;
    info << "  /  " << (bool(block["enabled"]) ? String(juce::roundToInt(double(block["mix"]) * 100)) + "% wet"
                                               : String("Bypassed"));
    auto* link = links_.add(new RigRow(title, info, true));
    link->setBounds(0, y, 383, 51);
    link->setHelpText("Open this tone and creator on TONE3000.");
    link->onClick = [id] {
      juce::URL("https://www.tone3000.com/tones/" + String(id)).launchInDefaultBrowser();
    };
    details_.addAndMakeVisible(link);
    y += 51;
  }
  details_.setSize(383, y);
  detailView_.setViewPosition(0, 0);
}

void CommunityRigsPanel::paint(juce::Graphics& g) {
  background(g, *this);
  paint::text(g, "Community Rigs", {19, 13, 410, 23}, Fonts::sans(18, true), theme::kWhite);
  paint::text(g, "On this device  /  " + String(static_cast<int>(shelf_.size()) - int(pendingCopy_)) + " saved",
              {20, 36, 410, 18}, Fonts::sans(12), theme::kMuted);
  g.setColour(theme::kBorder);
  g.fillRect(286, 68, 1, 338);
  auto message = status_;
  if (const auto* rig = selected()) {
    paint::text(g, rig->credits.name, {302, 66, 371, 29}, Fonts::sans(18, true), theme::kWhite);
    if (rig->credits.creator.isEmpty())
      paint::text(g, "No creator supplied", {302, 99, 371, 22}, Fonts::sans(13), theme::kMuted);
    auto description = routingLabel(*rig) + "  /  " + String(static_cast<int>(rig->blocks.size())) + " models";
    if (rig->credits.style.isNotEmpty()) description << "  /  " << rig->credits.style;
    paint::text(g, description, {302, 125, 371, 20}, Fonts::sans(13), theme::kMuted);
    if (rig->blocks.empty())
      paint::text(g, "This recipe contains controls only.", {302, 166, 371, 24}, Fonts::sans(14), theme::kWhite);
    if (message.isEmpty())
      message = rig->blocks.empty() ? "You can prepare this rig offline."
                                    : "Download the listed models from TONE3000 before loading. Your current rig keeps playing.";
  } else {
    paint::text(g, shelf_.empty() ? "No saved rigs" : "No matches", {28, 121, 227, 24}, Fonts::sans(14), theme::kMuted);
    paint::text(g, "Open a shared .t3krig file", {302, 78, 368, 26}, Fonts::sans(17, true), theme::kWhite);
    paint::text(g, "Preview the recipe here. Keep a copy to browse offline.",
                {302, 111, 368, 22}, Fonts::sans(13), theme::kMuted);
  }
  g.setColour(theme::kWhite);
  g.setFont(Fonts::sans(13));
  g.drawFittedText(message, 302, 312, 372, 46, juce::Justification::centredLeft, 3, 1.0f);
}

void CommunityRigsPanel::status(const String& text) {
  status_ = text;
  help::announce(text);
  repaint();
}

void CommunityRigsPanel::choose() {
  select(selection_);
  chooser_ = std::make_unique<juce::FileChooser>("Open a Rig", juce::File{}, "*.t3krig", true, false,
                                                chooserParent(*this));
  chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
      scope_.wrap([this](const juce::FileChooser& picker) {
        const auto url = picker.getURLResult();
        if (url.isEmpty()) return;
        rigs::Recipe recipe;
        const auto result = library::read(url, recipe);
        if (result.failed()) return status(result.getErrorMessage());
        if (pendingCopy_) shelf_.erase(shelf_.begin());
        pendingCopy_ = true;
        shelf_.insert(shelf_.begin(), std::move(recipe));
        search_.setText({});
        filter_ = "All";
        caption(filterButton_, filter_);
        rebuild();
      }));
}

void CommunityRigsPanel::store() {
  const auto* rig = selected();
  if (!rig) return;
  const bool keep = pendingCopy_ && selection_ == 0;
  if (!keep && !confirmingRemove_) {
    select(selection_);
    confirmingRemove_ = true;
    updatePreview();
    return status("Remove this recipe from the device? The original file and saved presets will stay.");
  }
  const auto dir = services_.backend.sharedRigDirectory();
  const auto result = keep ? library::keep(dir, *rig) : library::forget(dir, *rig);
  if (result.failed()) return status(result.getErrorMessage());
  refresh();
}

void CommunityRigsPanel::load() {
  if (!apply_) return;
  auto apply = std::move(apply_);
  if (!apply()) {
    select(selection_);
    return status("Audio settings changed. Prepare the rig again. Your current rig is unchanged.");
  }
  stop();
  if (onLoaded) onLoaded();
  services_.chain.refresh();
  services_.toast.show("Rig loaded. Save a preset to play offline.");
}

void CommunityRigsPanel::prepare() {
  const auto* rig = selected();
  if (!rig || downloading_ || apply_) return;
  confirmingRemove_ = false;
  downloading_ = true;
  updatePreview();
  status(rig->blocks.empty() ? "Preparing rig." : "Checking and downloading models from TONE3000.");
  resolver_.start(*rig, [this](String error, Backend::RigAction apply) {
    downloading_ = false;
    apply_ = std::move(apply);
    updatePreview();
    status(apply_ ? "Load Rig replaces your current chain and controls. Save any changes you want to keep first." : error);
  });
}

}  // namespace t3k::ui
