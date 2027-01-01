cmake_minimum_required(VERSION 3.22)
project(BloodEqTrial LANGUAGES C CXX)

find_program(BLOOD_COMPILER blood REQUIRED)
set(plugin "${CMAKE_CURRENT_SOURCE_DIR}/../../../plugin" CACHE PATH "TONE3000 source directory")
set(JUCE_SOURCE_DIR "" CACHE PATH "JUCE 9.0.7 checkout")
set(JUCE_MODULES_ONLY ON)
add_subdirectory("${JUCE_SOURCE_DIR}" juce EXCLUDE_FROM_ALL)
add_compile_definitions(JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0)
option(T3K_EQ_SEPARATE_OPS "Disable FP contraction for the rounding control" OFF)
if(NOT MSVC)
  add_compile_options(-fsigned-char)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT T3K_EQ_SEPARATE_OPS)
    add_compile_options(-ffp-contract=on)
    add_compile_definitions(T3K_EQ_CLANG_CONTRACT=1)
  else()
    add_compile_options(-ffp-contract=off)
  endif()
endif()
enable_testing()
set(src "${CMAKE_CURRENT_SOURCE_DIR}")
set(lib "${CMAKE_CURRENT_BINARY_DIR}/${CMAKE_SHARED_LIBRARY_PREFIX}eq${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(header "${CMAKE_CURRENT_BINARY_DIR}/eq_ffi.h")
set(link "${lib}")
if(WIN32)
  set(link "${CMAKE_CURRENT_BINARY_DIR}/eq.lib")
  set(importlib "${link}")
endif()

add_custom_command(
  OUTPUT "${lib}" ${importlib} "${header}"
  WORKING_DIRECTORY "${src}"
  COMMAND "${BLOOD_COMPILER}" check
  COMMAND "${BLOOD_COMPILER}" lint
  COMMAND "${BLOOD_COMPILER}" build "eq" --emit cdylib --emit-header "${header}"
          --release --opt 3 -o "${lib}"
  DEPENDS package.blood package.lock eq.blood eq_tests.blood
  VERBATIM)
add_executable(eq_bench "${src}/bench.cpp" "${plugin}/src/BlockEq.cpp" "${header}")
target_compile_features(eq_bench PRIVATE cxx_std_20)
target_include_directories(eq_bench PRIVATE
  "${CMAKE_CURRENT_BINARY_DIR}" "${plugin}/include")
target_link_libraries(eq_bench PRIVATE "${link}" juce::juce_data_structures juce::juce_dsp)
add_test(NAME eq COMMAND eq_bench)
