#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

/**
 * Loudness match: the measurement behind a static level trim on the
 * plugin's output.
 *
 * NAM loudness metadata, IR unit-energy normalization and a preset's own
 * Output setting each level one part of a rig from what is known about it
 * ahead of time. None of them knows how loud the whole rig comes out under
 * the player's hands: a capture's loudness is measured on a standard test
 * signal, an IR and a per-block EQ move it again, and two presets rarely
 * agree. This measures what actually leaves the plugin, so one gain per
 * tone can land it on a reference the player chose by ear.
 *
 *  - The measurement is ITU-R BS.1770 loudness: K-weighting (a +4 dB shelf
 *    above 1.7 kHz and a 38 Hz highpass, the curve LUFS meters use), mean
 *    square over 400 ms blocks hopping by 100 ms, an absolute gate at
 *    -70 LUFS and a relative gate 10 LU under the gated mean. A bright,
 *    scooped tone and a dark, mid-heavy one that read the same here sound
 *    about equally loud, which peak and plain RMS do not give.
 *  - It listens to real playing, like Auto Balance: a nonlinear chain's
 *    loudness under a test tone says little about it under a pick attack.
 *    Only blocks the player was playing through count. That is decided from
 *    the instrument (the raw input, before any gain), not from the output:
 *    a high-gain capture's idle hiss can sit 20 dB above a clean one's, so
 *    no output threshold tells "resting" from "playing" for both, and a
 *    measurement of hiss would ask for 30 dB of gain. The window closes
 *    once kBlocksNeeded such blocks are in (a little over three seconds of
 *    playing), or times out.
 *  - The result is one number per tone, applied by the processor as a
 *    constant gain after everything else (it rides the output stage's own
 *    smoother, see trimGain). Nothing nonlinear follows it and nothing
 *    follows the level: drive, dynamics and distortion are exactly what
 *    they were, at a different volume. A limiter or a continuous AGC would
 *    both "protect" the output by changing the playing, so there is
 *    neither. Clipping is avoided the static way (see decide): the gain
 *    stops where the loudest sample heard during the measurement would pass
 *    the ceiling, and the caller is told how far short of the reference
 *    that left it. The loudest sample is taken over the whole window, rests
 *    included: an IR's late peak lands after the hand has left the strings.
 *  - The tap is the plugin's output as it leaves, with the trim already in
 *    it taken back out, so the reading is the tone's own level whatever the
 *    trim is set to while it listens. A window is one steady output
 *    setting: the processor holds it off while the output gain is moving,
 *    and a different trim starts it over.
 *
 * A one-channel bus is counted as playing on both speakers (twice its mean
 * square), so a tone reads the same on a mono track as on a stereo one and
 * a reference taken on one carries to the other.
 *
 * Threading: prepare() from prepareToPlay. arm() / cancel() / phase() /
 * progress() / takeReading() / takeTimeout() from the message thread.
 * noteInput() / measure() / holdOff() from the audio thread; none of them
 * allocates or locks. The window's state belongs to the audio thread alone:
 * arm() only raises a request, the audio thread resets and starts on its
 * next callback, and it publishes the reading before the phase flips to
 * Measured, which is the only time the message thread reads it. Idle cost
 * is one atomic load per call. Denormals are the caller's ScopedNoDenormals.
 */
class LoudnessMatch {
public:
  static constexpr int kMaxChannels = 2;

  // The listening window.
  static constexpr double kHopSeconds = 0.1;
  static constexpr int kHopsPerBlock = 4;  // 400 ms blocks, 75% overlap
  // Played blocks a reading needs: 400 ms + 29 hops, 3.3 s of playing.
  static constexpr int kBlocksNeeded = 30;
  // Listening time without a reading before the window gives up.
  static constexpr double kTimeoutSeconds = 20.0;
  static constexpr int kTimeoutHops = static_cast<int>(kTimeoutSeconds / kHopSeconds + 0.5);
  // The instrument counts as playing while its raw peak has passed this
  // (-50 dBFS) within the hold: above a DI's hum, far under a played note.
  static constexpr float kInputFloor = 3.16e-3f;
  static constexpr double kInputHoldSeconds = 0.4;
  static constexpr double kAbsoluteGateLufs = -70.0;
  static constexpr double kRelativeGateLu = 10.0;

  // Headroom: the trim never lifts the loudest sample heard above this.
  // Sample peaks, not true peaks, hence a full dB of margin under 0 dBFS.
  static constexpr float kCeilingDb = -1.0f;
  // The trim parameter's span, each way.
  static constexpr float kTrimRangeDb = 24.0f;
  static constexpr float kTrimStepsPerDb = 100.0f;
  // Shared with the parameter. Snapping around unity keeps the centre
  // exactly zero even on targets with fused multiply-add.
  static float snapTrim(float db) noexcept {
    return std::floor(juce::jlimit(-kTrimRangeDb, kTrimRangeDb, db) * kTrimStepsPerDb + 0.5f) / kTrimStepsPerDb;
  }

  enum class Phase : int { Idle = 0, Armed, Listening, Measured, TimedOut };

