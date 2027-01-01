// Optional song positions on a named setlist. A position without a time
// remains available to a footswitch but is never chosen by the clock.
#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <optional>
#include <vector>

namespace t3k::ui::cueTimes {
constexpr int manual = -1;
constexpr int limit = 24 * 60 * 60 * 1000;

inline juce::String display(int ms) {
  if (ms < 0) return {};
  const auto pad = [](int v, int width) { return juce::String(v).paddedLeft('0', width); };
  auto text = pad(ms / 60000, 2) + ":" + pad(ms / 1000 % 60, 2);
  if (ms % 1000) text += "." + pad(ms % 1000, 3).trimCharactersAtEnd("0");
  return text;
}

inline std::optional<int> parse(juce::String text) {
  text = text.trim();
  if (text.isEmpty()) return manual;
  auto digits = [](const juce::String& s, int max) {
    return s.isNotEmpty() && s.length() <= max && s.containsOnly("0123456789");
  };
  const auto minutes = text.upToFirstOccurrenceOf(":", false, false);
  const auto rest = text.fromFirstOccurrenceOf(":", false, false);
  const auto seconds = rest.upToFirstOccurrenceOf(".", false, false);
  const auto fraction = rest.fromFirstOccurrenceOf(".", false, false);
  if (!digits(minutes, 4) || !digits(seconds, 2) || seconds.getIntValue() >= 60 ||
      (rest.containsChar('.') && !digits(fraction, 3))) return {};
  const int ms = minutes.getIntValue() * 60000 + seconds.getIntValue() * 1000 +
                 fraction.paddedRight('0', 3).getIntValue();
  if (ms >= limit) return {};
  return ms;
}

// Seek directly to the last cue at or before the playhead. A skipped
// section must not replay all its changes. Order in the list is for MIDI.
struct Window {
  int due = -1, next = -1;
};
inline Window at(const std::vector<int>& times, int ms) {
  Window w;
  for (int i = 0; i < static_cast<int>(times.size()); ++i) {
    if (times[i] < 0) continue;
    if (times[i] <= ms) {
      if (w.due < 0 || times[i] > times[w.due]) w.due = i;
    } else if (w.next < 0 || times[i] < times[w.next]) {
      w.next = i;
    }
  }
  return w;
}

// A type-0 clip for a DAW or MIDI player. At 120 BPM with 500 ticks per
// quarter, one tick is exactly one millisecond. PC 0 selects position 1.
inline bool writeMidi(const std::vector<int>& times, juce::OutputStream& out) {
  juce::MidiMessageSequence track;
  track.addEvent(juce::MidiMessage::tempoMetaEvent(500000));
  for (int i = 0; i < static_cast<int>(times.size()); ++i)
    if (times[i] >= 0)
      track.addEvent(juce::MidiMessage::programChange(1, i), times[i]);
  if (track.getNumEvents() == 1) return false;
  juce::MidiFile file;
  file.setTicksPerQuarterNote(500);
  file.addTrack(track);
  return file.writeTo(out, 0);
}
}  // namespace t3k::ui::cueTimes
