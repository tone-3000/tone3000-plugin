# JUCE's AUv2 wrapper includes AUBase.cpp by module-relative path. Shadow
# only that include for this target. The SDK otherwise sends PresentPreset
# during every ClassInfo restore, before the processor sees the state (#437).
set(_source "juce_audio_plugin_client/AU/AudioUnitSDK/AUBase.cpp")
set(_sdk "${LIB_DIR}/juce/modules/${_source}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_sdk}")
file(READ "${_sdk}" _original)
string(REPLACE [=[	const auto* const name = static_cast<CFStringRef>(CFDictionaryGetValue(dict, kNameString));
	if (mCurrentPreset.presetName != nullptr) {
		CFRelease(mCurrentPreset.presetName);
	}
	if ((name != nullptr) && (CFGetTypeID(name) == CFStringGetTypeID())) {
		mCurrentPreset.presetName = name;
		mCurrentPreset.presetNumber = -1;
	} else { // no name entry make the default one
		mCurrentPreset.presetName = kUntitledString;
		mCurrentPreset.presetNumber = -1;
	}

	CFRetain(mCurrentPreset.presetName);
	PropertyChanged(kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0);]=] [=[	const auto* const name = static_cast<CFStringRef>(CFDictionaryGetValue(dict, kNameString));
	const auto restoredName = (name != nullptr && CFGetTypeID(name) == CFStringGetTypeID())
	                              ? name : kUntitledString;
	const bool changed = mCurrentPreset.presetNumber != -1 || mCurrentPreset.presetName == nullptr ||
	                     !CFEqual(mCurrentPreset.presetName, restoredName);
	CFRetain(restoredName);
	if (mCurrentPreset.presetName != nullptr)
		CFRelease(mCurrentPreset.presetName);
	mCurrentPreset.presetName = restoredName;
	mCurrentPreset.presetNumber = -1;
	if (changed)
		PropertyChanged(kAudioUnitProperty_PresentPreset, kAudioUnitScope_Global, 0);]=] _patched "${_original}")
if(_patched STREQUAL _original)
    message(FATAL_ERROR "JUCE AUBase::RestoreState changed. Review the PresentPreset guard.")
endif()
set(_overlay "${CMAKE_CURRENT_BINARY_DIR}/au-restore")
file(CONFIGURE OUTPUT "${_overlay}/${_source}" CONTENT "${_patched}" @ONLY)
target_include_directories(${PROJECT_NAME}_AU BEFORE PRIVATE "${_overlay}")
