# The platform switches the build reads besides T3K_IOS, which has to be
# known before project() and is set where it is needed (see the root
# CMakeLists.txt). Included after project(): the NDK's toolchain file sets
# CMAKE_SYSTEM_NAME there.
#
#   T3K_ANDROID  Android: the Standalone app only (see cmake/Android.cmake)
#   T3K_LINUX    desktop Linux: X11, JACK, curl and the static FreeType.
#                Android is UNIX and not APPLE as well, so it is excluded
#                by name.
if(CMAKE_SYSTEM_NAME STREQUAL "Android")
    set(T3K_ANDROID TRUE)
endif()
if(UNIX AND NOT APPLE AND NOT T3K_ANDROID)
    set(T3K_LINUX TRUE)
endif()
