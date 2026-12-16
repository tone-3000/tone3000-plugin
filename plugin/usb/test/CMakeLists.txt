# The USB driver core's GoogleTest suite: no JUCE at all, like the core.
# fixtures/ holds descriptor blobs captured from real interfaces.

add_executable(UsbTests
    audio_ring_tests.cpp
    clock_model_tests.cpp
    dsp_block_queue_tests.cpp
    output_envelope_tests.cpp
    pcm_convert_tests.cpp
    stream_plan_tests.cpp
    uac_control_tests.cpp
    uac_descriptors_tests.cpp
    usbaudiostream_tests.cpp
)

target_link_libraries(UsbTests PRIVATE t3k_usb_audio GTest::gtest GTest::gtest_main)
target_compile_definitions(UsbTests PRIVATE
    T3K_USB_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
)

include(GoogleTest)
gtest_discover_tests(UsbTests)
