#include "EqMatchView.h"

#include "core/EqMath.h"
#include "core/Paint.h"
#include "services/AudioClip.h"
#include "views/settings/SettingsScreen.h"

namespace t3k::ui {
namespace {

// Keep file reads and both transforms off the chain and message threads.
template <typename Work, typename Reply>
void measure(juce::ThreadPool& worker, AsyncScope& scope, Work work, Reply reply) {
  worker.addJob([work = std::move(work), done = scope.wrap(std::move(reply))] {
    auto result = work();
    juce::MessageManager::callAsync([done, result = std::move(result)]() mutable { done(std::move(result)); });
  });
}

constexpr int kDivider = 470;
constexpr int kLeft = kDivider + 24;
constexpr int kRight = eq::kGraphW - 24;
constexpr int kLabel = 170;
constexpr auto kChanged = "The block changed. Listen again.";
}  // namespace

EqMatchView::EqMatchView(Services& services, std::string blockId)
    : services_(services), blockId_(std::move(blockId)),
      amount_(Knob::Options{.label = "Amount", .defaultValue = 0.6f, .help = help::Key::eqAmount}),
      compare_({{"A Original", help::Key::eqOriginal}, {"B Matched", help::Key::eqMatched}}, SegmentedText::armed()),
      smoothing_({{"Fine", "Fine: smooth over a third of an octave.", nullptr, 0},
                  {"Mid", "Mid: smooth over two thirds of an octave.", nullptr, 0},
                  {"Wide", "Wide: smooth over one octave.", nullptr, 0}}, SegmentedText::armed()),
      limit_({{"3 dB", "3 dB: subtle correction.", nullptr, 0},
              {"6 dB", "6 dB: moderate correction.", nullptr, 0},
              {"9 dB", "9 dB: stronger correction.", nullptr, 0}}, SegmentedText::armed()) {
  a11y::makeGroup(*this, "Match EQ");
  setOpaque(true);
  for (auto* control : std::initializer_list<juce::Component*>{
           &load_, &listen_, &amount_, &compare_, &smoothing_, &limit_, &protect_, &cancel_, &apply_})
    addAndMakeVisible(control);
  load_.setHelpText(help::text(help::Key::eqReference));
  load_.onClick = [this] { browse(); };
  listen_.setHelpText(help::text(help::Key::eqListen));
  listen_.onClick = [this] { listen(); };
  amount_.setValue(static_cast<float>(options_.amount));
  amount_.onChange = [this](float value) {
    options_.amount = value;
    updatePreview();
    repaint();
  };
  compare_.onCellClick = [this](int index) {
    matched_ = index == 1;
    updatePreview();
  };
  smoothing_.select(1);
  smoothing_.onCellClick = [this](int index) {
    smoothing_.select(index);
    options_.smoothingOctaves = (index + 1) / 3.0;
    updatePreview();
  };
  limit_.select(1);
  limit_.onCellClick = [this](int index) {
    limit_.select(index);
    options_.limitDb = 3.0 * (index + 1);
    updatePreview();
  };
  protect_.setTitle("Protect bass");
  protect_.setHelpText(help::text(help::Key::eqProtect));
  protect_.setValue(options_.protectBass, false);
  protect_.onChange = [this](bool protect) {
    options_.protectBass = protect;
    updatePreview();
  };
  cancel_.setHelpText(help::text(help::Key::eqCancel));
  apply_.setHelpText(help::text(help::Key::eqApply));
  cancel_.onClick = [this] { close(false); };
  apply_.onClick = [this] { close(true); };
  discard();
  status_ = "Play a similar phrase for three seconds.";
  services_.clock.addListener(this);
}

EqMatchView::~EqMatchView() {
  stopWatching();
  services_.clock.removeListener(this);
  discard();
}

// Swap, sign-in and the tuner hide the main screen without destroying the
// card or editing the chain. JUCE sends visibility changes to that ancestor
// alone. Observe them synchronously, including when a hidden editor stops
// the UI clock and when the testbed has no native peer.
void EqMatchView::parentHierarchyChanged() {
  stopWatching();
  for (auto* parent = getParentComponent(); parent; parent = parent->getParentComponent()) {
    ancestors_.emplace_back(parent);
    parent->addComponentListener(this);
  }
  if (ancestors_.empty()) cancelHidden();
}

void EqMatchView::stopWatching() {
  for (auto& parent : ancestors_)
    if (parent != nullptr) parent->removeComponentListener(this);
  ancestors_.clear();
}

void EqMatchView::visibilityChanged() { componentVisibilityChanged(*this); }

void EqMatchView::componentVisibilityChanged(juce::Component& component) {
  if (!component.isVisible() || (component.getPeer() && !component.isShowing())) cancelHidden();
}

void EqMatchView::componentChildrenChanged(juce::Component& component) {
  // Settings covers the column without changing its visibility flag.
  if (!take_ && !loading_) return;
  for (auto* child : component.getChildren())
    if (dynamic_cast<SettingsScreen*>(child)) return cancelHidden();
}

void EqMatchView::cancelHidden() {
  if (!take_ && !loading_) return;
  if (loading_) name_.clear();
  discard();  // Also invalidate worker replies already on the message queue.
  status_ = reference_ ? "Listen again to compare the recordings." : "Choose a reference recording.";
  repaint();
}

void EqMatchView::discard() {
  scope_.reset();
  if (take_) services_.backend.finishEqMatch(blockId_, take_, false);
  take_.reset();
  source_.reset();
  curve_.clear();
  loading_ = analysing_ = matched_ = false;
  compare_.select(0);
  compare_.setEnabled(false);
  compare_.setAlpha(theme::kDisabledOpacity);
  apply_.setEnabled(false);
  listen_.setEnabled(reference_.has_value());
}

void EqMatchView::close(bool apply) {
  if (apply && !services_.backend.finishEqMatch(blockId_, take_, true)) {
    discard();
    return status(kChanged);
  }
  if (apply) take_.reset();
  discard();
  if (apply) {
    services_.chain.refresh();
    services_.toast.show("EQ applied. Undo to restore the original.");
  }
  // The card destroys this view on close. Let the button callback unwind.
  juce::MessageManager::callAsync(scope_.wrap([this, apply] {
    if (auto callback = onClose) callback(apply);
  }));
}

void EqMatchView::status(juce::String text) {
  if (text != status_) help::announce(text);
  status_ = std::move(text);
  repaint();
}

void EqMatchView::browse() {
  if (chooser_) return;
  juce::Component* parent = nullptr;
#if JUCE_IOS
  if (juce::SystemStats::isRunningInAppExtensionSandbox()) parent = getTopLevelComponent();
#endif
  chooser_ = std::make_unique<juce::FileChooser>("Choose an EQ reference", juce::File{}, AudioClip::wildcard(),
                                                 true, false, parent);
  chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                        [self = juce::Component::SafePointer<EqMatchView>(this)](const juce::FileChooser& chooser) {
    const auto picked = chooser.getURLResults();
    juce::MessageManager::callAsync([self, picked] {
      if (self == nullptr) return;
      self->chooser_.reset();
      if (!picked.isEmpty()) self->load(picked.getReference(0));
    });
  });
}

