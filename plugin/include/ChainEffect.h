#pragma once
#include <juce_core/juce_core.h>
#include <array>
#include <cmath>
#include <span>

// Keys are part of the preset format. Labels and menu order can change.
enum class ChainEffect {
  none, delay, echo, reverb, chorus, flanger, phaser, tremolo, rotary,
  octaver, harmonizer, whammy, envelope
};

struct EffectParams {
  static constexpr float kMinTime = 10.0f, kMaxTime = 2000.0f;
  static constexpr float kMinRate = 0.05f, kMaxRate = 5.0f, kMaxFeedback = 0.9f;

  float fxTime = 375, fxRate = 0.25f, fxDepth = 0.5f, fxFeedback = 0.35f;
  float fxSync = 0, fxHost = 1, fxTempo = 120, fxPingPong = 0, fxDuck = 0;
  float fxLowCut = 0, fxHighCut = 20000, fxDrive = 0, fxFlutter = 0;
  float fxCentre = 3, fxStereo = 0, fxShape = 0, fxStages = 4;
  float fxDecay = 2.4f, fxPredelay = 16, fxDamping = 6000, fxWidth = 1, fxSize = 0.6f;
  float fxBalance = 0.5f, fxCrossover = 800, fxRamp = 1.5f;
  float fxOctave = -1, fxUpper = 0, fxFine = 0, fxWindow = 50;
  float fxSemitones = 7, fxSecond = -5, fxBlend = 0;
  float fxPedal = 0, fxFrom = 0, fxTo = 12, fxGlide = 25;
  float fxSensitivity = 12, fxCutoff = 300, fxResonance = 2;
  float fxAttack = 8, fxRelease = 180, fxRange = 3;
};

// The editor, state reader and writer all use these ranges. A step of zero
// means continuous. The mixer and power button belong to the chain block.
struct EffectControl {
  const char* key;
  const char* label;
  const char* unit;
  float EffectParams::*member;
  float min, max, initial;
  float step;
  bool log;
  bool advanced;
  const char* hint;
};

inline constexpr std::array<const char*, 8> syncLabels{
    "Off", "1/16", "1/8 T", "1/8", "1/8 D", "1/4", "1/4 D", "1/2"};

inline float delayTimeMs(const EffectParams& p, double hostBpm) noexcept {
  constexpr std::array<double, syncLabels.size()> beats{0, 0.25, 1.0 / 3.0, 0.5, 0.75, 1, 1.5, 2};
  if (!(p.fxSync >= 1 && p.fxSync < static_cast<float>(beats.size())))
    return p.fxTime;
  const auto bpm = p.fxHost > 0.5f && std::isfinite(hostBpm) && hostBpm > 0 ? hostBpm : p.fxTempo;
  const auto ms = 60000.0 * beats[static_cast<size_t>(p.fxSync)] / (bpm > 0 ? bpm : 120.0);
  return static_cast<float>(juce::jlimit<double>(EffectParams::kMinTime, EffectParams::kMaxTime, ms));
}

