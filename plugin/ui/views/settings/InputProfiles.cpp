#include "InputProfiles.h"

#include <cmath>

#include "PluginSettingsPage.h"
#include "core/Help.h"
#include "core/KnobScale.h"

namespace t3k::ui {
namespace {

constexpr auto kInputProfilesKey = "t3k.inputProfiles";
constexpr int kMaxProfiles = 32;
constexpr int kMaxName = 40;
constexpr double kTargetDb = -12.0;

void label(FormButton& button, const juce::String& text) {
  button.setLabel(text);
  button.setButtonText(text);
  button.setTitle(text);
}

bool validLevel(double level, bool estimate) {
  if (!std::isfinite(level)) return false;
  if (estimate) {
    const auto gain = scales::gainDb().fromDisplay(level);
    return gain >= 0 && gain <= 1;
  }
  return level >= PluginSettingsPage::kDbuMin && level <= PluginSettingsPage::kDbuMax;
}

std::optional<double> parseLevel(const juce::String& raw) {
  const auto text = raw.trim().replaceCharacter(',', '.').replaceCharacter(0x2212, '-');
  const auto value = text.startsWithChar('+') || text.startsWithChar('-') ? text.substring(1) : text;
  if (!value.containsAnyOf("0123456789") || !value.containsOnly("0123456789.") ||
      value.indexOfChar('.') != value.lastIndexOfChar('.'))
    return {};
  const auto number = text.getDoubleValue();
  if (!validLevel(number, false)) return {};
  return number;
}

juce::String levelName(const juce::String& method) {
  if (method == "estimate") return "Estimated Input";
  return method == "tone" ? "Measured full scale" : "Specified full scale";
}

juce::String levelValue(const juce::String& method, double level) {
  const auto number = juce::String(level, 1);
  if (method != "estimate") return number + " dBu";
  return (level > 0 ? "+" + number : number) + " dB";
}

}  // namespace

InputProfiles::InputProfiles(Services& services)
    : FormStack(form::kControlGap), services_(services), input_(services.backend, "inputLevel") {
  for (auto* field : {&dbu_, &name_}) {
    field->setBackground(juce::Colours::transparentBlack);
    field->setBorder(form::kFieldBorder);
    field->setCornerRadius(form::kFieldRadius);
    field->setFontSize(form::kFieldPx);
    field->setPadding(form::kFieldPadY, form::kFieldPadX, form::kFieldPadX);
  }
  name_.setPlaceholder("Instrument and gain (optional)");
  name_.onChange = [this](const juce::String& text) {
    const bool save = text.trim().isNotEmpty();
    label(apply_, save ? "Save and apply" : "Apply");
    apply_.setLeadingIcon(save ? Icon::Save : Icon::Check, theme::kIconSize, 8);
    if (level_) setShown(warning_, false);
  };
  dbu_.onChange = [this](const juce::String&) {
    stop();
    status({});
  };
  dbu_.onEnter = [this] { measure(); };
  toggle_.setLeadingIcon(Icon::Gauge, theme::kIconSize, 8);
  toggle_.onClick = [this] { open(true); };
  cancel_.onClick = [this] { open(false); };
  cancel_.fitToContent();
  setup_.setLabelExtra(&cancel_);
  setup_.content().setGap(FieldRow::kHelpGapTop);
  setup_.content().add(options_);
  setup_.content().add(instructions_);
  options_.onChange = [this](const juce::String& choice) { choose(choice); };
  measure_.onClick = [this] {
    if (!listening_) return measure();
    stop();
    status("Measurement cancelled.");
  };
  apply_.onClick = [this] { apply(); };
  delete_.onClick = [this] { remove(); };

  add(toggleBox_);
  add(setup_);
  add(dbuBox_);
  add(measureBox_);
  result_.add(reading_);
  result_.add(detail_);
  result_.add(metadata_);
  add(result_);
  add(feedback_);
  add(warning_);
  add(nameBox_);
  add(applyBox_);
  add(deleteBox_);
  open(false);
  services_.audioDevice.addListener(this);
}

InputProfiles::~InputProfiles() {
  services_.audioDevice.removeListener(this);
  stop();
}

void InputProfiles::open(bool show) {
  // Keep a keyboard user inside the form as controls appear or disappear.
  // A pointer-only workflow leaves transport keys with the host.
  const bool keyboard = hasKeyboardFocus(true);
  setShown(toggleBox_, !show);
  setShown(setup_, show);
  if (show) {
    load();
    choose("estimate");
    if (keyboard) options_.grabKeyboardFocus();
  } else {
    stop();
    setShown(dbuBox_, false);
    setShown(measureBox_, false);
    setShown(deleteBox_, false);
    status({});
    if (keyboard) toggle_.grabKeyboardFocus();
  }
}

juce::String InputProfiles::source() const {
  const auto& chain = services_.chain.state();
  juce::String route = chain.stereoInput ? toString(chain.inputMode) : "mono";
  if (chain.stereoInput && !chain.stereoEnabled &&
      (chain.inputMode == InputMode::stereo || (chain.inputMode == InputMode::dualMono && !chain.dualMonoActive)))
    route = "L + R";
  const auto& device = services_.audioDevice.state();
  if (!device) return "Host input (" + route + ")";
  auto description = device->separateIO ? device->inputDevice : device->outputDevice;
  for (const auto& channel : device->inputChannels)
    if (channel.active) description += " / " + juce::String(channel.index + 1) + " " + channel.name;
  return description + " (" + route + ")";
}

void InputProfiles::chainChanged() {
  if (!setup_.isVisible()) return;
  if (source_ != source()) {
    choose("estimate");
    status("Input changed. Check the source and measure again.", AlertVariant::warn);
    return;
  }
  int total = 0, calibrated = 0;
  const auto& chain = services_.chain.state();
  for (auto side : kChainSides) {
    if (!chain.live(side)) continue;
    for (const auto& block : chain.lane(side)) {
      if (!block.loaded || !block.params.enabled || !block.tone.isNam()) continue;
      ++total;
      if (block.inputLevelDbu) ++calibrated;
    }
  }
  if (total == 0)
    metadata_.setText("Load a NAM with input metadata to hear calibration.");
  else if (calibrated == 0)
    metadata_.setText("No active NAM supplies an input reference. These models skip input calibration.");
  else
    metadata_.setText("Input references available for " + juce::String(calibrated) + " of " +
                      juce::String(total) + " active NAM blocks.");
}

void InputProfiles::choose(const juce::String& choice) {
  stop();
  options_.setValue(choice);
  source_ = source();
  selected_ = choice.startsWithChar('#') ? choice.substring(1).getIntValue() : -1;
  const bool saved = selected_ >= 0;
  const auto profile = saved ? profiles_[selected_] : juce::var();
  method_ = saved ? profile["method"].toString() : choice;
  dbu_.setText({});
  dbu_.setPlaceholder(method_ == "known" ? "Full scale in dBu" : "Reference tone in dBu");
  name_.setText({});
  label(apply_, "Apply");
  apply_.setLeadingIcon(Icon::Check, theme::kIconSize, 8);
  confirming_ = false;
  label(delete_, "Delete profile");
  updateMeasureButton();
  setShown(dbuBox_, !saved && method_ != "estimate");
  setShown(measureBox_, !saved);
  setShown(deleteBox_, saved);
  status({});
  chainChanged();

  juce::String text;
  if (saved) {
    const auto original = profile["source"].toString();
    if (original != source_) {
      text = "Saved for " + original + ".";
      status("Different input. Restore the original routing or create a new profile.", AlertVariant::warn);
    } else {
      text = "Check that the instrument and physical gain match this profile.";
      preview(static_cast<double>(profile["level"]));
    }
  } else if (method_ == "known") {
    text = "Enter the interface's maximum input at this gain and impedance. Use the rating for 0 dBFS.";
  } else if (method_ == "tone") {
    text = "Turn down speakers and headphones. Feed one input a steady 1 kHz sine. Enter its known RMS level at the jack.";
  } else {
    text = "Play your loudest notes for 3 seconds. This estimates Input for 12 dB of headroom. "
           "Playing cannot establish dBu.";
  }
  auto route = TextRun::strong(source_ + ". ");
  route.colour = theme::kWhite;
  instructions_.setText({route, TextRun::plain(text)});
}

void InputProfiles::updateMeasureButton() {
  const bool known = method_ == "known";
  label(measure_, listening_ ? "Cancel measurement" : known ? "Preview calibration" : "Measure for 3 seconds");
  measure_.setLeadingIcon(listening_ ? Icon::X : known ? Icon::Gauge : Icon::AudioLines, theme::kIconSize, 8);
  measure_.setTextColour(listening_ ? theme::kBrandYellow : theme::kWhite);
}

void InputProfiles::measure() {
  if (listening_) return;
  if (method_ != "estimate") {
    const auto value = parseLevel(dbu_.text());
    if (!value) return status("Enter a number from -60 to 60 dBu.", AlertVariant::warn);
    if (method_ == "known") return preview(*value);
    reference_ = *value;
    const auto& chain = services_.chain.state();
    if (chain.stereoInput && chain.inputMode != InputMode::left && chain.inputMode != InputMode::right)
      return status("Select Left or Right on the faceplate, or use a mono input.", AlertVariant::warn);
  }
  if (const auto& device = services_.audioDevice.state()) {
    if (device->micPermission == MicPermission::denied)
      return status("Allow microphone access in system settings, then try again.", AlertVariant::warn);
    if (!device->hearYourself)
      return status("Input muted. Turn down speakers and enable Hear Yourself in System Settings.", AlertVariant::warn);
  }
  listening_ = true;
  updateMeasureButton();
  started_ = juce::Time::getMillisecondCounter();
  services_.backend.startInputProbe(method_ == "tone");
  services_.clock.addListener(this);
  status(method_ == "tone" ? "Measuring. Keep the reference steady." : "Measuring. Play your loudest notes now.");
}

void InputProfiles::stop() {
  if (!listening_) return;
  listening_ = false;
  updateMeasureButton();
  services_.clock.removeListener(this);
  services_.backend.cancelInputProbe();
}

void InputProfiles::tick() {
  const auto reading = services_.backend.pollInputProbe();
  if (reading.isVoid() && juce::Time::getMillisecondCounter() - started_ < 10000) return;
  stop();
  if (!reading.hasProperty("peakDb"))
    return status("Measurement interrupted. Check audio is running and bypass is off, then retry.", AlertVariant::warn);
  if (static_cast<bool>(reading["clipped"]))
    return status("Possible clipping. Reduce physical gain or source level and measure again.", AlertVariant::error);
  if (method_ == "tone") {
    if (!reading.hasProperty("sineDb"))
      return status("No stable 1 kHz reference. Check level and routing, then retry.", AlertVariant::warn);
    const double sine = reading["sineDb"];
    return preview(reference_ - sine, "Sine " + juce::String(sine, 1) + " dBFS. ");
  }
  const double peak = reading["peakDb"];
  const auto detail = "Peak " + juce::String(peak, 1) + " dBFS. ";
  if (peak < -36)
    return status("Input too low. Check the cable and channel, then raise physical gain if needed.", AlertVariant::warn);
  if (peak > -3)
    return status(detail + "Lower physical gain for headroom and measure again.", AlertVariant::warn);
  preview(kTargetDb - peak, detail);
}

void InputProfiles::status(const juce::String& message, std::optional<AlertVariant> severity) {
  level_.reset();
  setShown(nameBox_, false);
  setShown(applyBox_, false);
  setShown(result_, false);
  setShown(feedback_, false);
  if (severity) return warning(message, *severity);
  setShown(warning_, false);
  if (message.isEmpty()) return;
  feedback_.setColour(theme::kWhite);
  feedback_.setText(message);
  setShown(feedback_, true);
  help::announce(message);
}

// A name error leaves the measured level available for another save attempt.
void InputProfiles::warning(const juce::String& message, AlertVariant severity) {
  warning_.setVariant(severity);
  warning_.setTitle(message);
  warning_.setContent({TextRun::plain(message)});
  setShown(warning_, true);
  help::announce(message);
}

void InputProfiles::preview(double level, const juce::String& detail) {
  const bool estimate = method_ == "estimate";
  if (!validLevel(level, estimate))
    return status("Level outside range. Check the reference and measure again.", AlertVariant::warn);
  status({});
  auto amount = TextRun::strong(levelValue(method_, level));
  amount.colour = theme::kBrandYellow;
  reading_.setText({TextRun::strong(levelName(method_) + " "), amount});
  auto next = detail;
  if (method_ == "tone" && selected_ < 0) next += "Stop the tone. ";
  next += estimate ? "Calibrated NAMs still apply their level correction."
                   : "Input 0 dB. Enables Calibration here and by default.";
  detail_.setText(next);
  level_ = level;
  result_.setShown(metadata_, !estimate);
  setShown(result_, true);
  setShown(nameBox_, selected_ < 0);
  setShown(applyBox_, true);
  help::announce(reading_.plainText() + ". " + next);
}

void InputProfiles::apply() {
  if (!level_) return;
  if (source() != source_) return chainChanged();
  const auto name = name_.text().trim();
  if (selected_ < 0 && name.isNotEmpty()) {
    if (name.length() > kMaxName) return warning("Use a name of at most 40 characters, then retry.");
    for (const auto& item : profiles_)
      if (item["name"].toString().equalsIgnoreCase(name))
        return warning("Profile name already used. Choose a different name and retry.");
    if (profiles_.size() >= kMaxProfiles) return warning("All 32 profiles are in use. Delete one first.");
    auto* entry = new juce::DynamicObject();
    entry->setProperty("name", name);
    entry->setProperty("source", source_);
    entry->setProperty("method", method_);
    entry->setProperty("level", *level_);
    auto updated = profiles_;
    updated.add(juce::var(entry));
    if (!store(updated)) return;
  }
  if (method_ == "estimate") {
    input_.set(static_cast<float>(scales::gainDb().fromDisplay(*level_)));
  } else {
    input_.set(0.5f);
    onCalibration(static_cast<float>(*level_));
  }
  open(false);
  status(name.isNotEmpty() ? "Profile saved and applied." : "Input settings applied.");
}

void InputProfiles::remove() {
  if (selected_ < 0) return;
  if (!confirming_) {
    confirming_ = true;
    label(delete_, "Confirm deletion");
    return status("Delete this profile? Current audio settings will stay unchanged.", AlertVariant::warn);
  }
  auto updated = profiles_;
  updated.remove(selected_);
  if (!store(updated)) return;
  open(true);
  status("Profile deleted.");
}

void InputProfiles::load() {
  services_.prefs.sync();
  snapshot_ = services_.prefs.get(kInputProfilesKey);
  profiles_.clear();
  std::vector<SelectField::Option> choices = {
      {"estimate", "Estimate from playing", {}},
      {"known", "Known interface level", {}},
      {"tone", "Measure a 1 kHz tone", {}}};
  const auto stored = juce::JSON::parse(snapshot_);
  writable_ = snapshot_.isEmpty();
  if (const auto* items = stored.getArray()) {
    writable_ = items->size() <= kMaxProfiles;
    for (const auto& item : *items) {
      if (profiles_.size() >= kMaxProfiles) break;
      // Use the original index. A future method may be unreadable by
      // this version, but saving a different profile must preserve it.
      const auto index = profiles_.size();
      profiles_.add(item);
      const auto name = item["name"].toString(), method = item["method"].toString();
      const auto& level = item["level"];
      if (!item["name"].isString() || name.trim().isEmpty() || name.length() > kMaxName ||
          !item["source"].isString() || (method != "known" && method != "tone" && method != "estimate") ||
          !(level.isInt() || level.isDouble()) || !validLevel(level, method == "estimate"))
        continue;
      choices.push_back({"#" + juce::String(index), name, levelName(method) + " " + levelValue(method, level)});
    }
  }
  options_.setOptions(std::move(choices));
}

bool InputProfiles::store(const juce::Array<juce::var>& updated) {
  if (!writable_) {
    warning("Cannot edit this profile list. Check the app version and local settings.");
    return false;
  }
  if (services_.prefs.replaceIfCurrent(kInputProfilesKey, snapshot_, juce::JSON::toString(juce::var(updated), true)))
    return true;
  open(true);
  status("Profile list changed or unavailable. Check the list and try again.", AlertVariant::warn);
  return false;
}

}  // namespace t3k::ui