  /** What one listening window heard at the tap. */
  struct Reading {
    double loudnessLufs = kAbsoluteGateLufs;
    float peakDb = -120.0f;  // loudest sample of the whole window, rests included

    bool clipsAfter(float trimDb) const noexcept {
      return static_cast<double>(peakDb) + trimDb > kCeilingDb;
    }
  };

  /** The trim that takes a reading to a reference, and what held it back. */
  struct Decision {
    float trimDb = 0.0f;
    // Wanted minus given: positive when the tone stays under the reference.
    float shortfallDb = 0.0f;
    bool headroomLimited = false;
    bool rangeLimited = false;
    // The loudest sample still passes the ceiling with this trim: the tone
    // came in so hot that the whole range could not pull it under.
    bool clips = false;

    void setAppliedTrim(float db, double referenceLufs, const Reading& reading) noexcept {
      trimDb = db;
      shortfallDb = static_cast<float>(referenceLufs - (reading.loudnessLufs + db));
      clips = reading.clipsAfter(db);
    }
  };
  static Decision decide(double referenceLufs, const Reading& reading) noexcept;

  /** The advisory warning on a reference as heard allows a small margin.
      An applied match uses the strict ceiling in Reading::clipsAfter. */
  static bool overCeiling(float peakDb) noexcept { return peakDb > kCeilingDb + 0.05f; }

  /** The trim as a linear gain: unity while the stage is off. The processor
      multiplies it into the output stage's gain, so the Output level and
      the trim move as one smoothed gain and a change that swaps one for the
      other (a preset with Output down and the trim up, to one with neither)
      never overshoots on the way. */
  static float trimGain(bool enabled, float trimDb) noexcept {
    return enabled ? juce::Decibels::decibelsToGain(juce::jlimit(-kTrimRangeDb, kTrimRangeDb, trimDb))
                   : 1.0f;
  }

  /** LUFS of a K-weighted mean square summed over the channels. */
  static double loudnessOf(double meanSquare) noexcept {
    return -0.691 + 10.0 * std::log10(std::max(meanSquare, 1.0e-30));
  }

  void prepare(double newSampleRate);

  // Message thread.
  /** Start a listening window (restarts one already running). */
  void arm() noexcept;
  void cancel() noexcept { phase_.store(static_cast<int>(Phase::Idle), std::memory_order_release); }
  Phase phase() const noexcept {
    return static_cast<Phase>(phase_.load(std::memory_order_acquire));
  }
  /** Played blocks collected so far, 0..1. */
  float progress() const noexcept;
  /** The finished window's reading, once: true hands it over and returns
      the stage to Idle. False when there is none, or a cancel or a new
      window got there first. */
  bool takeReading(Reading& out) noexcept;
  /** True once after a window timed out; returns the stage to Idle. */
  bool takeTimeout() noexcept;

  // Audio thread.
  /** The instrument, before the input gain: decides which blocks were
      played. Call ahead of measure() in the same callback. */
  void noteInput(const juce::AudioBuffer<float>& input) noexcept;
  /** The tap: the plugin's output as it leaves. `trimInOutput` is the trim
      gain already in it (trimGain), which the reading takes back out; a
      window that meets a different one starts over. */
  void measure(const juce::AudioBuffer<float>& output, float trimInOutput = 1.0f) noexcept;
  /** The output gain is moving (a knob, a fade): a window that is listening
      starts over, so no reading straddles two output settings. */
  void holdOff() noexcept;

private:
  struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
  };
  // Per channel: the shelf's and the highpass's state (transposed direct
  // form II, doubles: the 38 Hz highpass sits too close to z = 1 for floats
  // at 96 kHz and up).
  struct Channel {
    double shelf1 = 0.0, shelf2 = 0.0, highpass1 = 0.0, highpass2 = 0.0;
  };
  struct Hop {
    double energy = 0.0;
    bool played = false;
  };

  // Audio thread: start a requested window; whether one is running.
  bool listening() noexcept;
  void resetWindow() noexcept;
  // Close the hop just filled; false when that ended the window.
  bool finishHop() noexcept;
  void publish() noexcept;

  double sampleRate = 48000.0;
  Biquad shelf, highpass;
  int hopSize = 4800;
  int holdSamples = 19200;

  std::atomic<int> phase_{static_cast<int>(Phase::Idle)};
  std::atomic<int> blocksCollected{0};

  // The window (audio thread only).
  std::array<Channel, kMaxChannels> channels;
  std::array<Hop, kHopsPerBlock> hops;
  std::array<double, kBlocksNeeded> blocks{};
  int numBlocks = 0;
  int hopsSeen = 0;
  int hopFill = 0;
  double hopEnergy = 0.0;
  float hopPeak = 0.0f;
  // The raw input is overwritten before measure() runs. A single callback
  // can span any number of hops up to the end of the listening window.
  std::array<bool, kTimeoutHops> inputPlayed{};
  int inputHold = 0;
  float peak = 0.0f;
  // The trim this window is being read through; 0 until its first samples.
  float windowTrim = 0.0f;

  // Written by the audio thread ahead of the flip to Measured, read by the
  // message thread after it.
  Reading published;
};
