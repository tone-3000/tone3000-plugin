if (NOT ANDROID AND NOT T3K_IOS)
    # Link the desktop processor with its existing JUCE objects and NAM registrations.
    add_executable(Soundcheck EXCLUDE_FROM_ALL main.cpp)
    target_link_libraries(Soundcheck PRIVATE TONE3000)
    target_include_directories(Soundcheck PRIVATE $<TARGET_PROPERTY:TONE3000,INCLUDE_DIRECTORIES>)
    target_compile_definitions(Soundcheck PRIVATE $<TARGET_PROPERTY:TONE3000,COMPILE_DEFINITIONS>)
    target_compile_features(Soundcheck PRIVATE cxx_std_20)
endif()
