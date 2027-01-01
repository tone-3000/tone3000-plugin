# Android: what the Standalone app needs beyond the shared plugin target.
# The Gradle project in android/ runs this configure through its
# externalNativeBuild and packages the library with JUCE's Java glue (see
# docs/android.md).

function(t3k_configure_android target)
    set(app ${target}_Standalone)

    # JUCE's Java glue loads the app with System.loadLibrary("juce_jni"), and
    # JUCE leaves a target's output name alone on Android.
    set_target_properties(${app} PROPERTIES OUTPUT_NAME juce_jni)

    # JUCE starts the app by dlsym-ing juce_CreateApplication out of that
    # library. The plugin wrappers are built with hidden visibility, which
    # makes the symbol local: the activity then starts into a blank window.
    set_target_properties(${app} PROPERTIES
        CXX_VISIBILITY_PRESET default
        C_VISIBILITY_PRESET default
    )

    # On the shared-code target, where JUCE's modules are compiled.
    target_compile_definitions(${target} PRIVATE
        # JuceActivity declares the appOnResume / appNewIntent natives, and
        # juce_gui_basics only implements them when this names the activity
        # class. The intent handler they call is part of push notifications.
        JUCE_PUSH_NOTIFICATIONS_ACTIVITY="com/rmsl/juce/JuceActivity"
        JUCE_PUSH_NOTIFICATIONS=1
        # getEnv(), AndroidContext and the other JNI helpers the Android
        # sources use.
        JUCE_CORE_INCLUDE_JNI_HELPERS=1
    )

    # Audio-thread scheduling, and USB Direct: the driver core (plugin/usb)
    # over usbfs, as a JUCE device.
    target_sources(${target} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/android/AudioThread.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/android/PresetDocuments.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/usb/android/UsbfsTransport.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/UsbDirectAudioDevice.cpp
    )
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(${target} PRIVATE t3k_usb_audio aaudio)
endfunction()
