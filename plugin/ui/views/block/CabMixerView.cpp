#include "CabMixerView.h"

#include "core/Fonts.h"
#include "core/Theme.h"
#include "widgets/ModelSelect.h"

namespace t3k::ui {
namespace {
constexpr int kLeft = 20, kSourceW = 218, kRowHeight = 136;
constexpr int kControlsX = 255, kPitch = 70, kDivider = 669;

KnobScale cutoff(bool low) {
  auto scale = scales::make(low ? CabSettings::lowHz : CabSettings::highHz,
      [low](double hz) {
        const double ratio = low ? hz / 20.0 : hz / 1000.0;
        return std::log(std::max(1.0, ratio)) / std::log(low ? 50.0 : 20.0);
      }, "Hz", 0);
  scale.format = [low](double n) {
    if (low ? n <= 0 : n >= 1) return juce::String("Off");
    return low ? juce::String(juce::roundToInt(CabSettings::lowHz(n))) + " Hz"
               : juce::String(CabSettings::highHz(n) / 1000.0, 1) + " kHz";
  };
  return scale;
}

const KnobScale& scaleFor(int index) {
  static const auto pan = scales::linear(-100.0, 100.0, {}, 0);
  static const auto delay = scales::linear(0.0, CabSettings::maxDelayMs, "ms", 2);
  static const auto low = cutoff(true);
  static const auto high = cutoff(false);
  switch (index) {
    case CabSettings::pan: return pan;
    case CabSettings::delay: return delay;
    case CabSettings::lowCut: return low;
    case CabSettings::highCut: return high;
    default: return scales::gainDb();
  }
}

juce::String readout(int index, float value) {
  if (index != CabSettings::pan) return scaleFor(index).format(value);
  const int position = juce::roundToInt(200.0f * value - 100.0f);
  if (position == 0) return "C";
  return juce::String(std::abs(position)) + (position < 0 ? " L" : " R");
}

Knob::Options blendOptions() {
  Knob::Options o;
  o.label = "Blend";
  o.defaultValue = 0.5f;
  o.help = help::Key::cabBlend;
  o.labelOnTop = true;
  o.labelBright = true;
  return o;
}
}  // namespace

CabMixerView::CabMixerView(Services& services, const std::string& blockId)
    : a11y::AccessibleGroup("Dual Cab"), services_(services), blockId_(blockId), blend_(blendOptions()) {
  static constexpr const char* labels[] = {"Level", "Pan", "Delay", "Low cut", "High cut"};
  static constexpr help::Key hints[] = {help::Key::cabLevel, help::Key::cabPan, help::Key::cabDelay,
                                         help::Key::cabLow, help::Key::cabHigh};
  for (int i = 0; i < 2; ++i) {
    auto& row = rows_[i];
    addAndMakeVisible(row);
    for (int j = 0; j < CabSettings::invert; ++j) {
      Knob::Options o;
      o.size = theme::kKnobSizeSecondary;
      o.thumb = Knob::Thumb::secondary;
      o.variant = j <= CabSettings::pan ? Knob::Variant::bipolar : Knob::Variant::full;
      o.label = labels[j];
      o.labelOnTop = true;
      o.defaultValue = CabSettings::defaults[j];
      o.scale = &scaleFor(j);
      o.help = hints[j];
      auto& knob = row.knobs[static_cast<size_t>(j)];
      knob = std::make_unique<Knob>(o);
      knob->setName(CabSettings::keys[i][j]);
      knob->onChange = [this, i, j](float value) { edit(CabSettings::keys[i][j], value); };
      row.addAndMakeVisible(*knob);
    }
    row.invert.setToggleable(true);
    row.invert.setTitle(i == 0 ? "Invert A" : "Invert B");
    row.invert.setName(CabSettings::keys[i][CabSettings::invert]);
    row.invert.onClick = [this, i] {
      const bool on = !rows_[i].invert.isArmed();
      rows_[i].invert.setArmed(on);
      edit(CabSettings::keys[i][CabSettings::invert], on ? 1.0f : 0.0f);
    };
    row.addAndMakeVisible(row.invert);
  }
  load_.onClick = [this] { services_.localFiles.pick(blockId_, LocalFiles::Kind::cabB, load_); };
  copy_.onClick = [this] {
    if (auto load = services_.chain.cabBLoader(blockId_)) load({});
  };
  clear_.onClick = [this] { services_.chain.clearCabB(blockId_); };
  for (auto* button : {&load_, &copy_, &clear_}) rows_[1].addAndMakeVisible(*button);
  blend_.setName(CabSettings::blendKey);
  blend_.onChange = [this](float value) { edit(CabSettings::blendKey, value); };
  addAndMakeVisible(blend_);
}

void CabMixerView::edit(const char* control, float value) {
  settings_.set(control, value);
  services_.chain.setBlockParam(blockId_, control, static_cast<double>(value));
  repaint();
}

void CabMixerView::sync(const ChainItem& block, bool spread) {
  settings_ = block.cabSettings;
  nameA_ = block.tone.title;
  nameB_ = block.cabName;
  active_ = block.cabActive;
  loading_ = block.cabLoading;
  failed_ = block.cabFailed;
  panActive_ = !spread && block.cabPanEnabled;
  rows_[0].setTitle("IR A " + nameA_);
  rows_[1].setTitle("IR B " + nameB_);
  for (int i = 0; i < 2; ++i) {
    auto& row = rows_[i];
    for (int j = 0; j < CabSettings::invert; ++j) {
      auto& knob = row.knobs[static_cast<size_t>(j)];
      knob->setValue(settings_.strips[i][j]);
      knob->setEnabled(active_);
      knob->setInterceptsMouseClicks(active_, active_);
      knob->setAlpha(active_ ? 1.0f : theme::kDisabledOpacity);
    }
    row.invert.setArmed(settings_.strips[i][CabSettings::invert] > 0.5f);
    row.invert.setEnabled(active_);
  }
  blend_.setValue(settings_.blend);
  blend_.setEnabled(active_);
  blend_.setInterceptsMouseClicks(active_, active_);
  blend_.setAlpha(active_ ? 1.0f : theme::kDisabledOpacity);
  load_.setEnabled(!block.modelLoading && !loading_);
  copy_.setEnabled(load_.isEnabled());
  clear_.setVisible(active_ || loading_ || failed_);
  repaint();
}

juce::Rectangle<int> CabMixerView::pickerBounds() {
  return {kLeft, 75, kSourceW, ModelSelect::kHeight};
}

void CabMixerView::resized() {
  for (int i = 0; i < 2; ++i) {
    auto& row = rows_[i];
    row.setBounds(0, i * kRowHeight, kDivider, kRowHeight);
    for (int j = 0; j < CabSettings::invert; ++j) {
      auto& knob = row.knobs[static_cast<size_t>(j)];
      knob->setBounds(kControlsX + j * kPitch, 23, kPitch, knob->getHeight());
    }
    row.invert.setCentrePosition(632, 68);
  }
  int x = kLeft;
  for (auto* button : {&load_, &copy_, &clear_}) {
    button->setTopLeftPosition(x, 84);
    x += button->getWidth() + 10;
  }
  blend_.setCentrePosition((getWidth() + kDivider) / 2, 118);
}

void CabMixerView::paint(juce::Graphics& g) {
  g.setColour(theme::kBorder);
  g.fillRect(kLeft, kRowHeight, kDivider - 2 * kLeft, 1);
  g.fillRect(kDivider, 16, 1, getHeight() - 34);
  for (int i = 0; i < 2; ++i) {
    const int top = i * kRowHeight;
    g.setFont(Fonts::mono(12, true));
    g.setColour(theme::kBrandYellow);
    g.drawText(i == 0 ? "IR A" : "IR B", kLeft, top + 20, kSourceW, 18, juce::Justification::centredLeft);
    g.setFont(Fonts::sans(14, true));
    g.setColour(theme::kWhite);
    auto name = i == 0 ? nameA_ : nameB_;
    if (i == 1) {
      if (loading_) name = "Loading IR...";
      else if (failed_) name = active_ ? "Load failed. Kept " + nameB_ : "Could not load IR";
      else if (!active_) name = "Choose a second IR";
    }
    g.drawText(name, kLeft, top + 43, kSourceW, 20, juce::Justification::centredLeft);
    g.setFont(Fonts::mono(11));
    g.setColour(active_ ? theme::kWhite : theme::kSubtle);
    for (int j = 0; j < CabSettings::invert; ++j) {
      auto text = readout(j, settings_.strips[i][j]);
      if (j == CabSettings::pan && !panActive_) text = "Mono";
      g.drawText(text, kControlsX + j * kPitch, top + 94, kPitch, 18, juce::Justification::centred);
    }
  }
  const int b = juce::roundToInt(settings_.blend * 100.0f);
  g.setFont(Fonts::mono(12, true));
  g.setColour(active_ ? theme::kBrandYellow : theme::kMuted);
  const auto ratio = active_ ? "A " + juce::String(100 - b) + " / " + juce::String(b) + " B" : juce::String("A only");
  g.drawText(ratio, kDivider, 166, getWidth() - kDivider, 20, juce::Justification::centred);
}

}  // namespace t3k::ui
