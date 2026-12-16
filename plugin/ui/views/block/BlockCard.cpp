#include "BlockCard.h"

#include "widgets/Accessible.h"

#include <algorithm>

#include "core/CustomIcons.h"
#include "core/EffectScale.h"
#include "core/Fonts.h"
#include "core/Icons.h"
#include "core/KnobScale.h"
#include "core/Paint.h"
#include "T3kConfig.h"
#include "core/Theme.h"
#include "core/EqMath.h"
#include "widgets/form/SelectField.h"

namespace t3k::ui {

namespace {
constexpr int kHeaderGap = 24;
constexpr int kBodyGap = 24;
constexpr int kImageSize = 192;
constexpr int kImageSizeInfo = 160;
constexpr int kImageRadius = 8;
constexpr int kRailMeterLength = 160;
constexpr int kRailGap = 12;
constexpr int kStereoMeterPitch = 8;  // a stereo IR's two Out columns, centre to centre
constexpr int kNormalizeGap = 10;
constexpr int kInfoBottomPad = 24;
constexpr int kEqPillPadX = 12, kEqPillPadY = 4, kEqPillGap = 16;
constexpr int kSelectHeight = 36;
constexpr float kImageBusyOpacity = 0.35f;
const juce::Colour kNestedTrack(118, 118, 128);

Knob::Options trimKnob(const char* label, const KnobScale& scale, float defaultValue, help::Key help) {
  Knob::Options o;
  o.label = label;
  o.size = theme::kKnobSizeSecondary;
  o.thumb = Knob::Thumb::secondary;
  o.scale = &scale;
  o.defaultValue = defaultValue;
  o.help = help;
  o.labelOnTop = true;
  return o;
}

// Centre `child` horizontally in a column and pin its bottom to `bottom`.
void pinBottom(juce::Component& child, int columnX, int columnW, int bottom) {
  child.setTopLeftPosition(columnX + (columnW - child.getWidth()) / 2, bottom - child.getHeight());
}
}  // namespace

// A slot owns the scale its knob points to. Named choices use the native
// picker so a beat division is always visible and never entered as a number.
class BlockCard::EffectSlot final : public juce::Component {
public:
  EffectSlot(BlockCard& card, const EffectControl& c) : card_(card), control_(c) {
    if (c.member == &EffectParams::fxSync || c.member == &EffectParams::fxHost) {
      choice_ = std::make_unique<SelectField>(c.label);
      std::vector<SelectField::Option> options;
      for (int i = juce::roundToInt(c.min); i <= juce::roundToInt(c.max); ++i)
        options.push_back({juce::String(i), effectValueText(c, static_cast<float>(i)), {}});
      choice_->setOptions(std::move(options));
      choice_->setComponentID(c.key);
      choice_->setHelpText(juce::String::fromUTF8(c.hint));
      choice_->onChange = [this](const juce::String& value) { change(value.getIntValue()); };
      addAndMakeVisible(*choice_);
    } else {
      scale_ = effectKnobScale(c);
      Knob::Options o;
      o.label = c.label;
      o.scale = &scale_;
      o.defaultValue = normalise(c.initial);
      if (c.min < 0 && juce::approximatelyEqual(-c.min, c.max)) o.variant = Knob::Variant::bipolar;
      if (c.step > 0) o.steps = 1 + juce::roundToInt((c.max - c.min) / c.step);
      knob_ = std::make_unique<Knob>(o);
      knob_->setComponentID(c.key);
      knob_->setHelpText(help::effectKnob(c.label, c.hint));
      knob_->onChange = [this](float n) { change(scale_.toDisplay(n) / effectUnits(control_)); };
      addAndMakeVisible(*knob_);
    }
  }

  bool advanced() const { return control_.advanced; }
  bool isSync() const { return control_.member == &EffectParams::fxSync; }

  void sync(const EffectParams& params) {
    const auto value = params.*control_.member;
    if (choice_) {
      choice_->setValue(juce::String(juce::roundToInt(value)));
      return;
    }
    knob_->setValue(normalise(value));
    if (control_.member != &EffectParams::fxTime) return;

    // Sync temporarily takes over from Time. Keep the free time intact.
    const bool manual = params.fxSync < 1;
    knob_->setEnabled(manual);
    knob_->setInterceptsMouseClicks(manual, manual);
    knob_->setAlpha(manual ? 1.0f : theme::kDisabledOpacity);
    setHelpText(manual ? juce::String() : help::text(help::Key::fxTimeSynced));
  }

  void visibilityChanged() override {
    if (knob_) knob_->setVisible(isVisible());
    if (choice_ && !isVisible()) choice_->close();
  }

  void resized() override {
    if (knob_) knob_->setBounds(getLocalBounds());
    if (choice_) {
      const auto face = getLocalBounds().removeFromTop(theme::kKnobSizePrimary);
      choice_->setBounds(face.withSizeKeepingCentre(104, 32));
    }
  }

  void paint(juce::Graphics& g) override {
    if (!choice_) return;
    g.setFont(Fonts::sans(Knob::kLabelSize));
    g.setColour(theme::kGray);
    const auto slot = getLocalBounds().withTrimmedBottom(Knob::kEditorOverflow).removeFromBottom(Knob::kLabelSlot);
    g.drawText(control_.label, slot, juce::Justification::centred, false);
  }

private:
  float normalise(float value) const {
    return static_cast<float>(scale_.fromDisplay(value * effectUnits(control_)));
  }

  void change(double value) {
    auto& block = card_.block_;
    auto& params = block.params.effectParams;
    if (!setEffectParam(params, block.effect, control_.key, value)) return;
    // The chain revision is deferred until the gesture settles.
    if (choice_) card_.syncEffectControls();
    else card_.image_.setEffect(block);
    card_.services_.chain.setBlockParam(block.blockId, control_.key, static_cast<double>(params.*control_.member));
  }

