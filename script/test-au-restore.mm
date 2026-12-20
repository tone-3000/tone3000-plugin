/*
macOS AUv2 smoke for #437. Register the build under test, then run from the repo root:

(
  bin=$(mktemp -t test-au-restore) || exit 1
  trap 'rm -f "$bin"' EXIT
  xcrun clang++ -std=c++17 -fobjc-arc script/test-au-restore.mm -framework Foundation \
    -framework AudioToolbox -framework AudioUnit -o "$bin" && "$bin"
)

Unpatched JUCE 9.0.7 should report PresentPreset=1 (expected 0) on unchanged restore.
This measures synchronous AU property calls only. It doesn't run Logic or render audio.
*/

#import <AudioToolbox/AudioToolbox.h>
#import <Foundation/Foundation.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr auto global = kAudioUnitScope_Global;
constexpr auto preset = kAudioUnitProperty_PresentPreset;

void expect(bool ok, const char* message) {
  if (!ok)
    throw std::runtime_error(message);
}

void auOK(OSStatus status, const char* operation) {
  if (status != noErr)
    throw std::runtime_error(std::string(operation) + " failed: " + std::to_string(status));
}

void listener(void* context, AudioUnit, AudioUnitPropertyID property, AudioUnitScope scope,
              AudioUnitElement element) {
  if (property == preset && scope == global && element == 0)
    ++*static_cast<std::atomic<int>*>(context);
}

struct Unit {
  AudioUnit au = nullptr;
  std::atomic<int> events{0};

  ~Unit() {
    if (au) {
      AudioUnitRemovePropertyListenerWithUserData(au, preset, listener, &events);
      AudioUnitUninitialize(au);
      AudioComponentInstanceDispose(au);
    }
  }

  template <typename T>
  T get(AudioUnitPropertyID id, AudioUnitScope scope = global) {
    T value{};
    UInt32 size = sizeof(value);
    auOK(AudioUnitGetProperty(au, id, scope, 0, &value, &size), "GetProperty");
    expect(size == sizeof(value), "Unexpected AU property size");
    return value;
  }

  template <typename T>
  void set(AudioUnitPropertyID id, T value, AudioUnitScope scope = global) {
    auOK(AudioUnitSetProperty(au, id, scope, 0, &value, sizeof(value)), "SetProperty");
  }

  void open(AudioComponent component) {
    auOK(AudioComponentInstanceNew(component, &au), "InstanceNew");
    set(kAudioUnitProperty_SampleRate, 48000.0, kAudioUnitScope_Input);
    set(kAudioUnitProperty_SampleRate, 48000.0, kAudioUnitScope_Output);
    set(kAudioUnitProperty_MaximumFramesPerSlice, UInt32{128});
    auOK(AudioUnitInitialize(au), "Initialize");
    expect(get<Float64>(kAudioUnitProperty_SampleRate, kAudioUnitScope_Input) == 48000 &&
               get<Float64>(kAudioUnitProperty_SampleRate, kAudioUnitScope_Output) == 48000 &&
               get<UInt32>(kAudioUnitProperty_MaximumFramesPerSlice) == 128,
           "Expected 48 kHz and 128 frames per slice");
    auOK(AudioUnitAddPropertyListener(au, preset, listener, &events), "AddPropertyListener");
  }

  void expectPreset(NSString* name, SInt32 number = -1) {
    auto current = get<AUPreset>(preset);
    NSString* actual = CFBridgingRelease(current.presetName);
    expect(current.presetNumber == number && [actual isEqualToString:name], "Wrong PresentPreset");
  }

