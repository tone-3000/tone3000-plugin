#pragma once

// "USB Direct": a juce::AudioIODeviceType that drives a class-compliant USB
// audio interface itself (plugin/usb), in place of the Android audio stack.
// Android-only: the implementation lives in src/UsbDirectAudioDevice.cpp and
// is added to the plugin target only for T3K_ANDROID builds.
//
// While a USB Direct device is open the interface belongs to this app;
// closing it hands the interface back to Android.
//
// Registration happens in StandaloneAudioSettings' constructor, where the
// standalone holder's AudioDeviceManager exists; Oboe stays the default and
// the fallback.

#include <functional>

#include <juce_audio_devices/juce_audio_devices.h>

namespace t3k {

/** An interface is attached and the user has allowed this app to use it. */
bool usbDirectReady();

/** Called on the message thread each time an interface becomes ready:
    plugged in with access already given, or access just given. One listener
    (the audio settings); null removes it. */
void setUsbDirectReadyCallback(std::function<void()> callback);

class UsbDirectAudioIODeviceType : public juce::AudioIODeviceType {
 public:
  UsbDirectAudioIODeviceType();
  ~UsbDirectAudioIODeviceType() override = default;

  void scanForDevices() override;
  juce::StringArray getDeviceNames(bool wantInputNames = false) const override;
  int getDefaultDeviceIndex(bool forInput) const override;
  int getIndexOfDevice(juce::AudioIODevice* device, bool asInput) const override;
  bool hasSeparateInputsAndOutputs() const override { return false; }
  juce::AudioIODevice* createDevice(const juce::String& outputDeviceName,
                                    const juce::String& inputDeviceName) override;

 private:
  bool available_ = false;
  juce::String deviceName_;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(UsbDirectAudioIODeviceType)
};

}  // namespace t3k
