// A recording as TONE3000's search by audio takes it: whatever file was
// picked, decoded, folded to mono, resampled to 48 kHz, optionally focused
// on an instrument and encoded as a 24-bit PCM WAV (the one format POST
// /api/v1/embeddings accepts), with what the Search by Audio modal shows.
//
// A clip is 2 to 30 seconds: a shorter file is refused, as is one more than
// half a second over (encoders pad), and the first 30 seconds are what is
// sent. Decoding is JUCE's own readers (AudioFormatManager's basic formats),
// so the readable formats are the platform's: WAV and AIFF everywhere, MP3
// and AAC through CoreAudio on macOS and iOS and Media Foundation on
// Windows. readsMp3() says which, for the modal's copy.
//
// AudioClipLoader does the work off the message thread and replies on it.
#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>

#include <functional>
#include <vector>

#include "InstrumentFocus.h"
#include "core/Result.h"

namespace t3k::ui {

struct AudioClip {
  static constexpr double kMinSeconds = 2;
  static constexpr double kMaxSeconds = 30;
  // A file a hair over the limit is the limit.
  static constexpr double kLengthSlackSeconds = 0.5;
  static constexpr int kSampleRate = 48000;
  // Bars in the modal's waveform.
  static constexpr int kWaveformBars = 44;

  // The picked file's name and size, as shown.
  juce::String name;
  juce::int64 sourceBytes = 0;
  // Length of what is sent.
  double seconds = 0;
  // What is uploaded: mono, 48 kHz, 24-bit PCM, a 44-byte header.
  juce::MemoryBlock wav;
  // Peak level of each stretch of the clip, 0 to 1, loudest = 1.
  std::vector<float> peaks;

  // The upload's file name: the picked name with a .wav extension.
  juce::String wavName() const;

  // Decode and convert. Fails with a reason for the log; the modal has one
  // message for every file it cannot use. Any thread.
  static Result<AudioClip> read(std::unique_ptr<juce::InputStream> source, const juce::String& name,
                               InstrumentFocus focus = InstrumentFocus::fullMix);

  // Mono samples at `sampleRate` as the clip's WAV bytes.
  static juce::MemoryBlock encodeWav24(const std::vector<float>& samples, int sampleRate = kSampleRate);
  static std::vector<float> waveformPeaks(const std::vector<float>& samples, int bars = kWaveformBars);
  // Mono at `sourceRate` → mono at kSampleRate.
  static std::vector<float> resample(const std::vector<float>& mono, double sourceRate);

  // Whether this build can decode MP3.
  static bool readsMp3();
  // The file picker's filter ("*.wav;*.mp3;...").
  static juce::String wildcard();
  // `0:12`.
  static juce::String timeLabel(double seconds);
  // `1.21 MB`.
  static juce::String sizeLabel(juce::int64 bytes);
};

// One conversion at a time on a worker thread; a newer load supersedes the
// one in flight, whose reply is dropped. Destroying the loader interrupts
// the spectral analysis and waits for the worker.
class AudioClipLoader {
public:
  AudioClipLoader();
  ~AudioClipLoader();

  // `file` is a local file URL: a path on the desktop, a security-scoped
  // document URL on iOS. The reply lands on the message thread.
  void load(const juce::URL& file, std::function<void(Result<AudioClip>)> reply,
            InstrumentFocus focus = InstrumentFocus::fullMix);
  void cancel();

private:
  class Job;

  juce::ThreadPool pool_{1};
  int run_ = 0;

  JUCE_DECLARE_WEAK_REFERENCEABLE(AudioClipLoader)
};

}  // namespace t3k::ui