namespace fx_catalog {
using C = EffectControl;
inline constexpr C time{"fxTime", "Time", "ms", &EffectParams::fxTime, 10, 2000, 375, 0, true, false,
                        "Delay in milliseconds when Sync is off."};
inline constexpr C sync{"fxSync", "Sync", "", &EffectParams::fxSync, 0, 7, 0, 1, false, false,
                        "Use a beat division instead of Time. T means triplet, D means dotted. Maximum 2 seconds."};
inline constexpr C host{"fxHost", "Host", "", &EffectParams::fxHost, 0, 1, 1, 1, false, true,
                        "Follow host tempo when available. Otherwise use this block's BPM."};
inline constexpr C tempo{"fxTempo", "Tempo", "BPM", &EffectParams::fxTempo, 40, 240, 120, 1, false, true,
                         "Tempo for Sync when Host is off or no tempo is available."};
inline constexpr C stereo{"fxStereo", "Phase", "deg", &EffectParams::fxStereo, 0, 180, 0, 0, false, true,
                          "Offset the right channel's modulation. Mono uses the left phase."};
inline constexpr C lowCut{"fxLowCut", "Low cut", "Hz", &EffectParams::fxLowCut, 0, 2000, 0, 0, false, true,
                          "Reduce bass in the wet signal. Zero leaves the low end intact."};
constexpr C highCut(float hz = 20000) {
  return {"fxHighCut", "High cut", "Hz", &EffectParams::fxHighCut, 500, 20000, hz, 0, true, true,
          "Soften the wet signal. At 20 kHz the filter is off."};
}
constexpr C rate(float initial, float maximum = 5) {
  return {"fxRate", "Rate", "Hz", &EffectParams::fxRate, 0.05f, maximum, initial, 0, true, false,
          "Modulation cycles per second."};
}
constexpr C depth(float initial) {
  return {"fxDepth", "Depth", "%", &EffectParams::fxDepth, 0, 1, initial, 0, false, false,
          "Amount of movement in the wet signal."};
}
constexpr C feedback(float initial, bool bipolar) {
  return {"fxFeedback", "Feedback", "%", &EffectParams::fxFeedback, bipolar ? -0.9f : 0, 0.9f, initial,
          0, false, false, bipolar ? "Return wet signal with positive or negative polarity."
                                   : "Return part of each repeat to the delay line."};
}
inline constexpr C fine{"fxFine", "Fine", "ct", &EffectParams::fxFine, -100, 100, 0, 1, false, true,
                        "Detune the shifted signal in cents."};
inline constexpr C window{"fxWindow", "Window", "ms", &EffectParams::fxWindow, 20, 100, 50, 0, false, true,
                          "Short windows respond faster. Try longer windows for low notes."};

inline constexpr C delay[]{
    time, feedback(0.35f, false), sync, host, tempo, lowCut, highCut(),
    {"fxPingPong", "Bounce", "%", &EffectParams::fxPingPong, 0, 1, 0, 0, false, true,
     "Send feedback to the opposite channel. Pan the input to hear alternating repeats."},
    {"fxDuck", "Duck", "%", &EffectParams::fxDuck, 0, 1, 0, 0, false, true,
     "Lower the repeats while you play and bring them back in the gaps."}};
inline constexpr C echo[]{
    time, feedback(0.35f, false), sync, host, tempo, lowCut, highCut(6500),
    {"fxDrive", "Drive", "%", &EffectParams::fxDrive, 0, 1, 0.3f, 0, false, true,
     "Soften peaks with tape-style saturation."},
    {"fxFlutter", "Flutter", "%", &EffectParams::fxFlutter, 0, 1, 0.18f, 0, false, true,
     "Add a small pitch drift to the repeats."}};
inline constexpr C reverb[]{
    {"fxDecay", "Decay", "s", &EffectParams::fxDecay, 0.3f, 12, 2.4f, 0, true, false,
     "Time for the reverberation to decay by roughly 60 dB."},
    {"fxSize", "Size", "%", &EffectParams::fxSize, 0, 1, 0.6f, 0, false, false,
     "Set the spacing between reflections."},
    {"fxDamping", "Damping", "Hz", &EffectParams::fxDamping, 900, 18000, 6000, 0, true, false,
     "Lower values darken the tail more quickly."},
    {"fxPredelay", "Pre-delay", "ms", &EffectParams::fxPredelay, 0, 200, 16, 0, false, true,
     "Leave space for the attack before the first reflections."},
    {"fxWidth", "Width", "%", &EffectParams::fxWidth, 0, 1, 1, 0, false, true,
     "Adjust stereo separation in the room return."},
    {"fxLowCut", "Low cut", "Hz", &EffectParams::fxLowCut, 20, 1500, 120, 0, true, true,
     "Reduce bass going into the reverberation."}};
inline constexpr C chorus[]{
    rate(0.7f), depth(0.45f), feedback(0.1f, true),
    {"fxCentre", "Delay", "ms", &EffectParams::fxCentre, 8, 30, 17, 0, false, true,
     "Centre time of the modulated copy."}, stereo, lowCut, highCut()};
inline constexpr C flanger[]{
    rate(0.25f), depth(0.5f), feedback(0.25f, true),
    {"fxCentre", "Delay", "ms", &EffectParams::fxCentre, 0.5f, 10, 3, 0, true, true,
     "Move the sweep. Short times move the notches up in frequency."}, stereo, lowCut, highCut()};
inline constexpr C phaser[]{
    rate(0.35f, 10), depth(0.7f), feedback(0.25f, true),
    {"fxCentre", "Centre", "Hz", &EffectParams::fxCentre, 150, 4000, 900, 0, true, true,
     "Set the centre frequency of the sweep."}, stereo,
    {"fxStages", "Stages", "", &EffectParams::fxStages, 2, 8, 4, 2, false, true,
     "More all-pass stages produce more notches when mixed with dry audio."}};
inline constexpr C tremolo[]{
    rate(4, 15), depth(0.65f),
    {"fxShape", "Shape", "%", &EffectParams::fxShape, 0, 1, 0, 0, false, true,
     "Move from a smooth pulse toward a square wave."}, stereo};
inline constexpr C rotary[]{
    {"fxRate", "Speed", "Hz", &EffectParams::fxRate, 0.1f, 9, 1.2f, 0, true, false,
     "Rotation speed of the horn."}, depth(0.7f),
    {"fxBalance", "Balance", "%", &EffectParams::fxBalance, 0, 1, 0.5f, 0, false, false,
     "Balance the bass drum and high horn."},
    {"fxCrossover", "Split", "Hz", &EffectParams::fxCrossover, 300, 1500, 800, 0, true, true,
     "Frequency that divides the drum and horn."},
    {"fxStereo", "Phase", "deg", &EffectParams::fxStereo, 0, 180, 90, 0, false, true, stereo.hint},
    {"fxRamp", "Ramp", "s", &EffectParams::fxRamp, 0.1f, 5, 1.5f, 0, true, true,
     "Time to accelerate or slow down after a speed change."}};
inline constexpr C octaver[]{
    {"fxOctave", "Octave", "oct", &EffectParams::fxOctave, -2, 2, -1, 1, false, false,
     "Shift by whole octaves."},
    {"fxUpper", "Upper", "%", &EffectParams::fxUpper, 0, 1, 0, 0, false, false,
     "Blend in a voice one octave up."}, fine, window};
inline constexpr C harmonizer[]{
    {"fxSemitones", "Voice 1", "st", &EffectParams::fxSemitones, -24, 24, 7, 1, false, false,
     "Interval of the first voice in semitones."},
    {"fxSecond", "Voice 2", "st", &EffectParams::fxSecond, -24, 24, -5, 1, false, false,
     "Interval of the second voice in semitones."},
    {"fxBlend", "Blend", "%", &EffectParams::fxBlend, 0, 1, 0, 0, false, false,
     "Crossfade between the two shifted voices."}, fine, window};
inline constexpr C whammy[]{
    {"fxPedal", "Pedal", "%", &EffectParams::fxPedal, 0, 1, 0, 0, false, false,
     "Sweep between heel and toe. Assign the pedal in MIDI Mapping."},
    {"fxFrom", "Heel", "st", &EffectParams::fxFrom, -24, 24, 0, 1, false, false,
     "Interval at the heel position."},
    {"fxTo", "Toe", "st", &EffectParams::fxTo, -24, 24, 12, 1, false, false,
     "Interval at the toe position."},
    {"fxGlide", "Glide", "ms", &EffectParams::fxGlide, 5, 200, 25, 0, true, true,
     "Smooth rapid pedal movements."}, window};
inline constexpr C envelope[]{
    {"fxSensitivity", "Sensitivity", "dB", &EffectParams::fxSensitivity, -24, 24, 12, 0, false, false,
     "Set how strongly your playing drives the filter."},
    {"fxCutoff", "Cutoff", "Hz", &EffectParams::fxCutoff, 60, 4000, 300, 0, true, false,
     "Resting low-pass frequency."},
    {"fxRange", "Range", "oct", &EffectParams::fxRange, -4, 4, 3, 0, false, false,
     "Sweep up or down by this many octaves."},
    {"fxResonance", "Resonance", "", &EffectParams::fxResonance, 0.5f, 8, 2, 0, true, true,
     "Emphasise the cutoff frequency."},
    {"fxAttack", "Attack", "ms", &EffectParams::fxAttack, 0.5f, 100, 8, 0, true, true,
     "How quickly the envelope follows the attack."},
    {"fxRelease", "Release", "ms", &EffectParams::fxRelease, 10, 1200, 180, 0, true, true,
     "How quickly the filter returns to rest."}};

struct Entry {
  ChainEffect kind;
  const char* id;
  const char* title;
  const char* category;
  const char* hint;
  float mix;
  std::span<const EffectControl> controls;
};

inline constexpr Entry entries[]{
    {ChainEffect::delay, "delay", "Delay", "Time", "Add clean repeats in milliseconds or on the beat.", 0.25f, delay},
    {ChainEffect::echo, "echo", "Tape Echo", "Time", "Darken each repeat with saturation and flutter.", 0.3f, echo},
    {ChainEffect::reverb, "reverb", "Reverb", "Time", "Place the signal in a stereo room.", 0.25f, reverb},
    {ChainEffect::chorus, "chorus", "Chorus", "Modulation", "Thicken notes with a moving copy.", 0.4f, chorus},
    {ChainEffect::flanger, "flanger", "Flanger", "Modulation", "Sweep a short delay through the signal.", 0.35f, flanger},
    {ChainEffect::phaser, "phaser", "Phaser", "Modulation", "Sweep notches through the sound.", 0.5f, phaser},
    {ChainEffect::tremolo, "tremolo", "Tremolo", "Modulation", "Pulse the volume.", 1, tremolo},
    {ChainEffect::rotary, "rotary", "Rotary", "Modulation", "Spin the bass drum and treble horn.", 1, rotary},
    {ChainEffect::octaver, "octaver", "Octaver", "Pitch & Tracking", "Add a voice an octave below or above.", 0.5f, octaver},
    {ChainEffect::harmonizer, "harmonizer", "Harmonizer", "Pitch & Tracking", "Mix two fixed intervals with the original.", 0.4f, harmonizer},
    {ChainEffect::whammy, "whammy", "Pitch Pedal", "Pitch & Tracking", "Bend between two intervals with an expression pedal.", 1, whammy},
    {ChainEffect::envelope, "envelope", "Envelope Filter", "Pitch & Tracking", "Play harder to move the filter.", 1, envelope}};

inline constexpr Entry empty{ChainEffect::none, "", "", "", "", 1, {}};

constexpr const Entry& get(ChainEffect kind) {
  for (const auto& entry : entries)
    if (entry.kind == kind)
      return entry;
  return empty;
}
}  // namespace fx_catalog

