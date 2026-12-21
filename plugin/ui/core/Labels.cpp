#include "Labels.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace t3k::ui::labels {

namespace {

// Mirrors the web's GEAR_CAPTURE_SMALL_MAP (compact card labels).
const std::map<juce::String, juce::String> kGear = {
    {"amp", "Amp Head"},     {"amp-cab", "Amp + Cab"}, {"full-rig", "Amp + Cab"},
    {"pedal", "Pedal"},      {"outboard", "Outboard"}, {"cab", "Cabinet"},
    {"space", "Space"},      {"experimental", "Experimental"}, {"ir", "IR"},
};

const std::map<juce::String, juce::String> kFormat = {
    {"nam", "NAM"}, {"ir", "IR"}, {"aida-x", "AIDA-X"}, {"aa-snapshot", "Snapshot"}, {"proteus", "Proteus"},
};

// `n / divisor` rounded half up to one decimal, a ".0" dropped ("12.3",
// "2.2", "10"). Integer arithmetic, so a decimal tie rounds up exactly.
juce::int64 tenthsOf(juce::int64 n, juce::int64 divisor) { return (n * 10 + divisor / 2) / divisor; }

juce::String oneDecimal(juce::int64 tenths) {
  auto s = juce::String(tenths / 10);
  if (tenths % 10 != 0) s << '.' << juce::String(tenths % 10);
  return s;
}

}  // namespace

const std::vector<GearFilter>& gearFilters() {
  static const std::vector<GearFilter> filters = {
      {"amp-cab", "Amp + Cab", "Amplifier and speaker cabinet captured together."},
      {"amp", "Amp Head", "Amplifier without a speaker cabinet; typically followed by a cabinet tone or IR."},
      {"cab", "Cabinet", "Speaker cabinet tones and impulse responses, typically used after an amp head."},
      {"pedal", "Pedal", "Guitar effects pedal captures."},
      {"outboard", "Outboard", "External studio hardware captures."},
      {"space", "Spaces", "Room and reverberation impulse responses."},
      {"experimental", "Experimental", "Unusual or experimental sound captures."},
  };
  return filters;
}

juce::String gear(const juce::String& g) {
  if (g.isEmpty()) return {};
  const auto it = kGear.find(g.toLowerCase());
  return it == kGear.end() ? g : it->second;
}

juce::String format(const juce::String& f) {
  if (f.isEmpty()) return {};
  const auto it = kFormat.find(f.toLowerCase());
  return it == kFormat.end() ? f.toUpperCase() : it->second;
}

juce::String count(double value) {
  if (!std::isfinite(value) || value < 0) value = 0;
  const auto n = static_cast<juce::int64>(std::llround(std::min(value, 9.0e17)));
  if (n < 10000) {
    // en-US grouping.
    auto digits = juce::String(n);
    juce::String out;
    for (int i = 0; i < digits.length(); ++i) {
      if (i > 0 && (digits.length() - i) % 3 == 0) out << ',';
      out << digits[i];
    }
    return out;
  }
  const char* units[] = {"K", "M", "B", "T"};
  juce::int64 divisor = 1000;
  int unit = 0;
  while (n / divisor >= 1000 && unit < 3) {
    divisor *= 1000;
    ++unit;
  }
  auto tenths = tenthsOf(n, divisor);
  if (tenths >= 1000) {
    // Three digits before the point: no decimal.
    const auto whole = (n + divisor / 2) / divisor;
    if (whole < 1000 || unit == 3) return juce::String(whole) + units[unit];
    // Rounding carried into the next unit.
    divisor *= 1000;
    ++unit;
    tenths = tenthsOf(n, divisor);
  }
  return oneDecimal(tenths) + units[unit];
}

juce::String toFixed(double value, int decimals) {
  if (decimals > 0) return juce::String(value, decimals);
  return juce::String(static_cast<juce::int64>(std::llround(value)));
}

juce::String timeAgoShort(const juce::String& iso8601, juce::Time now) {
  if (iso8601.length() < 4) return {};  // fromISO8601 asserts on an empty string
  const auto then = juce::Time::fromISO8601(iso8601);
  if (then == juce::Time()) return {};
  const auto seconds = (now.toMilliseconds() - then.toMilliseconds()) / 1000;
  constexpr juce::int64 kMinute = 60, kHour = kMinute * 60, kDay = kHour * 24, kWeek = kDay * 7,
                        kMonth = kWeek * 4, kYear = kMonth * 12;
  if (seconds < 10) return "now";
  if (seconds < kMinute) return juce::String(seconds) + "s";
  if (seconds < kHour) return juce::String(seconds / kMinute) + "m";
  if (seconds < kDay) return juce::String(seconds / kHour) + "h";
  if (seconds < kWeek) return juce::String(seconds / kDay) + "d";
  if (seconds < kMonth) return juce::String(seconds / kWeek) + "w";
  if (seconds < kYear) return juce::String(seconds / kMonth) + "mo";
  return juce::String(seconds / kYear) + "y";
}

}  // namespace t3k::ui::labels