  BlockCard& card_;
  const EffectControl& control_;
  KnobScale scale_;
  std::unique_ptr<Knob> knob_;
  std::unique_ptr<SelectField> choice_;
};

// Calibration gauge: an indicator, not a button. White when the loaded
// model carries calibration data, GRAY when it doesn't.
class BlockCard::Indicator : public juce::Component {
public:
  Indicator() { setSize(theme::kIconBoxSize, theme::kIconBoxSize); }
  void set(bool active) {
    active_ = active;
    setHelpText(help::text(active ? help::Key::blockCalibrated : help::Key::blockUncalibrated));
    repaint();
  }
  void paint(juce::Graphics& g) override {
    Icons::draw(g, Icon::Gauge, juce::Rectangle<float>(theme::kIconSize, theme::kIconSize).withCentre(getLocalBounds().toFloat().getCentre()),
                active_ ? theme::kWhite : theme::kGray);
  }

private:
  bool active_ = false;
};

// An IR block's stereo/mono state (ChainItem::irImage): two circles for
// stereo, one for mono. A button where the choice is the user's, an indicator
// otherwise. Spread builds its image from the left channel, so while it is on
// every IR reads mono and there is nothing to choose.
class BlockCard::IrImageButton : public Clickable {
public:
  IrImageButton() { setSize(theme::kIconBoxSize, theme::kIconBoxSize); }

