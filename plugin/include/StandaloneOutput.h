#pragma once

#include <juce_audio_devices/juce_audio_devices.h>

namespace t3k {

// A driver may pad either mono request to stereo in its readback.
inline void applyChannelRequests(juce::AudioDeviceManager::AudioDeviceSetup& setup,
                                 const juce::BigInteger& inputs, const juce::BigInteger& outputs) {
  if (!inputs.isZero()) {
    setup.inputChannels = inputs;
    setup.useDefaultInputChannels = false;
  }
  if (!outputs.isZero()) {
    setup.outputChannels = outputs;
    setup.useDefaultOutputChannels = false;
  }
}

// JUCE can carry the previous device's mono channel count across a switch.
// The pair picker is hidden on two-output devices, so there is no way for
// the player to enable the missing half of the only pair.
inline bool completeStereoOutputPair(juce::AudioDeviceManager::AudioDeviceSetup& setup,
                                     int numOutputs) {
  if (numOutputs != 2 || setup.outputDeviceName.isEmpty() ||
      !(setup.outputChannels == 1 || setup.outputChannels == 2))
    return false;

  setup.outputChannels.setRange(0, 2, true);
  setup.useDefaultOutputChannels = false;
  return true;
}

}  // namespace t3k