bool EqMatchView::isInterestedInFileDrag(const juce::StringArray& files) { return files.size() == 1; }

void EqMatchView::filesDropped(const juce::StringArray& files, int, int) {
  if (isInterestedInFileDrag(files)) load(juce::URL(juce::File(files[0])));
}

void EqMatchView::load(const juce::URL& file) {
  reference_.reset();
  discard();
  loading_ = true;
  name_ = file.getLocalFile().getFileName();
  status("Reading the reference on this device.");
  measure(worker_, scope_, [file] { return match::reference(file); }, [this](Result<match::Spectrum> result) {
    loading_ = false;
    if (!result) {
      name_.clear();
      return status(result.error);
    }
    reference_ = *result;
    listen_.setEnabled(true);
    status("Play a similar phrase for three seconds.");
  });
}

void EqMatchView::listen() {
  if (!reference_) return;
  discard();
  // The editor can still be waiting for an EQ drag to settle. Read the
  // actual bands once on Listen and let beginEqMatch reject a later edit.
  const auto matchRevision = services_.backend.eqMatchRevision();
  const auto chain = ChainState::parse(services_.backend.getChainState(-1));
  const auto* item = chain.findBlock(blockId_);
  if (!item || !item->loaded || !item->params.enabled || !item->params.eq.enabled || item->params.mix <= 0)
    return status("Enable the block and EQ, then raise Mix above zero.");
  bands_ = item->params.eq.bands;
  const bool current = services_.chain.state().revision == chain.revision;
  take_ = std::make_shared<EqMatchCapture>(chain.sampleRate, matchRevision);
  if (!current || !services_.backend.beginEqMatch(blockId_, take_)) {
    discard();
    return status(kChanged);
  }
  listen_.setEnabled(false);
  started_ = juce::Time::getMillisecondCounterHiRes();
  status(item->params.eq.pre ? "Listening before the model." : "Listening after the model.");
}

