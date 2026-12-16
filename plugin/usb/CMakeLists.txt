# t3k_usb_audio: the USB audio driver core behind USB Direct on Android.
#
# Plain C++: no JUCE, no JNI, no OS headers, so it builds on every desktop
# host, where its GoogleTest suite (test/) runs, as well as for Android,
# where cmake/Android.cmake links it into the app with the usbfs transport.
# Platform code stays out of it.

add_library(t3k_usb_audio STATIC
    AudioRing.cpp
    ClockModel.cpp
    DspBlockQueue.cpp
    OutputEnvelope.cpp
    PcmConvert.cpp
    StreamPlan.cpp
    UacControl.cpp
    UacDescriptors.cpp
    UsbAudioStream.cpp
)

target_include_directories(t3k_usb_audio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(t3k_usb_audio PUBLIC cxx_std_17)
if (NOT MSVC)
    target_compile_options(t3k_usb_audio PRIVATE -Wall -Wextra)
endif()
