cmake_minimum_required(VERSION 3.22)
project(BloodResamplingBench LANGUAGES CXX)

option(WITH_BLOOD "Also compare the Blood adapter against stock" ON)
set(plugin "${CMAKE_CURRENT_SOURCE_DIR}/../../plugin")
if(NOT EXISTS "${plugin}/AudioDSPTools/dsp/ResamplingContainer/ResamplingContainer.h")
  message(FATAL_ERROR "Initialize the plugin/AudioDSPTools submodule")
endif()

enable_testing()
function(add_resampling_bench target test_name)
  add_executable(${target} resampling/bench.cpp)
  target_compile_features(${target} PRIVATE cxx_std_20)
  target_include_directories(${target} PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}" "${plugin}/include" "${plugin}/AudioDSPTools")
  if(NOT MSVC)
    # As in the project root, WDL needs signed char on arm64.
    target_compile_options(${target} PRIVATE -fsigned-char)
  endif()
  add_test(NAME ${test_name} COMMAND ${target})
endfunction()

add_resampling_bench(resampling_cpp_bench resampling_cpp)
target_compile_definitions(resampling_cpp_bench PRIVATE T3K_COMPACT_CPP=1)

if(NOT WITH_BLOOD)
  return()
endif()
find_program(BLOOD_COMPILER blood REQUIRED)
set(lib "${CMAKE_CURRENT_BINARY_DIR}/${CMAKE_SHARED_LIBRARY_PREFIX}resampling${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(header "${CMAKE_CURRENT_BINARY_DIR}/resampling_ffi.h")
set(link "${lib}")
if(WIN32)
  set(link "${CMAKE_CURRENT_BINARY_DIR}/resampling.lib")
  set(importlib "${link}")
endif()
add_custom_command(
  OUTPUT "${lib}" ${importlib} "${header}"
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/resampling"
  COMMAND "${BLOOD_COMPILER}" check
  COMMAND "${BLOOD_COMPILER}" lint
  COMMAND "${BLOOD_COMPILER}" build resampling --emit cdylib --emit-header "${header}"
          --release --opt 3 -o "${lib}"
  DEPENDS resampling/package.blood resampling/package.lock
          resampling/resampling.blood resampling/resampling_tests.blood
  VERBATIM)
add_resampling_bench(resampling_bench resampling)
target_sources(resampling_bench PRIVATE "${header}")
target_link_libraries(resampling_bench PRIVATE "${link}")