  bool run(int index) {
    expectPreset(@"Untitled");
    auto latency = get<Float64>(kAudioUnitProperty_Latency);
    NSDictionary* saved = CFBridgingRelease(get<CFPropertyListRef>(kAudioUnitProperty_ClassInfo));
    NSString* key = (__bridge NSString*)CFSTR(kAUPresetNameKey);
    expect([saved[key] isEqual:@"Untitled"], "Unexpected ClassInfo preset name");
    NSMutableDictionary* state = [saved mutableCopy];

    // JUCE orders parameters by version hint. inputLevel has hint 1 and defaults to 0.5.
    UInt32 bytes = 0;
    auOK(AudioUnitGetPropertyInfo(au, kAudioUnitProperty_ParameterList, global, 0, &bytes, nullptr),
         "ParameterList size");
    expect(bytes && bytes % sizeof(AudioUnitParameterID) == 0, "Invalid parameter list");
    std::vector<AudioUnitParameterID> ids(bytes / sizeof(AudioUnitParameterID));
    auOK(AudioUnitGetProperty(au, kAudioUnitProperty_ParameterList, global, 0, ids.data(), &bytes),
         "ParameterList");
    auto expectLevel = [&](float expected) {
      Float32 value = 0;
      auOK(AudioUnitGetParameter(au, ids.front(), global, 0, &value), "GetParameter");
      expect(std::abs(value - expected) < 1e-5f, "Unexpected inputLevel");
    };

    bool passed = true;
    auto restore = [&](const char* label, NSString* name, int expected) {
      events = 0;
      set(kAudioUnitProperty_ClassInfo, (__bridge CFPropertyListRef)state);
      const int count = events.load();
      std::printf("AU %d %s: PresentPreset=%d (expected %d)\n", index, label, count, expected);
      passed &= count == expected;
      expectPreset(name);
      expectLevel(0.5f);
      expect(get<Float64>(kAudioUnitProperty_Latency) == latency, "Latency changed on restore");
    };

    expectLevel(0.5f);
    if (index == 2) {
      // Reopening a saved user preset changes the fresh instance's name.
      state[key] = @"Session";
      restore("fresh named", @"Session", 1);
      restore("repeat named", @"Session", 0);
      state[key] = @"Untitled";
      restore("return to default", @"Untitled", 1);
    }
    restore("unchanged", @"Untitled", 0);
    auOK(AudioUnitSetParameter(au, ids.front(), global, 0, 0.25f, 0), "SetParameter");
    expectLevel(0.25f);
    state[key] = [@"Untitled" mutableCopy];  // Equal text in a distinct string object.
    restore("parameter reset", @"Untitled", 0);
    NSMutableString* firstName = [@"Smoke" mutableCopy];
    state[key] = firstName;
    restore("renamed", @"Smoke", 1);
    state[key] = @"Smoke";
    restore("repeat", @"Smoke", 0);
    [firstName setString:@"Discarded"];
    expectPreset(@"Smoke");
    [state removeObjectForKey:key];
    restore("fallback", @"Untitled", 1);
    restore("repeat fallback", @"Untitled", 0);
    set(preset, AUPreset{-2, CFSTR("Untitled")});
    expectPreset(@"Untitled", -2);
    restore("number changed", @"Untitled", 1);
    return passed;
  }
};
}  // namespace

int main() {
  @autoreleasepool {
    try {
      AudioComponentDescription desc{kAudioUnitType_MusicEffect, 'T3K0', 'TFTF', 0,
                                     kAudioComponentFlag_IsV3AudioUnit};
      AudioComponent component = AudioComponentFindNext(nullptr, &desc);
      expect(component != nullptr, "Register the TONE3000 AUv2 component first");
      auOK(AudioComponentGetDescription(component, &desc), "GetDescription");
      expect(!(desc.componentFlags & kAudioComponentFlag_IsV3AudioUnit), "Expected AUv2");
      UInt32 version = 0;
      auOK(AudioComponentGetVersion(component, &version), "GetVersion");
      std::printf("TONE3000 AU %u.%u.%u\n", version >> 16, (version >> 8) & 255, version & 255);
      expect(version >= 14, "Expected TONE3000 0.0.14 or newer");
      Unit first, second;
      first.open(component);
      second.open(component);
      bool passed = first.run(1);
      passed &= second.run(2);
      return passed ? 0 : 1;
    } catch (const std::exception& error) {
      std::fprintf(stderr, "%s\n", error.what());
      return 1;
    }
  }
}