void EqMatchView::tick() {
  if (!take_) return;
  if (services_.backend.eqMatchRevision() != take_->revision) {
    discard();
    return status(kChanged);
  }
  if (analysing_ || source_) return;
  if (!take_->completed()) {
    if (juce::Time::getMillisecondCounterHiRes() - started_ > 10000) {
      discard();
      return status("No audio. Start playback and listen again.");
    }
    repaint();
    return;
  }
  analysing_ = true;
  status("Comparing the recordings.");
  measure(worker_, scope_, [take = take_] { return match::analyse(*take->completed(), take->sampleRate); },
          [this](Result<match::Spectrum> result) {
    if (!result) {
      discard();
      return status(result.error);
    }
    analysing_ = false;
    source_ = *result;
    // Listening measures only. The user chooses when to audition the result.
    matched_ = false;
    listen_.setEnabled(true);
    updatePreview();
  });
}

void EqMatchView::updatePreview() {
  if (!source_ || !take_ || !reference_) return;
  const auto result = match::fit(*reference_, *source_, bands_, take_->sampleRate, options_);
  if (!result || !services_.backend.previewEqMatch(blockId_, take_, *result, matched_)) {
    discard();
    return status(result ? kChanged : result.error);
  }
  bool changed = false;
  auto candidate = bands_;
  for (size_t i = 0; i < bands_.size(); ++i) {
    candidate[i].gainDb += (*result)[i];
    changed |= std::abs((*result)[i]) >= 0.05;
  }
  std::vector<double> hz;
  for (size_t i = 0; i < source_->size(); ++i)
    hz.push_back(eq::normToFreq((static_cast<double>(i) + 0.5) / static_cast<double>(source_->size())));
  const auto original = eq::responseDb(bands_, take_->sampleRate, hz);
  curve_ = eq::responseDb(candidate, take_->sampleRate, hz);
  for (size_t i = 0; i < curve_.size(); ++i) curve_[i] -= original[i];
  compare_.select(matched_ ? 1 : 0);
  compare_.setEnabled(true);
  compare_.setAlpha(1.0f);
  apply_.setEnabled(changed);
  status(!changed ? "No change at these settings."
                  : matched_ ? "Previewing the matched EQ." : "Select B Matched to preview the correction.");
}

void EqMatchView::resized() {
  load_.setBounds(20, 16, 130, 32);
  listen_.setBounds(20, 57, 130, 32);
  amount_.setBounds(kLeft - 8, 15, 76, Knob::heightFor(theme::kKnobSizePrimary));
  compare_.setTopLeftPosition(kRight - compare_.getWidth(), 54);
  smoothing_.setTopLeftPosition(kRight - smoothing_.getWidth(), 105);
  limit_.setTopLeftPosition(kRight - limit_.getWidth(), 139);
  protect_.setTopLeftPosition(kRight - protect_.getWidth(), 171);
  cancel_.setBounds(kLeft, 217, 132, 34);
  apply_.setBounds(kRight - 136, 217, 136, 34);
}