  void set(IrImage image, bool spread) {
    const bool choice = (image == IrImage::stereo || image == IrImage::monoUser) && !spread;
    stereo_ = choice && image == IrImage::stereo;
    setEnabled(choice);
    setMouseCursor(choice ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
    setHelpText(help::text(helpKey(image, spread)));
    repaint();
  }

  void paintButton(juce::Graphics& g, bool, bool) override {
    const auto box = getLocalBounds().toFloat();
    // Mono by choice looks like a switched-off button; mono by circumstance is just a gray glyph.
    if (isEnabled() && !stereo_) paint::fill(g, box, theme::kIconBoxRadius, theme::kHighlight);
    const auto glyph = juce::Rectangle<float>(stereo_ ? 17.4f : 12.0f, 12.0f).withCentre(box.getCentre());
    Icons::draw(g, stereo_ ? custom_icons::kStereoCircles : custom_icons::kCircleBold, glyph,
                stereo_ ? theme::kWhite : theme::kGray);
  }

private:
  static help::Key helpKey(IrImage image, bool spread) {
    switch (image) {
      case IrImage::stereo: return spread ? help::Key::irMonoSpread : help::Key::irStereo;
      case IrImage::monoUser: return spread ? help::Key::irMonoSpread : help::Key::irMonoUser;
      case IrImage::monoNamAfter: return help::Key::irMonoNamAfter;
      case IrImage::monoStereoChains: return help::Key::irMonoStereoChains;
      case IrImage::monoDualMono: return help::Key::irMonoDualMono;
      case IrImage::monoOutput: return help::Key::irMonoOutput;
      case IrImage::monoFile:
      case IrImage::none: break;
    }
    return help::Key::irMonoFile;
  }

  bool stereo_ = false;
};

BlockCard::BlockCard(Services& services, const ChainItem& block, bool namDownstream)
    : services_(services),
      block_(services.identity.shown(block)),
      namDownstream_(namDownstream),
      calibrateInput_(services.backend, "calibrateInput"),
      spreadEnabled_(services.backend, "spreadEnabled"),
      inMeter_(services.meters, MeterStore::blockInId(block.blockId), kRailMeterLength, /*vertical=*/true),
      outMeter_(services.meters, MeterStore::blockOutId(block.blockId), kRailMeterLength, /*vertical=*/true),
      outMeterR_(services.meters, MeterStore::blockOutId(block.blockId, MeterStore::Channel::right), kRailMeterLength,
                 /*vertical=*/true),
      in_(trimKnob("In", scales::gainDb(), 0.5f, help::Key::blockIn)),
      out_(trimKnob("Out", scales::gainDb(), 0.5f, help::Key::blockOut)),
      mix_(trimKnob("Mix", scales::percent(), defaultEffectMix(block.effect), help::Key::blockMix)),
      image_(services.images),
      meta_(services.images) {
  setOpaque(false);
  buildHeader();
  buildBody();

  if (!block_.isEffect()) {
    calibrateInput_.onChange = [this] { syncHeader(); };
    spreadEnabled_.onChange = [this] { syncFromBlock(); };
    services_.session.addListener(this);
    services_.prefs.addListener(this);
    services_.identity.addListener(this);
  }

  // Optimistic control values start from the block; native converges.
  enabled_ = block_.params.enabled;
  normalizeOn_ = block_.params.normalize;
  slimFull_ = isSlimSizeFull(block_.params.slimSize);
  eqOn_ = block_.params.eq.enabled;
  eqPre_ = block_.params.eq.pre;
  syncFromBlock();

  // Expand: orphan nothing yet, fetch the latest tone in the background
  // (metadata re-sync + info pre-warm).
  if (!block_.isEffect()) {
    if (inCatalog() && authenticated()) fetchInfo(/*background=*/true);
    fetchModels();
  }

  setSize(kWidth, kHeight);
}

BlockCard::~BlockCard() {
  if (block_.isEffect()) return;
  services_.identity.removeListener(this);
  services_.prefs.removeListener(this);
  services_.session.removeListener(this);
}

// Construction
void BlockCard::buildHeader() {
  pre_.setToggleable(true);
  power_.onClick = [this] {
    enabled_ = !enabled_;
    services_.chain.setBlockParam(block_.blockId, "enabled", enabled_);
    power_.setOn(enabled_);
    body_.setOff(!enabled_);
  };
  addAndMakeVisible(power_);

  calibration_ = std::make_unique<Indicator>();
  addChildComponent(*calibration_);

  addAndMakeVisible(eqPill_);
  eqPill_.setInterceptsMouseClicks(false, true);
  eqPower_.onClick = [this] {
    eqOn_ = !eqOn_;
    services_.chain.setBlockEqEnabled(block_.blockId, eqOn_);
    syncHeader();
    if (eqEditor_) eqEditor_->setEqEnabled(eqOn_);
  };
  eqPill_.addChildComponent(eqPower_);
  pre_.onClick = [this] {
    eqPre_ = !eqPre_;
    services_.chain.setBlockEqPre(block_.blockId, eqPre_);
    pre_.setArmed(eqPre_);
  };
  preGroup_.addAndMakeVisible(pre_);
  preGroup_.setSize(pre_.getWidth(), pre_.getHeight());
  eqPill_.addChildComponent(preGroup_);

  auto viewStyle = SegmentedText::selection();
  viewStyle.track = kNestedTrack.withAlpha(0.24f);
  eqView_ = std::make_unique<SegmentedText>(
      std::vector<SegmentedText::Cell>{
          {"Sliders", help::text(help::Key::eqSlidersView), custom_icons::kEqSliders, 16},
          {"Curve", help::text(help::Key::eqCurveView), custom_icons::kEqCurve, 16}},
      viewStyle);
  eqView_->onCellClick = [this](int index) {
    eqViewMode_ = index == 0 ? BlockEqView::View::sliders : BlockEqView::View::graph;
    eqView_->select(index);
    if (eqEditor_) eqEditor_->setView(eqViewMode_);
  };
  eqView_->select(0);
  eqPill_.addChildComponent(*eqView_);

  eq_.onClick = [this] { setShowEq(!showEq_); };
  eqPill_.addAndMakeVisible(eq_);

  info_.onClick = [this] { setShowInfo(!showInfo_); };
  addChildComponent(info_);
  share_.onClick = [this] { share(); };
  addChildComponent(share_);
  swap_.onClick = [this] {
    if (onSwap) onSwap();
  };
  if (!block_.isEffect()) addAndMakeVisible(swap_);
  remove_.onClick = [this] { services_.chain.removeBlock(block_.blockId); };
  addAndMakeVisible(remove_);
}

void BlockCard::buildBody() {
  addAndMakeVisible(body_);

  body_.addAndMakeVisible(inMeter_);
  body_.addAndMakeVisible(outMeter_);
  body_.addChildComponent(outMeterR_);

  in_.onChange = [this](float v) { services_.chain.setBlockParam(block_.blockId, "inputGain", static_cast<double>(v)); };
  out_.onChange = [this](float v) { services_.chain.setBlockParam(block_.blockId, "outputGain", static_cast<double>(v)); };
  mix_.onChange = [this](float v) { services_.chain.setBlockParam(block_.blockId, "mix", static_cast<double>(v)); };
  for (auto* knob : {&in_, &out_, &mix_}) body_.addAndMakeVisible(*knob);

  image_.setCornerRadius(kImageRadius);
  imageFrame_.addAndMakeVisible(image_);
  body_.addAndMakeVisible(imageFrame_);
  if (block_.isEffect()) {
    buildEffectControls();
    return;
  }

  normalize_.onClick = [this] {
    normalizeOn_ = !normalizeOn_;
    services_.chain.setBlockParam(block_.blockId, "normalize", normalizeOn_);
    syncFromBlock();
  };
  normalizeWrap_.addAndMakeVisible(normalize_);
  normalizeWrap_.setSize(theme::kIconBoxSize, theme::kIconBoxSize);
  body_.addChildComponent(normalizeWrap_);

  irImage_ = std::make_unique<IrImageButton>();
  irImage_->onClick = [this] {
    services_.chain.setBlockIrStereo(block_.blockId, block_.irImage != IrImage::stereo);
  };
  body_.addChildComponent(*irImage_);

  imageFrame_.addChildComponent(loading_);
  retry_.onRetry = [this] { services_.modelLoads.retry(block_.blockId); };
  imageFrame_.addChildComponent(retry_);

  meta_.onToggleFavorite = [this] { toggleFavorite(); };
  meta_.onHeightChanged = [this] { setSize(kWidth, preferredHeight()); };
  meta_.info().onLogin = [this] {
    services_.connection.requireConnection([this] { services_.session.login(); });
  };
  meta_.info().onRetry = [this] { fetchInfo(/*background=*/false); };
  meta_.info().onOpenUrl = [](const juce::String& url) { juce::URL(url).launchInDefaultBrowser(); };
  body_.addAndMakeVisible(meta_);

  select_.onChange = [this](const juce::String& id) { switchModel(id); };
  // Opening retries a failed list fetch, so a transient failure never sticks.
  select_.onOpen = [this] {
    if (!modelsLoading_ && models_.empty()) fetchModels();
  };
  selectWrap_.addAndMakeVisible(select_);
  body_.addAndMakeVisible(selectWrap_);

  body_.addChildComponent(infoBusy_);
}

void BlockCard::buildEffectControls() {
  for (const auto& c : effectControls(effect())) {
    auto& slot = effectSlots_.emplace_back(std::make_unique<EffectSlot>(*this, c));
    body_.addChildComponent(*slot);
    slot->setVisible(!c.advanced);
  }
  advanced_ = std::make_unique<ChromeTextButton>("ADVANCED", help::Key::fxAdvanced);
  advanced_->setComponentID("fxAdvanced");
  advanced_->setTitle("Advanced");
  advanced_->setToggleable(true);
  advanced_->onClick = [this] {
    advanced_->setOpen(!advanced_->isOpen());
    advanced_->setToggleState(advanced_->isOpen(), juce::dontSendNotification);
    setBodyView();
  };
  addAndMakeVisible(*advanced_);
}

void BlockCard::syncEffectControls() {
  for (auto& slot : effectSlots_) slot->sync(block_.params.effectParams);
  image_.setEffect(block_);
}

// Sync from native
void BlockCard::setBlock(const ChainItem& raw, bool namDownstream) {
  // An identity notification may precede the chain notification. Leave a
  // change of block kind to BlockDetail, which replaces the whole card.
  if (raw.effect != effect()) return;

  // A local file wears the TONE3000 tone it matches, so finding that tone
  // (or losing it at sign-out) is a tone change like any swap.
  const ChainItem block = services_.identity.shown(raw);
  const bool toneChanged = !block.isEffect() &&
                           (block.tone.id != block_.tone.id || block.tone.local != block_.tone.local);
  block_ = block;
  namDownstream_ = namDownstream;

  // Params can change from outside (undo/redo, another editor window).
  enabled_ = block_.params.enabled;
  normalizeOn_ = block_.params.normalize;
  slimFull_ = isSlimSizeFull(block_.params.slimSize);
  eqOn_ = block_.params.eq.enabled;
  eqPre_ = block_.params.eq.pre;

  if (toneChanged) {
    // Swap: orphan any in-flight fetch, drop the stale payload, refetch.
    infoScope_.reset();
    modelsScope_.reset();
    favoriteScope_.reset();
    infoTone_.reset();
    infoError_.clear();
    infoLoading_ = false;
    favoriteOverride_.reset();
    favoriteBusy_ = false;
    models_.clear();
    modelsLoading_ = false;
    switchingModel_ = false;
    // The info view belongs to a TONE3000 tone.
    if (showInfo_ && !inCatalog()) setShowInfo(false);
    // With the info panel already open (swap from the detail view) the fetch
    // runs foreground so the panel shows its loading / error UI.
    if (inCatalog() && authenticated()) fetchInfo(/*background=*/!showInfo_);
    fetchModels();
  }
  syncFromBlock();
}

void BlockCard::syncFromBlock() {
  power_.setOn(enabled_);
  body_.setOff(!enabled_);

  in_.setValue(static_cast<float>(block_.params.inputGain));
  out_.setValue(static_cast<float>(block_.params.outputGain));
  mix_.setValue(static_cast<float>(block_.params.mix));
  if (eqEditor_) {
    eqEditor_->setBands(block_.params.eq.bands);
    eqEditor_->setEqEnabled(eqOn_);
    eqEditor_->setSampleRate(services_.chain.state().sampleRate);
  }

  if (block_.isEffect()) {
    syncEffectControls();
    syncHeader();
    return;
  }

  out_.setHelpText(help::text(isNam() || block_.irLong ? help::Key::blockOut : help::Key::blockOutIr));

  // Long (reverb-like) IRs load half wet; Alt-click reset on Mix must agree.
  // (The knob's default is fixed at construction, so the reset hook covers
  // the IR case.)
  mix_.onReset = nullptr;
  if (block_.irLong) {
    mix_.onReset = [this] {
      mix_.setValue(0.5f);
      services_.chain.setBlockParam(block_.blockId, "mix", 0.5);
    };
  }

  const bool overridden = normalizeOverridden();
  normalize_.setOn(normalizeOn_ && !overridden);
  normalize_.setEnabled(!overridden);
  normalize_.setInterceptsMouseClicks(!overridden, false);
  normalizeWrap_.setHelpText(help::text(overridden ? help::Key::blockNormalizeOverridden : help::Key::blockNormalize));
  normalizeWrap_.setMouseCursor(juce::MouseCursor::NormalCursor);
  normalizeWrap_.setVisible(showsNormalize());

  irImage_->set(block_.irImage, spreadActive());
  irImage_->setVisible(showsIrImage());
  // The Out meter follows the glyph: two columns while the IR runs stereo.
  const bool stereoOut = irRunsStereo();
  outMeter_.setId(MeterStore::blockOutId(block_.blockId,
                                         stereoOut ? MeterStore::Channel::left : MeterStore::Channel::both));
  outMeterR_.setVisible(stereoOut && body() == Body::tone);

  image_.setTone(block_.tone.artwork(), block_.tone.gear, block_.tone.local);
  const bool busy = modelBusy() || block_.loadFailed;
  image_.setAlpha(busy ? kImageBusyOpacity : 1.0f);
  loading_.setVisible(busy && !block_.loadFailed);
  retry_.setVisible(block_.loadFailed);

  syncHeader();
  syncMeta();
  syncModelSelect();
  resized();
}

void BlockCard::syncHeader() {
  // NAM size chrome: with per-block choice on, the LITE/FULL toggle; off,
  // a locked chip that only appears when the block differs from the default.
  const bool sizeControlEnabled = services_.prefs.getBool(UiPrefs::kShowBlockSizeControl, false);
  const bool defaultFull = isSlimSizeFull(services_.chain.state().namSlimSizeDefault);
  const bool showSize = isNam() && (sizeControlEnabled || slimFull_ != defaultFull);
  const int wantCells = !showSize ? 0 : sizeControlEnabled ? 2 : 1;
  // A size change re-selects the toggle but relabels (rebuilds) the chip. The
  // toggle must never be rebuilt here: its click handler calls back into this
  // through the store's synchronous refresh, and destroying it there frees the
  // closure still running (a reliable crash on Windows, where the compiler
  // reloads the captured pointer from the closure after the call).
  const int signature = wantCells * 2 + (wantCells == 1 && slimFull_ ? 1 : 0);
  if (signature != sizeSignature_) {
    sizeSignature_ = signature;
    size_.reset();
    if (wantCells == 2) {
      size_ = std::make_unique<SegmentedText>(
          std::vector<SegmentedText::Cell>{{"LITE", help::Key::blockSize}, {"FULL", help::Key::blockSize}},
          SegmentedText::selection());
      size_->onCellClick = [this](int index) {
        slimFull_ = index == 1;
        services_.chain.setBlockSlimSize(block_.blockId, slimFull_ ? kSlimSizeFull : kSlimSizeLite);
        syncHeader();
      };
    } else if (wantCells == 1) {
      // Styled like the toggle's unselected side, locked; its hint points at
      // the setting.
      size_ = std::make_unique<SegmentedText>(
          std::vector<SegmentedText::Cell>{{slimFull_ ? "FULL" : "LITE", help::Key::blockSizeChip}},
          SegmentedText::selection());
      size_->setInteractive(false);
    }
    if (size_) addAndMakeVisible(*size_);
  }
  if (wantCells == 2) size_->select(slimFull_ ? 1 : 0);

  const bool showCalibration = isNam() && calibrateInput_.boolValue();
  calibration_->setVisible(showCalibration);
  calibration_->set(block_.inputLevelDbu.has_value());

  // EQ is shaping this block's audio: powered and not flat. Optimistic power
  // so the header glow reacts to the toggle immediately.
  eq_.setArmed(eqOn_ && !block_.params.eq.isFlat());
  eq_.setOpen(showEq_);
  eqPower_.setOn(eqOn_);
  preGroup_.setOff(!eqOn_);
  pre_.setArmed(eqPre_);
  eqView_->select(eqViewMode_ == BlockEqView::View::sliders ? 0 : 1);
  for (auto* c : std::initializer_list<juce::Component*>{&eqPower_, &preGroup_, eqView_.get()}) c->setVisible(showEq_);

  info_.setVisible(inCatalog());
  info_.setOpen(showInfo_);
  share_.setVisible(inCatalog());
  layoutHeader(getLocalBounds().reduced(1).removeFromTop(kHeaderHeight));
}

void BlockCard::syncMeta() {
  meta_.setTone(block_.tone);
  ToneMeta::Counts counts;
  counts.downloads = block_.tone.downloadsCount;
  counts.favorites = favoritesCount();
  counts.favorited = favorited();
  counts.models = block_.tone.catalogModelCount();
  counts.favoriteToggle = authenticated();
  meta_.setCounts(counts);

  BlockInfoPanel::State state;
  state.authenticated = authenticated();
  state.error = infoError_;
  state.tone = infoTone_;
  state.pageUrl = tonePageUrl();
  meta_.info().setState(state);
  // Fetch in flight: the panel steps aside and the body shows BusyOverlay.
  meta_.setInfoVisible(showInfo_ && !infoLoading_);
  infoBusy_.setVisible(showInfo_ && infoLoading_);
}

void BlockCard::syncModelSelect() {
  // Local tones own their model list; catalog tones show the full catalog
  // once loaded, just the active model until then.
  std::vector<ModelSelect::Option> options;
  if (isLocal() || models_.empty()) {
    for (const auto& m : block_.tone.models) options.push_back({juce::String(m.id), m.name});
  } else {
    for (const auto& m : models_) options.push_back({juce::String(m.id), m.name});
  }
  select_.setOptions(std::move(options));
  select_.setValue(juce::String(block_.activeModelId));
  select_.setTotalCount(isLocal() ? static_cast<int>(block_.tone.models.size()) : block_.tone.catalogModelCount());
  select_.setLoading(modelsLoading_);
  // Switching catalog models re-downloads through native with a Bearer
  // token, so the picker is inert while signed out; the wrapper carries the
  // cursor and hint.
  const bool disabled = !isLocal() && !authenticated();
  select_.setDisabledLook(disabled);
  select_.setInterceptsMouseClicks(!disabled, !disabled);
  selectWrap_.setHelpText(disabled ? help::text(help::Key::modelSelectSignedOut) : juce::String());
  selectWrap_.setMouseCursor(juce::MouseCursor::NormalCursor);
}

void BlockCard::sessionChanged() {
  // Auth arrival re-runs the models fetch with the guard now open.
  if (authenticated() && models_.empty()) fetchModels();
  syncMeta();
  syncModelSelect();
}

void BlockCard::toneIdentityChanged() {
  if (const auto* block = services_.chain.state().findBlock(block_.blockId)) setBlock(*block, namDownstream_);
}

void BlockCard::prefChanged(const juce::String& key) {
  if (key == UiPrefs::kShowBlockSizeControl || key == UiPrefs::kShowBlockNormalizeControl) syncFromBlock();
}

// Derived state
bool BlockCard::showsNormalize() const {
  return body() == Body::tone && isNam() && services_.prefs.getBool(UiPrefs::kShowBlockNormalizeControl, false);
}

bool BlockCard::normalizeOverridden() const {
  // Mirrors the DSP's calibrated hand-off (Processor.cpp): calibration on,
  // sane output_level_dbu metadata, and another NAM downstream.
  const bool handOffSane = block_.outputLevelDbu && *block_.outputLevelDbu >= -60 && *block_.outputLevelDbu <= 60;
  return isNam() && calibrateInput_.boolValue() && namDownstream_ && handOffSane;
}

bool BlockCard::showsIrImage() const { return body() == Body::tone && block_.irImage != IrImage::none; }

// Spread after the chain builds its image from the left channel, so the IR's
// stereo is not heard under it. Before the chain it leaves the IR alone.
// Spread is a mono-chain feature: with stereo chains it never runs, whatever
// its parameter holds, so it takes no IR's stereo away there (an IR after a
// chain merge images like one in a mono chain). Where it stays idle on a
// mono chain (mono rig, dual mono) the IR already reports its own mono reason.
bool BlockCard::spreadActive() const {
  return outputImage(services_.chain.state(), spreadEnabled_.boolValue()) == OutputImage::spread;
}

bool BlockCard::irRunsStereo() const { return block_.irImage == IrImage::stereo && !spreadActive(); }

bool BlockCard::favorited() const {
  if (favoriteOverride_) return favoriteOverride_->on;
  if (infoTone_ && infoTone_->isFavorite) return *infoTone_->isFavorite;
  return block_.tone.isFavorite.value_or(false);
}

int BlockCard::favoritesCount() const {
  if (favoriteOverride_) return favoriteOverride_->count;
  if (infoTone_) return infoTone_->favoritesCount;
  return block_.tone.favoritesCount;
}

juce::String BlockCard::tonePageUrl() const {
  if (infoTone_ && infoTone_->url.isNotEmpty()) return infoTone_->url;
  if (block_.tone.url.isNotEmpty()) return block_.tone.url;
  return juce::String(config::kApiOrigin) + "/tones/" + juce::String(block_.tone.id);
}

// Views
void BlockCard::setShowEq(bool show) {
  showEq_ = show;
  if (show) showInfo_ = false;
  if (show && !eqEditor_) {
    eqEditor_ = std::make_unique<BlockEqView>(services_, block_.blockId);
    eqEditor_->setBands(block_.params.eq.bands);
    eqEditor_->setEqEnabled(eqOn_);
    eqEditor_->setView(eqViewMode_);
    eqEditor_->setSampleRate(services_.chain.state().sampleRate);
    body_.addAndMakeVisible(*eqEditor_);
  }
  setBodyView();
  if (showEq_ && eq_.hasKeyboardFocus(false)) {
    if (a11y::focusFirst(*eqEditor_) == nullptr) eqPower_.grabKeyboardFocus();
  }
}

void BlockCard::setShowInfo(bool show) {
  if (show == showInfo_) return;
  if (show) {
    showEq_ = false;
    showInfo_ = true;
    if (authenticated() && (!infoTone_ || infoTone_->id != block_.tone.id)) fetchInfo(/*background=*/false);
  } else {
    showInfo_ = false;
  }
  setBodyView();
  if (onInfoVisible) onInfoVisible(showInfo_);
  if (showInfo_ && !infoLoading_ && info_.hasKeyboardFocus(false)) meta_.info().focusContent();
}

void BlockCard::setBodyView() {
  const auto view = body();
  if (eqEditor_) eqEditor_->setVisible(view == Body::eq);
  for (auto* c : std::initializer_list<juce::Component*>{&inMeter_, &outMeter_, &in_, &out_, &mix_})
    c->setVisible(view == Body::tone);
  imageFrame_.setVisible(view != Body::eq);
  if (block_.isEffect()) {
    advanced_->setVisible(view == Body::tone);
    for (auto& slot : effectSlots_)
      slot->setVisible(view == Body::tone && slot->advanced() == advanced_->isOpen());
  } else {
    selectWrap_.setVisible(view == Body::tone);
    normalizeWrap_.setVisible(showsNormalize());
    irImage_->setVisible(showsIrImage());
    outMeterR_.setVisible(view == Body::tone && irRunsStereo());
    meta_.setVisible(view != Body::eq);
    syncMeta();
  }
  syncHeader();
  setSize(kWidth, preferredHeight());
  resized();
}

int BlockCard::preferredHeight() {
  if (body() != Body::info) return kHeight;
  const int metaW = kWidth - 2 - 2 * kBodyPadding - kImageSizeInfo - kBodyGap;
  const int bodyH = kBodyPadding + std::max(kImageSizeInfo, meta_.heightFor(metaW)) + kInfoBottomPad;
  return std::max(kHeight, 1 + kHeaderHeight + bodyH + 1);
}

// Layout
void BlockCard::resized() {
  auto inner = getLocalBounds().reduced(1);
  layoutHeader(inner.removeFromTop(kHeaderHeight));

  // The 275px body's last 2px hide under the card's bottom border.
  const auto bodyArea = body() == Body::info ? inner : inner.withHeight(kBodyHeight);
  body_.setBounds(bodyArea);
  const auto local = body_.getLocalBounds();
  if (eqEditor_) eqEditor_->setBounds(local);
  infoBusy_.setBounds(local);
  if (body() == Body::info)
    layoutInfoBody(local);
  else
    layoutToneBody(local);
}

void BlockCard::layoutHeader(juce::Rectangle<int> header) {
  const auto row = header.reduced(kBodyPadding, 0).withTrimmedBottom(1);  // the hairline is inside the 45
  const int cy = row.getCentreY();
  auto centreAt = [cy](juce::Component& c, int x) { c.setTopLeftPosition(x, cy - c.getHeight() / 2); };

  // Left cluster.
  int x = row.getX();
  centreAt(power_, x);
  x += power_.getWidth() + kHeaderGap;
  if (size_ && size_->isVisible()) {
    centreAt(*size_, x);
    x += size_->getWidth() + kHeaderGap;
  }
  if (calibration_->isVisible()) centreAt(*calibration_, x);

  // Right cluster, laid right to left; EQ stays rightmost in its pill so
  // opening grows left only.
  int right = row.getRight();
  for (auto* b : std::initializer_list<juce::Component*>{&remove_, &swap_, &share_, &info_}) {
    if (!b->isVisible()) continue;
    centreAt(*b, right - b->getWidth());
    right -= b->getWidth() + kHeaderGap;
  }
  if (showEq_) {
    // Pill: [power][PRE][view] EQ, padded 4/12, pulled back by its right
    // pad so EQ doesn't shift relative to info.
    const int contentW = eqPower_.getWidth() + kEqPillGap + preGroup_.getWidth() + kEqPillGap + eqView_->getWidth() +
                         kEqPillGap + eq_.getWidth();
    const int pillW = contentW + 2 * kEqPillPadX;
    const int pillH = std::max({eqPower_.getHeight(), eqView_->getHeight(), eq_.getHeight()}) + 2 * kEqPillPadY;
    eqPill_.setBounds(right + kEqPillPadX - pillW, cy - pillH / 2, pillW, pillH);
    int px = kEqPillPadX;
    const int pcy = pillH / 2;
    for (auto* c : std::initializer_list<juce::Component*>{&eqPower_, &preGroup_, eqView_.get(), &eq_}) {
      c->setTopLeftPosition(px, pcy - c->getHeight() / 2);
      px += c->getWidth() + kEqPillGap;
    }
  } else {
    eqPill_.setBounds(right - eq_.getWidth(), cy - eq_.getHeight() / 2, eq_.getWidth(), eq_.getHeight());
    eq_.setTopLeftPosition(0, 0);
    if (advanced_) centreAt(*advanced_, eqPill_.getX() - kHeaderGap - advanced_->getWidth());
  }
  eqPill_.repaint();
}

void BlockCard::layoutToneBody(juce::Rectangle<int> body) {
  const auto content = body.reduced(kBodyPadding);
  const int knobW = theme::kKnobSizeSecondary;
  const int bottom = content.getBottom();

  // In rail: meter centred in the space above the knob (gap 12).
  int x = content.getX();
  pinBottom(in_, x, knobW, bottom);
  auto meterSlot = juce::Rectangle<int>(x, content.getY(), knobW, in_.getY() - kRailGap - content.getY());
  inMeter_.setCentrePosition(meterSlot.getCentre());

  // Out rail (right-aligned): the meter stays over the Out knob whether or
  // not a button (NAM normalize, or an IR's stereo/mono) widens the bottom
  // row to its left.
  const bool normalize = normalizeWrap_.isVisible();
  const bool irImage = irImage_ && irImage_->isVisible();
  const int outRailW = knobW + (normalize || irImage ? theme::kIconBoxSize + kNormalizeGap : 0);
  const int outX = content.getRight() - outRailW;
  pinBottom(out_, content.getRight() - knobW, knobW, bottom);
  meterSlot = juce::Rectangle<int>(content.getRight() - knobW, content.getY(), knobW, out_.getY() - kRailGap - content.getY());
  const int half = outMeterR_.isVisible() ? kStereoMeterPitch / 2 : 0;
  outMeter_.setCentrePosition(meterSlot.getCentre().translated(-half, 0));
  outMeterR_.setCentrePosition(meterSlot.getCentre().translated(half, 0));
  // Bottom-aligned with the knob, nudged up to centre on the knob face.
  const int buttonY = bottom - theme::kIconBoxSize - (knobW - theme::kIconBoxSize) / 2;
  if (normalize) {
    normalizeWrap_.setTopLeftPosition(outX, buttonY);
    normalize_.setTopLeftPosition(0, 0);
  }
  if (irImage) irImage_->setTopLeftPosition(outX, buttonY);

  // Mix column.
  const int mixX = outX - kBodyGap - knobW;
  pinBottom(mix_, mixX, knobW, bottom);

  // Centre column: artwork with either effect controls or model details.
  const int centreX = x + knobW + kBodyGap;
  const int centreW = mixX - kBodyGap - centreX;
  if (block_.isEffect()) {
    if (showEq_) return;
    const int cy = content.getCentreY();
    imageFrame_.setBounds(centreX, cy - kImageSize / 2, kImageSize, kImageSize);
    image_.setBounds(imageFrame_.getLocalBounds());
    const int left = imageFrame_.getRight() + kBodyGap;
    int count = 0, lift = 0;
    for (const auto& slot : effectSlots_) {
      if (!slot->isVisible()) continue;
      ++count;
      // Leave room for Sync's dropdown below the row, even with hints hidden.
      if (slot->isSync()) lift = theme::kKnobLabelGap;
    }
    const int rows = count > 3 ? 2 : 1;
    const int columns = (count + rows - 1) / rows;
    const int height = Knob::heightFor(theme::kKnobSizePrimary);
    const int pitch = height + kBodyGap;
    const int top = cy - (height + (rows - 1) * pitch) / 2 - lift;
    int i = 0;
    for (auto& slot : effectSlots_) {
      if (!slot->isVisible()) continue;
      const int row = i / columns;
      const int width = (centreX + centreW - left) / std::min(columns, count - row * columns);
      slot->setBounds(left + (i % columns) * width, top + row * pitch, width, height);
      ++i;
    }
    return;
  }

  selectWrap_.setBounds(centreX, bottom - kSelectHeight, centreW, kSelectHeight);
  select_.setBounds(selectWrap_.getLocalBounds());

  const int metaX = centreX + kImageSize + kBodyGap;
  const int metaW = centreW - kImageSize - kBodyGap;
  const int metaH = meta_.heightFor(metaW);
  const int rowH = std::max(kImageSize, metaH);
  imageFrame_.setBounds(centreX, content.getY() + (rowH - kImageSize) / 2, kImageSize, kImageSize);
  meta_.setBounds(metaX, content.getY() + (rowH - metaH) / 2, metaW, metaH);
  image_.setBounds(imageFrame_.getLocalBounds());
  loading_.setCentrePosition(imageFrame_.getLocalBounds().getCentre());
  retry_.setCentrePosition(imageFrame_.getLocalBounds().getCentre());
}

int BlockCard::layoutInfoBody(juce::Rectangle<int> body) {
  const auto content = body.reduced(kBodyPadding, 0).withTrimmedTop(kBodyPadding);
  imageFrame_.setBounds(content.getX(), content.getY(), kImageSizeInfo, kImageSizeInfo);
  image_.setBounds(imageFrame_.getLocalBounds());
  loading_.setCentrePosition(imageFrame_.getLocalBounds().getCentre());
  retry_.setCentrePosition(imageFrame_.getLocalBounds().getCentre());
  const int metaX = content.getX() + kImageSizeInfo + kBodyGap;
  const int metaW = content.getRight() - metaX;
  const int metaH = meta_.heightFor(metaW);
  meta_.setBounds(metaX, content.getY(), metaW, metaH);
  return kBodyPadding + std::max(kImageSizeInfo, metaH) + kInfoBottomPad;
}

void BlockCard::paint(juce::Graphics& g) {
  // Header hairline (inside the 45).
  g.setColour(theme::kBorder);
  g.fillRect(1, 1 + kHeaderHeight - 1, getWidth() - 2, 1);
  if (showEq_) {
    g.setColour(theme::kSegmentedTrack);
    g.fillRoundedRectangle(eqPill_.getBounds().toFloat(), eqPill_.getHeight() / 2.0f);
  }
}

void BlockCard::paintOverChildren(juce::Graphics& g) {
  // overflow: hidden on a rounded card: the EQ backdrop bleeds edge to edge,
  // so mask the corners back to the page and draw the border on top.
  const auto r = getLocalBounds().toFloat();
  juce::Path outside;
  outside.addRectangle(r);
  outside.addRoundedRectangle(r, kRadius);
  outside.setUsingNonZeroWinding(false);
  g.setColour(theme::kBlack);
  g.fillPath(outside);
  paint::border(g, r, kRadius, theme::kBorder);
}

// TONE3000
void BlockCard::fetchInfo(bool background) {
  if (!authenticated()) return;
  if (!background) {
    infoLoading_ = true;
    infoError_.clear();
    syncMeta();
    setSize(kWidth, preferredHeight());
  }
  const int toneId = block_.tone.id;
  services_.session.getTone(
      toneId, infoScope_.wrap([this, background](Result<Tone> result) {
        if (!background) infoLoading_ = false;
        if (result) {
          // A favorite toggle in flight owns the next metadata write.
          if (!favoriteBusy_) {
            infoTone_ = *result;
            keepFreshTone();
          }
        } else if (background) {
          // Silent by design (offline, API down, tone deleted): the cached
          // tone keeps working; opening the panel refetches with its own UI.
          juce::Logger::writeToLog("Tone metadata sync skipped: " + result.error);
        } else {
          juce::Logger::writeToLog("Failed to load tone info: " + result.error);
          infoTone_.reset();
          infoError_ = "Failed to load tone details.";
        }
        syncMeta();
        setSize(kWidth, preferredHeight());
        resized();
        if (showInfo_ && !infoLoading_ && info_.hasKeyboardFocus(false)) meta_.info().focusContent();
      }));
}

// The freshly fetched tone replaces the copies the block is shown from: the
// metadata native stores for a catalog block (best-effort: it no-ops when
// nothing changed server-side, and never touches a local block), and the
// tone a local file is matched to.
void BlockCard::keepFreshTone() {
  services_.chain.refreshToneMetadata(juce::JSON::toString(infoTone_->raw, true));
  services_.identity.refresh(*infoTone_);
}

void BlockCard::fetchModels() {
  if (isLocal() || !authenticated()) return;
  modelsLoading_ = true;
  syncModelSelect();
  services_.session.listToneModels(
      block_.tone.id, block_.tone.format,
      modelsScope_.wrap([this](Result<std::vector<Model>> result) {
        modelsLoading_ = false;
        if (result)
          models_ = *result;
        else
          // No error UI: the picker keeps the stored model and opening it retries.
          juce::Logger::writeToLog("Failed to load models: " + result.error);
        syncModelSelect();
      }));
}

void BlockCard::toggleFavorite() {
  if (!authenticated() || favoriteBusy_) return;
  const bool next = !favorited();
  const int nextCount = std::max(0, favoritesCount() + (next ? 1 : -1));
  favoriteOverride_ = FavoriteOverride{next, nextCount};
  favoriteBusy_ = true;
  syncMeta();

  const int toneId = block_.tone.id;
  auto finish = favoriteScope_.wrap([this, next, nextCount](Result<Tone> base) {
    favoriteBusy_ = false;
    if (base) {
      infoTone_ = base->withFavorite(next, nextCount);
      keepFreshTone();
    } else {
      juce::Logger::writeToLog("Failed to update favorite: " + base.error);
      favoriteOverride_.reset();
    }
    syncMeta();
  });
  services_.session.setToneFavorite(
      toneId, next, favoriteScope_.wrap([this, toneId, finish](const juce::String& error) {
        if (error.isNotEmpty()) {
          finish(Result<Tone>::fail(error));
          return;
        }
        if (infoTone_ && infoTone_->id == toneId)
          finish(Result<Tone>::ok(*infoTone_));
        else
          services_.session.getTone(toneId, finish);
      }));
}

void BlockCard::switchModel(const juce::String& idText) {
  if (switchingModel_) return;
  const int newId = idText.getIntValue();
  if (newId == 0 || newId == block_.activeModelId) return;

  // Native only stores the active model, so the switch carries the model
  // object: from the fetched catalog, or the local tone's own list (whose
  // entries ship their stash model_url).
  std::optional<Model> model;
  if (isLocal()) {
    for (const auto& m : block_.tone.models) {
      if (m.id != newId) continue;
      Model local;
      local.id = m.id;
      local.name = m.name;
      local.modelUrl = m.modelUrl;
      auto* obj = new juce::DynamicObject();
      obj->setProperty("id", m.id);
      obj->setProperty("name", m.name);
      obj->setProperty("model_url", m.modelUrl);
      local.raw = juce::var(obj);
      model = local;
    }
  } else {
    for (const auto& m : models_)
      if (m.id == newId) model = m;
  }
  if (!model || model->modelUrl.isEmpty()) return;

  switchingModel_ = true;
  services_.modelLoads.switchModel(block_.blockId, *model,
                                   modelsScope_.wrap([this](bool) { switchingModel_ = false; }));
}

void BlockCard::share() {
  services_.backend.copyToClipboard(block_.tone.url.isNotEmpty()
                                        ? block_.tone.url
                                        : juce::String(config::kApiOrigin) + "/tones/" + juce::String(block_.tone.id));
  services_.toast.show("Link Copied");
}

}  // namespace t3k::ui
