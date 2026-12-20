# Reuse the shipped processor, NAM registration, and JUCE module objects.
# Linking JUCE modules separately would compile them a second time.
if (NOT ANDROID AND NOT T3K_IOS)
    add_executable(RigBudget EXCLUDE_FROM_ALL main.cpp)
    target_link_libraries(RigBudget PRIVATE TONE3000)
    target_include_directories(RigBudget PRIVATE $<TARGET_PROPERTY:TONE3000,INCLUDE_DIRECTORIES>)
    target_compile_definitions(RigBudget PRIVATE $<TARGET_PROPERTY:TONE3000,COMPILE_DEFINITIONS>)
    target_compile_features(RigBudget PRIVATE cxx_std_20)
endif()