void EqMatchView::paint(juce::Graphics& g) {
  g.fillAll(theme::kBlack);
  g.setColour(theme::kSurface);
  g.fillRect(kDivider, 0, getWidth() - kDivider, getHeight());
  const auto font = Fonts::sans(14);
  paint::text(g, name_.isEmpty() ? "Or drop a recording here" : name_, {164, 16, 285, 32}, font, theme::kWhite);
  g.setColour(theme::kMuted);
  g.setFont(Fonts::sans(13));
  g.drawFittedText(status_, {164, 54, 285, 37}, juce::Justification::centredLeft, 2, 0.95f);
  if (take_ && !analysing_ && !source_) {
    g.setColour(theme::kBrandYellow);
    g.fillRect(164, 90, juce::roundToInt(280.0 * take_->size() / take_->frames), 2);
  }
  drawGraph(g);
  paint::text(g, "Correction", {kLeft + 100, 19, 110, 22}, font, theme::kMuted);
  paint::text(g, juce::String(juce::roundToInt(options_.amount * 100)) + "%", {kRight - 55, 19, 55, 22},
              Fonts::mono(15, true), theme::kWhite, juce::Justification::centredRight);
  paint::text(g, "Smoothing", {kLeft, 105, kLabel, 20}, font, theme::kWhite);
  paint::text(g, "Max adjustment", {kLeft, 139, kLabel, 20}, font, theme::kWhite);
  paint::text(g, "Protect bass", {kLeft, 173, kLabel, 20}, font, theme::kWhite);
}

void EqMatchView::drawGraph(juce::Graphics& g) {
  constexpr float width = kDivider - 40;
  const auto xAt = [](double hz) { return 20.0f + static_cast<float>(eq::freqToNorm(hz)) * width; };
  for (int i = 0; i < 5; ++i) {
    g.setColour(theme::kHighlight);
    g.drawHorizontalLine(129 + i * 26, 20, 20 + width);
  }
  for (const int hz : {50, 100, 250, 500, 1000, 2500, 5000, 10000}) {
    const auto x = xAt(hz);
    g.setColour(theme::kHighlight);
    g.drawVerticalLine(juce::roundToInt(x), 129, 233);
    const auto label = hz < 1000 ? juce::String(hz) : juce::String(hz / 1000.0, hz == 2500 ? 1 : 0) + "k";
    paint::text(g, label, {juce::roundToInt(x) - 20, 237, 40, 20}, Fonts::mono(11), theme::kMuted,
                juce::Justification::centred);
  }
  if (!reference_) {
    paint::fill(g, {76, 158, 318, 46}, 6, theme::kBlack);
    paint::text(g, "Match EQ", {76, 157, 318, 22}, Fonts::sans(16, true), theme::kWhite, juce::Justification::centred);
    paint::text(g, "Analyse up to 12 seconds on this device.", {76, 180, 318, 22}, Fonts::sans(13),
                theme::kMuted, juce::Justification::centred);
    return;
  }
  const auto plot = [&](const auto& spectrum, juce::Colour colour, int x, const juce::String& label) {
    g.setColour(colour);
    g.fillRect(x, 110, 16, 2);
    paint::text(g, label, {x + 23, 101, 109, 20}, Fonts::sans(13), colour);
    juce::Path line;
    for (size_t i = 0; i < spectrum.size(); ++i) {
      const auto px = 20 + width * (static_cast<float>(i) + 0.5f) / static_cast<float>(spectrum.size());
      const auto py = 129.0f - juce::jlimit(-60.0f, 0.0f, static_cast<float>(spectrum[i])) * (104.0f / 60);
      if (i == 0) line.startNewSubPath(px, py);
      else line.lineTo(px, py);
    }
    g.strokePath(line, juce::PathStrokeType(1.7f, juce::PathStrokeType::curved));
  };
  plot(*reference_, theme::kWhite, 20, "Reference");
  if (source_) {
    auto shown = *source_;
    if (matched_) {
      for (size_t i = 0; i < curve_.size(); ++i) shown[i] += curve_[i];
      const auto peak = *std::max_element(shown.begin(), shown.end());
      for (auto& db : shown) db -= peak;
    }
    plot(shown, theme::kBrandYellow, 142, matched_ ? "Matched" : "Original");
  }
  paint::text(g, "Relative dB", {345, 101, 105, 20}, Fonts::mono(11), theme::kMuted, juce::Justification::centredRight);
}

}  // namespace t3k::ui