inline constexpr auto allEffects = [] {
  std::array<ChainEffect, std::size(fx_catalog::entries)> result{};
  for (size_t i = 0; i < result.size(); ++i)
    result[i] = fx_catalog::entries[i].kind;
  return result;
}();

inline constexpr const char* effectTitle(ChainEffect kind) { return fx_catalog::get(kind).title; }
inline constexpr const char* effectCategory(ChainEffect kind) { return fx_catalog::get(kind).category; }
inline constexpr const char* effectHint(ChainEffect kind) { return fx_catalog::get(kind).hint; }
inline constexpr auto effectControls(ChainEffect kind) { return fx_catalog::get(kind).controls; }
inline constexpr float defaultEffectMix(ChainEffect kind) { return fx_catalog::get(kind).mix; }
inline juce::String effectToString(ChainEffect kind) { return fx_catalog::get(kind).id; }

inline ChainEffect effectFromString(const juce::String& name) {
  for (const auto& entry : fx_catalog::entries)
    if (name == entry.id)
      return entry.kind;
  return ChainEffect::none;
}

inline EffectParams defaultEffectParams(ChainEffect kind) {
  EffectParams params;
  for (const auto& c : effectControls(kind))
    params.*c.member = c.initial;
  return params;
}

inline bool setEffectParam(EffectParams& params, ChainEffect kind, const juce::String& key,
                           double value) {
  if (!std::isfinite(value))
    return false;
  for (const auto& c : effectControls(kind)) {
    if (key != c.key)
      continue;
    auto v = static_cast<float>(juce::jlimit<double>(c.min, c.max, value));
    if (c.step > 0)
      v = c.min + std::round((v - c.min) / c.step) * c.step;
    params.*c.member = v;
    return true;
  }
  return false;
}
