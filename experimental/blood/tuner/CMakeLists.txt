# Opt-in only. Keep the toolchain and archive out of ordinary plugin builds.
cmake_minimum_required(VERSION 3.22)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(BloodTunerBench LANGUAGES C CXX)
    set(JUCE_MODULES_ONLY ON)
    add_subdirectory("${JUCE_SOURCE_DIR}" juce EXCLUDE_FROM_ALL)
endif()
set(importlib "")
if(CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "The experimental Blood tuner requires a native build")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|aarch64)$")
    set(kind staticlib)
    set(binary "${CMAKE_CURRENT_BINARY_DIR}/libt3k_yin.a")
    set(libraries "${binary}" m pthread ${CMAKE_DL_LIBS})
elseif(WIN32 AND MSVC AND CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR
       AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$")
    # Blood 0.0.23 has no Windows staticlib target. Only the standalone
    # comparison loads this DLL. Do not add a runtime DLL to the plug-in.
    set(kind cdylib)
    set(binary "${CMAKE_CURRENT_BINARY_DIR}/t3k_yin.dll")
    set(importlib "${CMAKE_CURRENT_BINARY_DIR}/t3k_yin.lib")
    set(libraries "${importlib}")
else()
    message(FATAL_ERROR "Blood tuner: Linux x86-64 or arm64, or Windows x64 MSVC for the benchmark only")
endif()

find_program(BLOOD_COMPILER blood REQUIRED)
set(header "${CMAKE_CURRENT_BINARY_DIR}/tuner_ffi.h")
add_custom_command(
    OUTPUT "${binary}" ${importlib} "${header}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMAND "${BLOOD_COMPILER}" check
    COMMAND "${BLOOD_COMPILER}" lint
    COMMAND "${CMAKE_COMMAND}" -E env BLOOD_CPU=generic
            "${BLOOD_COMPILER}" build tuner --emit ${kind} --emit-header "${header}"
            --rt-prefix t3k_tuner --release --opt 3 -o "${binary}"
    DEPENDS package.blood package.lock tuner.blood tuner_tests.blood
    VERBATIM)
add_custom_target(blood_yin DEPENDS "${binary}" ${importlib} "${header}")
add_library(blood_tuner INTERFACE)
add_dependencies(blood_tuner blood_yin)
target_include_directories(blood_tuner INTERFACE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(blood_tuner INTERFACE ${libraries})

if(TARGET TONE3000)
    foreach(target IN ITEMS TONE3000 DspTests)
        target_compile_definitions(${target} PRIVATE T3K_BLOOD_TUNER=1)
        target_link_libraries(${target} PRIVATE blood_tuner)
    endforeach()
endif()

# Use the actual detector twice. Change only the class name, the backend
# switch and a test hook to force one fresh analysis per simulated UI tick.
set(root "${CMAKE_CURRENT_SOURCE_DIR}/../../../plugin")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             "${root}/src/TunerDetector.cpp" "${root}/include/TunerDetector.h")
file(READ "${root}/include/TunerDetector.h" declaration)
file(READ "${root}/src/TunerDetector.cpp" implementation)
string(REPLACE "void prepare(double sampleRate);" [=[
  void prepare(double sampleRate);
  void expireForBenchmark() { lastAnalysisMs = -kAnalysisIntervalMs; }
]=] declaration "${declaration}")
string(REPLACE "#include \"TunerDetector.h\"" "${declaration}" reference "${implementation}")
string(REPLACE "TunerDetector" "BloodTunerDetector" candidate "${reference}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/tuner_comparison.h"
     CONTENT "@reference@\n#define T3K_BLOOD_TUNER 1\n@candidate@" @ONLY)
add_executable(TunerBloodBench EXCLUDE_FROM_ALL bench.cpp)
target_compile_features(TunerBloodBench PRIVATE cxx_std_20)
target_compile_definitions(TunerBloodBench PRIVATE JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 JUCE_USE_CURL=0)
target_link_libraries(TunerBloodBench PRIVATE juce::juce_core blood_tuner)
if(WIN32 AND CMAKE_CONFIGURATION_TYPES)
    # Keep one executable per configuration beside the single release DLL.
    set_target_properties(TunerBloodBench PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}>"
        OUTPUT_NAME "TunerBloodBench-$<CONFIG>")
endif()

# Standalone measurements only. No Rust toolchain or control library in the plug-in.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    option(T3K_YIN_CONTROLS "Compare the same search in C++ and Rust" OFF)
    if(T3K_YIN_CONTROLS)
        find_program(RUSTC rustc REQUIRED)
        set(rust_lib "${CMAKE_CURRENT_BINARY_DIR}/${CMAKE_SHARED_LIBRARY_PREFIX}t3k_rust_yin${CMAKE_SHARED_LIBRARY_SUFFIX}")
        if(WIN32)
            set(rust_import "${rust_lib}.lib")
        endif()
        add_custom_command(
            OUTPUT "${rust_lib}" ${rust_import}
            COMMAND "${RUSTC}" --edition 2024 --crate-type cdylib --crate-name t3k_rust_yin
                    -C panic=abort -C opt-level=3 -o "${rust_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/control.rs"
            DEPENDS control.rs
            VERBATIM)
        add_custom_target(rust_yin_build DEPENDS "${rust_lib}" ${rust_import})
        add_library(rust_yin SHARED IMPORTED)
        set_target_properties(rust_yin PROPERTIES IMPORTED_LOCATION "${rust_lib}"
                              IMPORTED_NO_SONAME TRUE)
        if(WIN32)
            set_target_properties(rust_yin PROPERTIES IMPORTED_IMPLIB "${rust_import}")
        endif()
        add_dependencies(TunerBloodBench rust_yin_build)
        target_sources(TunerBloodBench PRIVATE control.cpp)
        target_compile_definitions(TunerBloodBench PRIVATE T3K_YIN_CONTROLS=1)
        target_link_libraries(TunerBloodBench PRIVATE rust_yin)
    endif()
endif()
