cmake_minimum_required(VERSION 3.22.1)

# Minimum OS version; see the comment in the root CMakeLists.txt (iOS needs
# an iOS version here, not the macOS floor). Repeated here (before project())
# so a standalone configure of this directory gets the same floor instead of
# the build host's OS version.
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(T3K_IOS TRUE)
endif()

# Repeated for a standalone configure of this directory; see the comment in
# the root CMakeLists.txt. No pre-project() timing requirement here (unlike
# T3K_IOS above), since Android has no deployment-target floor to force into
# the cache before project().
if(CMAKE_SYSTEM_NAME STREQUAL "Android")
    set(T3K_ANDROID TRUE)
endif()

if(T3K_IOS)
    if(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET OR CMAKE_OSX_DEPLOYMENT_TARGET STREQUAL "")
        set(CMAKE_OSX_DEPLOYMENT_TARGET "16.0" CACHE STRING "Minimum iOS version" FORCE)
    endif()
elseif(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET OR CMAKE_OSX_DEPLOYMENT_TARGET STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "Minimum macOS version" FORCE)
endif()

# Required by JUCE
set(PLUGIN_NAME "TONE3000")            # Name of the plugin (used in the UI)
set(PLUGIN_CODE T3K0)                # Unique 4-letter code for the plugin

# Version comes from the repo-root VERSION file (single source of truth).
# Read here too so this directory still configures standalone. The file may
# carry a pre-release stage (0.0.14-beta): T3K_VERSION_FULL is the whole
# string, T3K_VERSION its numeric part (see the root CMakeLists.txt).
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" T3K_VERSION_FULL)
string(STRIP "${T3K_VERSION_FULL}" T3K_VERSION_FULL)
string(REGEX REPLACE "-.*$" "" T3K_VERSION "${T3K_VERSION_FULL}")
# Only when configured standalone. As a subdirectory the root CMakeLists
# already registers VERSION as a configure dependency; registering it
# again (via ../VERSION) makes Ninja reject the duplicate output path.
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION")
endif()

project(TONE3000 VERSION ${T3K_VERSION})   # Set version of the plugin

option(HEADLESS "Disable GUI (headless/embedded build)" OFF)
# The UI's testbed app (plugin/ui/testbed: scenario captures, pixel compare,
# --selftest, --bench) as part of this build; registers its self-tests with
# ctest. Also configurable on its own: cmake -S plugin/ui/testbed -B build-ui.
option(T3K_BUILD_UI_TESTBED "Build the UI testbed (UiTestbed) and register its self-tests" OFF)
option(BUILD_AAX "Build AAX (Avid) format" ON)
option(BUILD_LV2 "Build LV2 format (native Linux plugin standard)" ON)
option(BUILD_CLAP "Build CLAP format (via clap-juce-extensions)" ON)
set(_plugin_formats "VST3") # Default plugin format

# iOS has no desktop plugin host, so none of the desktop formats apply: VST3,
# AU (the v2 wrapper), AAX, LV2 and CLAP are all macOS/Windows/Linux only.
# What ships on an iPad is the Standalone app with an AUv3 app extension
# inside it (TONE3000.app/PlugIns/TONE3000.appex): installing the app is what
# registers the plugin with GarageBand, AUM, Logic and the other hosts. JUCE
# makes the Standalone depend on the AUv3 and embeds it, so building the app
# target builds both (see docs/ios.md).
if (T3K_IOS)
    set(_plugin_formats "AUv3")
    set(BUILD_AAX OFF)
    set(BUILD_LV2 OFF)
    set(BUILD_CLAP OFF)
elseif (T3K_ANDROID)
    # Android has no plugin host format: only the Standalone app is built.
    set(_plugin_formats "")
    set(BUILD_AAX OFF)
    set(BUILD_LV2 OFF)
    set(BUILD_CLAP OFF)
endif()

# Build for Desktop or Embedded
if (NOT HEADLESS)
    list(APPEND _plugin_formats "Standalone")   # Add Standalone format
    # Enable AU (Apple) format on macOS
    if (APPLE AND NOT T3K_IOS)
        list(APPEND _plugin_formats "AU")
    endif()
    if (BUILD_AAX)
        list(APPEND _plugin_formats "AAX")
    endif()
    if (BUILD_LV2)
        list(APPEND _plugin_formats "LV2")
    endif()
    set(VST3_MANIFEST TRUE)                     # Create moduleinfo.json for VST3
    add_compile_definitions(HEADLESS=0)
else()
    find_package(JUCE CONFIG REQUIRED)          # maybe remove?
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF) # Disable LTO
    set(VST3_MANIFEST FALSE)                    # Maybe remove?
    add_compile_definitions(HEADLESS=1)
endif()

# NeuralAmpModelerCore's own CMake project is deliberately not added here.
# Nothing in this build needs it: the NAM static library below is compiled
# from NAM_SRC to keep the submodule pristine, and the include paths and
# NAM_ENABLE_A2_FAST definition that project sets are directory scoped, so
# both are set explicitly below. Adding it would bring in only the
# submodule's own dev tools (benchmarks, render, run_tests) and tie our
# configure to a CMakeLists we don't control: it hard-fails with
# "Unrecognized Platform!" on anything but Darwin, Linux and Windows, iOS
# included.
# To build those tools, configure the submodule on its own:
#   cmake -S plugin/NeuralAmpModelerCore -B build-nam-tools

# With no CMAKE_BUILD_TYPE on a single-config generator, default the cache to
# Debug, so a bare `cmake -B build -S .` gives a debug build.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type (Release, Debug, RelWithDebInfo, MinSizeRel)" FORCE)
    message(STATUS "No build type specified; defaulting to Debug")
endif()

# NAM static library, built here (not in the submodule) to keep the submodule
# pristine.
# Must be linked with -force_load/--whole-archive so the static
# ConfigParserHelper registrations (WaveNet, LSTM, SlimmableContainer, ...)
# are not stripped.
set(NAM_SRC "${CMAKE_CURRENT_SOURCE_DIR}/NeuralAmpModelerCore/NAM")
# A2 models run on the simd engine of nam-a2-engine: its two C files, its
# NeuralAmpModelerCore adapter, and NamA2Engine.cpp, which registers it with
# core. They are part of this library so that everything that links NAM (the
# plugin, the tests) gets the same A2 implementation.
set(NAM_A2_ENGINE "${CMAKE_CURRENT_SOURCE_DIR}/nam-a2-engine")
add_library(NAM STATIC
    ${NAM_SRC}/activations.cpp
    ${NAM_SRC}/conv1d.cpp
    ${NAM_SRC}/container.cpp
    ${NAM_SRC}/convnet.cpp
    ${NAM_SRC}/dsp.cpp
    ${NAM_SRC}/get_dsp.cpp
    ${NAM_SRC}/linear.cpp
    ${NAM_SRC}/lstm.cpp
    ${NAM_SRC}/nam_file.cpp
    ${NAM_SRC}/ring_buffer.cpp
    ${NAM_SRC}/sequential.cpp
    ${NAM_SRC}/standard/a2/model.cpp
    ${NAM_SRC}/util.cpp
    ${NAM_SRC}/wav.cpp
    ${NAM_SRC}/wavenet/model.cpp
    ${NAM_SRC}/wavenet/slimmable.cpp
    ${NAM_A2_ENGINE}/engines/simd/a2lite/nam_a2lite.c
    ${NAM_A2_ENGINE}/engines/simd/a2full/nam_a2full.c
    ${NAM_A2_ENGINE}/adapters/nam-core/a2_engine_dsp.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/NamA2Engine.cpp
)
target_include_directories(NAM PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/NeuralAmpModelerCore
    ${CMAKE_CURRENT_SOURCE_DIR}/NeuralAmpModelerCore/Dependencies/eigen
    ${CMAKE_CURRENT_SOURCE_DIR}/NeuralAmpModelerCore/Dependencies/nlohmann
)
target_include_directories(NAM PRIVATE
    ${NAM_A2_ENGINE}/engines/simd/a2lite
    ${NAM_A2_ENGINE}/engines/simd/a2full
    ${NAM_A2_ENGINE}/adapters/nam-core
)
target_compile_options(NAM PRIVATE -fPIC)
# Hidden visibility, matching what JUCE sets on the plugin targets (NAM is a
# separate target and gets none of that). Left visible, GCC exports the
# header-inline ConfigParserRegistry singleton as STB_GNU_UNIQUE, which glibc
# resolves process-wide even across RTLD_LOCAL dlopens: a host with two
# formats installed (LV2 and VST3, say) shares one registry between both
# binaries, each still runs its own static parser registrations, and the
# duplicate-name throw escapes dlopen and aborts the host (issue #59).
set_target_properties(NAM PROPERTIES
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN TRUE)
# Second guard for the same bug (GCC-only flag; Clang never emits unique
# symbols). It also keeps the .so dlclose'able: unique symbols pin a loaded
# library NODELETE.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(NAM PRIVATE -fno-gnu-unique)
endif()
# Core recognises A2-Lite and A2-Full models and hands them to the engine.
target_compile_definitions(NAM PRIVATE NAM_ENABLE_A2_FAST)

# macOS shows the icns verbatim (no system mask before Tahoe), so its artwork
# bakes in Apple's icon grid: a rounded-rect chip with margins on a transparent
# canvas. Windows wants the full-bleed square. Both derive from the t3k mark;
# regen notes in design/app-icon-macos.svg.
# iOS masks the icon itself (the springboard applies the squircle), so it wants
# the full-bleed square like Windows, not the macOS artwork with baked-in margins.
if(APPLE AND NOT T3K_IOS)
    set(_app_icon "${CMAKE_CURRENT_SOURCE_DIR}/icon/icon-macos.png")
else()
    set(_app_icon "${CMAKE_CURRENT_SOURCE_DIR}/icon/icon.png")
endif()

# Extra juce_add_plugin arguments for the iOS app. Kept in one list so the
# call below stays a single unchanged block on every other platform.
#
# - BUNDLE_ID: T3K_IOS_BUNDLE_ID, defaulting to the project's own id. Pass
#   -DT3K_IOS_BUNDLE_ID=<your id> to sign under a personal team; changing it
#   on a device that already holds the app gives a fresh, empty Documents.
# - BACKGROUND_AUDIO_ENABLED: without the "audio" UIBackgroundModes entry iOS
#   suspends the audio session the moment the app leaves the foreground, which
#   also breaks Inter-App Audio style use next to a DAW.
# - FILE_SHARING_ENABLED / DOCUMENT_BROWSER_ENABLED: the local .nam and IR
#   story on iOS is the Files app. These two put the app's Documents folder in
#   Files (UIFileSharingEnabled + LSSupportsOpeningDocumentsInPlace) so a user
#   can drop captures in, and let juce::FileChooser open them in place.
# - TARGETED_DEVICE_FAMILY: "2" is iPad only. JUCE defaults to "1,2"
#   (iPhone + iPad), and App Store Connect reads the family from the binary,
#   so with the default it demands iPhone screenshots before review and would
#   let the app install on iPhones the layout was never sized for.
# - IPAD_SCREEN_ORIENTATIONS: the faceplate is landscape by design. iPhone is
#   out of scope, so no iPhone orientation list.
# - REQUIRES_FULL_SCREEN: App Store validation refuses a landscape-only iPad
#   app unless it opts out of multitasking with UIRequiresFullScreen
#   (ITMS-90474). On iPadOS 26 the key no longer blocks windowing at runtime,
#   so it changes nothing there; on older iPadOS it disables Split View, which
#   the landscape faceplate never supported anyway.
# - BUILD_VERSION: CFBundleVersion, which JUCE otherwise defaults to the
#   marketing version. App Store Connect refuses a build number it has already
#   seen for that marketing version, so with the default every upload after the
#   first bounces. T3K_IOS_BUILD_NUMBER is a plain integer for CI to override.
# - APP_GROUPS_ENABLED / APP_GROUP_IDS: the AUv3 runs in its own process with
#   its own sandbox, so without a shared container the plugin inside
#   GarageBand would see none of the presets, downloaded models or the
#   sign-in the app holds. One App Group (T3K_IOS_APP_GROUP, which defaults
#   to group.<bundle id>) puts the TONE3000 data folder in the shared
#   container for both (plugin/include/AppData.h). JUCE writes the
#   entitlement into every iOS target; the group also has to exist on the
#   App ID, which automatic signing registers. Set T3K_IOS_APP_GROUP to ""
#   for a team without the capability: both still build and run, each on its
#   own container.
# The microphone and Bluetooth permission strings the plugin already declares
# are the same keys iOS wants, so they are left in the shared block below.
set(_t3k_ios_args "")
if (T3K_IOS)
    set(T3K_IOS_BUNDLE_ID "com.TONE3000.TONE3000" CACHE STRING
        "Bundle identifier for the iOS app (override to sign under a personal team)")
    set(T3K_IOS_BUILD_NUMBER "1" CACHE STRING
        "CFBundleVersion for the iOS app: bump on every upload of one marketing version")
    set(T3K_IOS_APP_GROUP "group.${T3K_IOS_BUNDLE_ID}" CACHE STRING
        "App Group shared by the iOS app and its AUv3 (empty: no shared container)")
    set(_t3k_ios_args
        BUNDLE_ID "${T3K_IOS_BUNDLE_ID}"
        BUILD_VERSION "${T3K_IOS_BUILD_NUMBER}"
        BACKGROUND_AUDIO_ENABLED TRUE
        FILE_SHARING_ENABLED TRUE
        DOCUMENT_BROWSER_ENABLED TRUE
        TARGETED_DEVICE_FAMILY "2"
        IPAD_SCREEN_ORIENTATIONS UIInterfaceOrientationLandscapeLeft UIInterfaceOrientationLandscapeRight
        REQUIRES_FULL_SCREEN TRUE
    )
    if (T3K_IOS_APP_GROUP)
        list(APPEND _t3k_ios_args
            APP_GROUPS_ENABLED TRUE
            APP_GROUP_IDS "${T3K_IOS_APP_GROUP}")
    endif()
endif()

# LSMinimumSystemVersion is a macOS Launch Services key; on iOS the deployment
# target already rides in the binary and MinimumOSVersion, so merging a macOS
# key there would just be noise in the plist.
if (T3K_IOS)
    # The app's only encryption is standard HTTPS, which is exempt. Declaring
    # that here answers App Store Connect's export-compliance question once
    # instead of on every TestFlight upload.
    set(_t3k_plist_to_merge PLIST_TO_MERGE "<plist version=\"1.0\"><dict><key>ITSAppUsesNonExemptEncryption</key><false/></dict></plist>")
else()
    set(_t3k_plist_to_merge PLIST_TO_MERGE "<plist version=\"1.0\"><dict><key>LSMinimumSystemVersion</key><string>${CMAKE_OSX_DEPLOYMENT_TARGET}</string></dict></plist>")
endif()

juce_add_plugin(${PROJECT_NAME}
    COMPANY_NAME TONE3000
    PLUGIN_NAME ${PLUGIN_NAME}
    IS_SYNTH FALSE
    # Pro Tools insert folders. Unset is None ("Other"). Harmonic is where
    # amp sims live; Effect is the generic folder. JUCE ORs the bits so the
    # plugin shows in both.
    AAX_CATEGORY AAX_ePlugInCategory_Harmonic AAX_ePlugInCategory_Effect
    # MIDI in feeds the MidiMapper (CC/note → parameter mapping with Learn);
    # hosts route their MIDI to us, standalone merges enabled MIDI inputs.
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    PLUGIN_MANUFACTURER_CODE TFTF
    PLUGIN_CODE ${PLUGIN_CODE}
    FORMATS ${_plugin_formats}
    # The LV2 URI is the plugin's permanent identity in LV2 hosts (it keys
    # sessions and presets). Never change it once released.
    LV2URI "https://www.tone3000.com/plugin"
    PRODUCT_NAME ${PROJECT_NAME}
    VST3_AUTO_MANIFEST ${VST3_MANIFEST}
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "TONE3000 needs microphone access for audio input processing."
    # Without this Info.plist key, macOS TCC kills the app the moment the
    # Bluetooth MIDI pairing dialog touches CoreBluetooth.
    BLUETOOTH_PERMISSION_ENABLED TRUE
    BLUETOOTH_PERMISSION_TEXT "TONE3000 uses Bluetooth to find and pair Bluetooth MIDI controllers."
    # Publish the launch floor in Info.plist too. The Mach-O slices already
    # carry their minimums (10.15 Intel, 11.0 arm64), but Launch Services and
    # Finder's Get Info read LSMinimumSystemVersion, and without it the app
    # looks installable on any macOS. One value for the universal binary: the
    # Intel floor, since every arm64 Mac runs 11.0 or later anyway.
    ${_t3k_plist_to_merge}
    ${_t3k_ios_args}
    ICON_BIG "${_app_icon}"
)

# Android: the Standalone wrapper target this call creates is named
# "${PROJECT_NAME}_Standalone" ("TONE3000_Standalone"), and JUCE's own
# _juce_set_output_name() deliberately skips renaming the build output on
# Android (JUCEUtils.cmake: "if (NOT CMAKE_SYSTEM_NAME STREQUAL Android)"),
# so the CMake target's own name would otherwise become the .so basename.
# JUCE's Java glue (Java.java) hardcodes System.loadLibrary("juce_jni"), so
# OUTPUT_NAME is forced here regardless of the target's CMake name (verified
# working in the Phase 0 spike, where the target was instead named "juce_jni"
# directly - PROJECT_NAME can't be renamed here without disturbing every
# other platform, so OUTPUT_NAME is the equivalent lever for this target).
if (T3K_ANDROID AND TARGET ${PROJECT_NAME}_Standalone)
    set_target_properties(${PROJECT_NAME}_Standalone PROPERTIES OUTPUT_NAME juce_jni)

    # _juce_link_plugin_wrapper() (JUCEUtils.cmake) sets hidden visibility on
    # every plugin-format wrapper target, Standalone included, on every
    # platform - including Android, where that's fatal rather than just a
    # smaller export table: juce_juceEventsAndroidStartApp() (see
    # juce_Messaging_android.cpp) finds the app's entry point by dlopen-ing
    # this very library and dlsym-ing "juce_CreateApplication" out of it.
    # Hidden visibility demotes that symbol to local, so dlsym silently
    # returns null, JuceAppLifecycle never constructs the app, and the
    # activity boots into a blank/frozen window with no crash to point at.
    # Confirmed with llvm-nm: without this override the symbol shows up as
    # "t juce_CreateApplication" (local) rather than "T" (global/exported)
    # and is entirely absent from the dynamic symbol table (nm -D).
    # Overriding the property back to default here is enough - no JUCE
    # source patch needed, unlike most of the other configure-time patches
    # in the root CMakeLists.txt.
    set_target_properties(${PROJECT_NAME}_Standalone PROPERTIES
        CXX_VISIBILITY_PRESET default
        C_VISIBILITY_PRESET default
    )

    # NDK 27's linker still defaults to 4 KB-aligned ELF LOAD segments; newer
    # Android devices (and the Play Store from November 2025) require 16 KB
    # page-size compatibility instead. Confirmed live on a Galaxy S25 (One UI
    # 7): installing and launching this Standalone .so with the default
    # alignment surfaced Android's own "Android app compatibility" warning
    # dialog, naming this exact library ("lib/arm64-v8a/libjuce_jni.so: LOAD
    # segment not aligned") - the emulator never surfaced this, since it
    # doesn't enforce the check. Standard fix per
    # https://developer.android.com/16kb-page-size: pass max-page-size=16384
    # to the linker. NDK r28+ defaults to this; since NDK is pinned to r27
    # here (see the Oboe/AAudio.h NDK 30 conflict noted on ndkVersion in
    # android/app/build.gradle.kts), it has to be requested explicitly rather
    # than solved by an NDK bump.
    target_link_options(${PROJECT_NAME}_Standalone PRIVATE "-Wl,-z,max-page-size=16384")

    # JuceActivity.java (JUCE's stock Android activity, which the app's
    # MainActivity only subclasses - see android/ Gradle project; the natives
    # stay registered on JuceActivity, the class that declares them)
    # unconditionally declares native
    # appOnResume()/appNewIntent() methods, but JUCE only compiles their C++
    # implementation (juce_Windowing_android.cpp, part of the juce_gui_basics
    # module) when JUCE_PUSH_NOTIFICATIONS_ACTIVITY names the activity's JNI
    # class path; without it the very first onResume() throws
    # UnsatisfiedLinkError. JUCE_PUSH_NOTIFICATIONS=1 is required alongside
    # it so that file's call to juce_handleNotificationIntent() resolves
    # against the real implementation in juce_PushNotifications_android.cpp
    # (juce_gui_extra) - no Firebase/push setup is actually pulled in beyond
    # this. Neither define is set by JUCE's CMake API itself (confirmed: no
    # reference to either anywhere under extras/Build/CMake as of JUCE
    # 9.0.1).
    #
    # Set on ${PROJECT_NAME} ("TONE3000"), NOT ${PROJECT_NAME}_Standalone:
    # juce_add_plugin() compiles every JUCE module - juce_gui_basics
    # included - into the shared-code static library target (${PROJECT_NAME}
    # itself), and the various _FORMAT wrapper targets (${PROJECT_NAME}_...)
    # only link against that static library rather than recompiling any of
    # it. A PRIVATE define on the wrapper target never reaches
    # juce_gui_basics.cpp's compile step, which is why this was first tried
    # on the wrapper target and, on-device, still crashed with the exact
    # UnsatisfiedLinkError this is meant to fix (confirmed on the Pixel
    # Tablet emulator) until moved here.
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        JUCE_PUSH_NOTIFICATIONS_ACTIVITY="com/rmsl/juce/JuceActivity"
        JUCE_PUSH_NOTIFICATIONS=1
        # juce_core.h only pulls in its Android JNI helpers (getEnv(),
        # AndroidContext, AndroidIntent, AndroidUri, LocalRef, javaString(),
        # ...) behind this opt-in macro (juce_core.h: "#if
        # JUCE_CORE_INCLUDE_JNI_HELPERS && JUCE_ANDROID"), undefined (so 0)
        # by default. AudioPermissions.cpp and PresetManager.cpp's Android
        # branches both use them directly (openMicSettings' Settings intent;
        # extractFactoryPresetsFromAssets' AAssetManager lookup).
        JUCE_CORE_INCLUDE_JNI_HELPERS=1
    )
endif()

# What App Store Connect checks on upload. Nothing here changes how the app
# behaves; without it the upload is rejected or the icon goes missing.
if (T3K_IOS)
    # Apple's privacy manifest. An upload whose binary calls a "required
    # reason" API the manifest does not declare is rejected with ITMS-91053.
    # It belongs to the bundles rather than the shared code: the app and the
    # AUv3 extension each carry a copy, since the extension is its own
    # executable reaching the same APIs. iOS bundles are flat, so "Resources"
    # is the bundle root.
    set(_t3k_privacy "${CMAKE_CURRENT_SOURCE_DIR}/PrivacyInfo.xcprivacy")
    foreach(_t3k_bundle ${PROJECT_NAME}_Standalone ${PROJECT_NAME}_AUv3)
        if (TARGET ${_t3k_bundle})
            target_sources(${_t3k_bundle} PRIVATE "${_t3k_privacy}")
        endif()
    endforeach()
    set_source_files_properties("${_t3k_privacy}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)

    # The shared data root (AppData.cpp) asks the OS for this group's
    # container; an empty group means each process keeps its own.
    target_compile_definitions(${PROJECT_NAME} PRIVATE T3K_IOS_APP_GROUP="${T3K_IOS_APP_GROUP}")

    # The 1024 App Store icon must carry no alpha channel: with one, App Store
    # Connect returns ITMS-90717 and the icon never appears in TestFlight.
    # juceaide writes every icon RGBA no matter what the source is (its own
    # opaque pass reallocates through the native image type, which is 32-bit
    # ARGB on macOS), so the channel is dropped here, after juce_add_plugin
    # generated the icon set and before actool compiles it into Assets.car.
    # The pixels are already opaque; only the channel goes.
    #
    # The rewrite uses ImageIO through a Swift script rather than a tool from
    # the package manager: every machine that can build this target has Swift
    # and ImageIO, and the GitHub macOS runner does not ship ImageMagick.
    #
    # JUCE writes the icon set under the shared-code target's generated sources
    # but in a folder named for the format target that owns the bundle.
    get_target_property(_t3k_gen ${PROJECT_NAME} JUCE_GENERATED_SOURCES_DIRECTORY)
    set(_t3k_iconset "${_t3k_gen}/${PROJECT_NAME}_Standalone/Images.xcassets/AppIcon.appiconset")
    file(GLOB _t3k_icons "${_t3k_iconset}/*.png")
    if (NOT _t3k_icons)
        message(WARNING "iOS: no icon set at ${_t3k_iconset}. JUCE has moved it, so the icons "
                        "keep their alpha channel and an App Store Connect upload is rejected "
                        "with ITMS-90717.")
    else()
        execute_process(
            COMMAND xcrun swift "${CMAKE_CURRENT_SOURCE_DIR}/../script/flatten-icon-alpha.swift"
                    ${_t3k_icons}
            RESULT_VARIABLE _t3k_rc
            ERROR_VARIABLE _t3k_err)
        if (_t3k_rc EQUAL 0)
            message(STATUS "iOS: app icons flattened to opaque")
        else()
            message(WARNING "iOS: could not flatten the app icons (${_t3k_err}). They keep their "
                            "alpha channel, and an App Store Connect upload is rejected with "
                            "ITMS-90717.")
        endif()
    endif()

    # juceaide never enlarges the source (RectanglePlacement::onlyReduceInSize),
    # so anything under 1024 leaves the App Store icon sitting at its own size
    # in the middle of a blank 1024 field. Width lives at byte 16 of a PNG.
    file(READ "${_app_icon}" _t3k_png_head HEX LIMIT 20)
    string(SUBSTRING "${_t3k_png_head}" 32 8 _t3k_png_width)
    math(EXPR _t3k_png_width "0x${_t3k_png_width}")
    if (_t3k_png_width LESS 1024)
        message(WARNING "iOS: ${_app_icon} is ${_t3k_png_width}px wide. The App Store icon is "
                        "1024x1024 and is not upscaled, so it will show the artwork at "
                        "${_t3k_png_width}px on a blank field. Export the icon at 1024.")
    endif()
endif()

target_sources(${PROJECT_NAME}
    PRIVATE
        include/AppData.h
        src/AppData.cpp
        include/BlockEq.h
        src/BlockEq.cpp
        include/BlockSpectrum.h
        src/BlockSpectrum.cpp
        include/ChainBlock.h
        include/ContentHash.h
        src/ContentHash.cpp
        include/ChainHistory.h
        include/ImageDeck.h
        include/Spread.h
        src/Spread.cpp
        include/StereoOffset.h
        src/StereoOffset.cpp
        include/AutoOffset.h
        src/AutoOffset.cpp
        include/LegacyParamIds.h
        src/LegacyParamIds.cpp
        include/PresetFile.h
        src/PresetFile.cpp
        include/PresetManager.h
        src/PresetBackup.cpp
        src/PresetManager.cpp
        include/Processor.h
        src/Processor.cpp
        include/MidiMapper.h
        src/MidiMapper.cpp
        src/ProcessorChain.cpp
        src/ProcessorHistory.cpp
        src/ProcessorPresets.cpp
        src/ProcessorState.cpp
        src/ProcessorModelLoader.cpp
        include/ChainDomain.h
        include/NamEngine.h
        src/NamEngine.cpp
        include/TunerDetector.h
        src/TunerDetector.cpp
        include/PitchShift.h
        src/PitchShift.cpp
)

# Include GUI for Desktop builds
if (NOT HEADLESS)
    target_sources(${PROJECT_NAME}
        PRIVATE
            include/StandaloneAudioSettings.h
            src/StandaloneAudioSettings.cpp
            include/WindowKeyEvents.h
    )
    # The editor (plugin/ui, see plugin/docs/native-ui.md): the shared UI
    # sources plus the processor-backed pieces only the plugin has.
    include("${CMAKE_CURRENT_SOURCE_DIR}/ui/NativeUi.cmake")
    t3k_add_native_ui(${PROJECT_NAME})
    target_sources(${PROJECT_NAME}
        PRIVATE
            ui/backend/ProcessorBackend.h
            ui/backend/ProcessorBackend.cpp
            ui/NativeEditor.h
            ui/NativeEditor.cpp
    )
    if (T3K_BUILD_UI_TESTBED AND NOT T3K_IOS)
        add_subdirectory(ui/testbed)
    endif()
    # OS microphone-permission shim: AVFoundation (ObjC++) on macOS, a
    # best-effort stub elsewhere (see AudioPermissions.h).
    target_sources(${PROJECT_NAME} PRIVATE include/AudioPermissions.h)
    # iOS audio-route shim; header-only no-op on Windows and Linux.
    target_sources(${PROJECT_NAME} PRIVATE include/IosAudioRoute.h)
    if (APPLE)
        # Space passthrough to the host DAW (see WindowKeyEvents.mm).
        target_sources(${PROJECT_NAME} PRIVATE src/WindowKeyEvents.mm)
        target_sources(${PROJECT_NAME} PRIVATE src/AudioPermissions.mm)
        # AVAudioSession route query + the Bluetooth HFP opt-out (see
        # IosAudioRoute.h).
        target_sources(${PROJECT_NAME} PRIVATE src/IosAudioRoute.mm)
    elseif (T3K_ANDROID)
        # WindowKeyEvents.cpp itself no-ops on JUCE_ANDROID (see the file):
        # no desktop DAW window to hand a transport keypress back to on a
        # touch-only standalone app, same reasoning as the iOS stub in
        # WindowKeyEvents.mm. Compiled here (unlike the X11/Win32 branches
        # below) since neither needs anything from the NDK sysroot.
        target_sources(${PROJECT_NAME} PRIVATE src/WindowKeyEvents.cpp)
        target_sources(${PROJECT_NAME} PRIVATE src/AudioPermissions.cpp)
        # USB Direct (plan M3): raw usbfs transport + juce::AudioIODevice.
        target_sources(${PROJECT_NAME} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/usb/android/UsbfsTransport.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/UsbDirectAudioDevice.cpp)
        target_include_directories(${PROJECT_NAME} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR})
        target_link_libraries(${PROJECT_NAME} PRIVATE t3k_usb_audio)
    else()
        # Space passthrough to the host DAW (see WindowKeyEvents.cpp).
        target_sources(${PROJECT_NAME} PRIVATE src/WindowKeyEvents.cpp)
        if (UNIX)
            # JUCE dlopens libX11 instead of linking it; the direct Xlib
            # calls in WindowKeyEvents.cpp need the real link. UNIX is also
            # TRUE when cross-compiling for Android (Linux-kernel-based), but
            # that case is handled by the T3K_ANDROID branch above, so this
            # only ever runs for desktop Linux/BSD.
            find_package(X11 REQUIRED)
            target_link_libraries(${PROJECT_NAME} PRIVATE X11::X11)
        endif()
        target_sources(${PROJECT_NAME} PRIVATE src/AudioPermissions.cpp)
    endif()
endif()

# iOS standalone state autosave. Apple-only because it is ObjC++; it compiles
# to an empty stub on macOS and in headless builds, and Processor.cpp calls it
# unconditionally, so it sits outside the GUI block above.
if (APPLE)
    target_sources(${PROJECT_NAME}
        PRIVATE
            include/StandaloneStateAutosave.h
            src/StandaloneStateAutosave.mm
    )
else()
    target_sources(${PROJECT_NAME}
        PRIVATE
            include/StandaloneStateAutosave.h
            src/StandaloneStateAutosave.cpp
    )
endif()

# Factory presets. Desktop installers lay these down outside the app: a shared
# location on macOS and Windows (script/create-pkg.sh, the Inno Setup script),
# the per-user Factory folder on Linux (script/installer/linux/install.sh).
# iOS has no installer, so the app bundle carries them itself and
# PresetManager::defaultSystemFactoryDir points at them there. One copy: the
# AUv3 lives inside the app bundle and reads the app's set rather than
# carrying the same files again.
if (T3K_IOS AND TARGET ${PROJECT_NAME}_Standalone)
    file(GLOB _t3k_factory_presets "${CMAKE_CURRENT_SOURCE_DIR}/../resources/factory-presets/*.t3kpreset")
    if (_t3k_factory_presets)
        target_sources(${PROJECT_NAME}_Standalone PRIVATE ${_t3k_factory_presets})
        set_source_files_properties(${_t3k_factory_presets} PROPERTIES
            MACOSX_PACKAGE_LOCATION "Resources/FactoryPresets"
            HEADER_FILE_ONLY TRUE)
    endif()
endif()

target_include_directories(${PROJECT_NAME}
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/NeuralAmpModelerCore
        ${CMAKE_CURRENT_SOURCE_DIR}/NeuralAmpModelerCore/Dependencies/eigen
        ${CMAKE_CURRENT_SOURCE_DIR}/NeuralAmpModelerCore/Dependencies/nlohmann
        ${CMAKE_CURRENT_SOURCE_DIR}/AudioDSPTools
        ${CMAKE_CURRENT_SOURCE_DIR}/AudioDSPTools/dsp/ResamplingContainer/Dependencies
)

# The define also gates the is_a2_shape declaration, which the plugin uses to
# restrict drop-loaded local NAM files to A2 (see ProcessorModelLoader.cpp).
# Defined here too because NAM is linked as a whole-archive flag on
# macOS/Linux, which doesn't propagate the NAM target's definitions.
target_compile_definitions(${PROJECT_NAME} PRIVATE NAM_ENABLE_A2_FAST)

# JUCE modules used
target_link_libraries(${PROJECT_NAME}
    PRIVATE
        juce::juce_core
        juce::juce_dsp
        juce::juce_events
        juce::juce_audio_utils
        juce::juce_audio_devices
        juce::juce_audio_processors
        juce::juce_gui_basics
        juce::juce_gui_extra
        # NAM: force_load/whole-archive so the static ConfigParserHelper
        # registrations are not stripped by the linker
        # PLATFORM_ID is "iOS" (not "Darwin") when cross-compiling for iOS, so
        # both have to be listed or the iOS link drops every model architecture
        # and NAM loads fail with "No config parser registered for ...".
        $<$<PLATFORM_ID:Darwin,iOS>:-Wl,-force_load,$<TARGET_FILE:NAM>>
        # Linux and Android (NDK Clang/LLD): flags and library must be
        # separate link items. A single "-Wl,--whole-archive,NAM,-Wl,..."
        # item gets comma-split by the GCC/Clang driver, passing a literal
        # "-Wl" to ld ("unrecognized option '-Wl'").
        $<$<PLATFORM_ID:Linux,Android>:-Wl,--whole-archive>
        $<$<PLATFORM_ID:Linux,Android>:NAM>
        $<$<PLATFORM_ID:Linux,Android>:-Wl,--no-whole-archive>
        # Windows (MSVC): /WHOLEARCHIVE is the equivalent; without it the
        # linker drops the objects holding the self-registering config parsers
        # ("No config parser registered for architecture ..." at NAM load).
        # Leading '-' so CMake treats the item as a flag (a leading '/' parses
        # as a path); MSVC's linker accepts either prefix.
        $<$<PLATFORM_ID:Windows>:NAM>
        $<$<PLATFORM_ID:Windows>:-WHOLEARCHIVE:$<TARGET_FILE:NAM>>
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags
)

# Ensure NAM is built before plugin (force_load path requires lib to exist)
add_dependencies(${PROJECT_NAME} NAM)
# and relinked after it: an archive named in a flag isn't a link dependency,
# so a change to NAM alone would leave the old binaries in place.
set_property(TARGET ${PROJECT_NAME} APPEND PROPERTY LINK_DEPENDS $<TARGET_FILE:NAM>)

# No browser engine anywhere in the plugin: the UI is drawn by JUCE, so
# juce_gui_extra's WebBrowserComponent (and its WebKitGTK / WebView2 runtime
# dependencies) stays out of the build. Likewise the vendored libwebp
# (JUCE 9.0.3+): nothing here reads or writes WebP.
target_compile_definitions(${PROJECT_NAME}
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_WEBP=0
        JUCE_VST3_CAN_REPLACE_VST2=0
)

# Avoid slow iOS sample-rate scans during launch. The matching root CMake
# patch synchronizes the actual rate before JUCE discovers buffer sizes.
if (T3K_IOS)
    target_compile_definitions(${PROJECT_NAME}
        PUBLIC JUCE_IOS_AUDIO_EXPLICIT_SAMPLERATES=44100,48000,88200,96000,176400,192000
    )
endif()

# Native networking (juce::URL / WebInputStream), used for model downloads
# (ProcessorModelLoader). macOS/Windows use the OS HTTP stacks and ignore
# JUCE_USE_CURL entirely. On Linux, curl is the ONLY backend with TLS: with
# JUCE_USE_CURL=0 JUCE falls back to a raw-socket implementation that rejects
# https:// URLs outright (juce_Network_linux.cpp decomposeURL), so every
# model_url fetch fails. Load curl lazily so there is no link-time libcurl
# dependency: JUCE dlopens the versioned SONAMEs (libcurl.so.4,
# libcurl-gnutls.so.4, ...) at runtime, which exist on end-user systems
# without any -dev package. Build hosts need the curl headers
# (libcurl4-openssl-dev; CI installs it).
# UNIX is also TRUE for Android (Linux-kernel-based), but the NDK sysroot has
# no libcurl at all, and JUCE's Android WebInputStream backend (java.net
# HttpURLConnection via JNI) already handles https:// without it - so Android
# takes the JUCE_USE_CURL=0 path below despite matching "UNIX AND NOT APPLE".
if (UNIX AND NOT APPLE AND NOT T3K_ANDROID)
    target_compile_definitions(${PROJECT_NAME}
        PUBLIC
            JUCE_USE_CURL=1
            JUCE_LOAD_CURL_SYMBOLS_LAZILY=1
    )
else()
    target_compile_definitions(${PROJECT_NAME} PUBLIC JUCE_USE_CURL=0)
endif()

# Linux: compile JUCE's JACK backend into the standalone's device-type list
# (the settings UI grows an "Audio Driver" picker automatically when more
# than one backend exists). JUCE's ALSA backend opens the selected card
# directly and exclusively: picking a USB interface's raw device steals the
# whole card from PipeWire/PulseAudio, killing its other channels for every
# other app until the audio server recovers (issue #125: a Scarlett Solo's
# mic dying system-wide while the app holds the guitar channel). The JACK
# backend connects as a client instead, so on any PipeWire system
# (pipewire-jack) or real JACK server the interface stays shared. libjack is
# dlopened at runtime (libjack.so.0, JackNoStartServer) like curl above,
# so this adds no runtime dependency: without a JACK server the
# driver just lists no devices. Build hosts need the JACK headers
# (libjack-jackd2-dev; CI installs it). The JACK client name defaults to
# JucePlugin_Name ("TONE3000"). Gated on NOT HEADLESS so embedded
# toolchains don't grow a header dependency.
if (UNIX AND NOT APPLE AND NOT HEADLESS AND NOT T3K_ANDROID)
    target_compile_definitions(${PROJECT_NAME} PUBLIC JUCE_JACK=1)
endif()

# Linux: stay on the classic core-X11 input path. JUCE 9 rewrote Linux input
# around XInput2 (per-window XI2 registration, core ButtonPress/Motion events
# discarded when XI2 >= 2.2 is present, which is every modern system). A missed
# or racing XI2 registration leaves a window rendering but mouse-dead, seen
# intermittently in the JUCE 9 standalone on Linux (resolved by relaunch). The
# only feature XInput2 buys is multitouch, which this plugin doesn't use, so
# disable the whole path and keep the battle-tested JUCE 8 behavior.
if (UNIX AND NOT APPLE AND NOT T3K_ANDROID)
    target_compile_definitions(${PROJECT_NAME} PUBLIC JUCE_USE_XINPUT=0)
endif()
# Use native macOS title bar for standalone app. On iOS there is no title bar
# and no resizable window: kiosk mode is exactly what a full-screen iPad app
# wants, so leave JUCE's default (on) alone there.
if (APPLE AND NOT HEADLESS AND NOT T3K_IOS)
    target_compile_definitions(${PROJECT_NAME}
        PUBLIC JUCE_STANDALONE_FILTER_WINDOW_USE_KIOSK_MODE=0
    )
endif()

if (APPLE AND NOT HEADLESS)
    # AVFoundation: query/request the OS microphone permission
    # (AudioPermissions.mm; AVCaptureDevice on macOS, AVAudioSession on iOS).
    find_library(AVFOUNDATION_FRAMEWORK AVFoundation)
    target_link_libraries(${PROJECT_NAME} PRIVATE ${AVFOUNDATION_FRAMEWORK})
endif()

if (WIN32)
    # Prevent windows.h min/max macros from breaking std::min/std::max in AudioDSPTools and plugin code
    target_compile_definitions(${PROJECT_NAME} PUBLIC NOMINMAX)
    if (NOT HEADLESS)
        # ASIO driver support in the standalone's audio settings. JUCE keeps
        # ASIO off by default because it needs Steinberg's ASIO SDK headers,
        # which are a separate (non-redistributable) download:
        # https://www.steinberg.net/asiosdk. Extract it and pass
        # -DASIO_SDK_PATH=<dir> (CI does this automatically). Without the SDK
        # the build still works, just without an ASIO option in the device list.
        set(ASIO_SDK_PATH "" CACHE PATH "Path to the Steinberg ASIO SDK (enables JUCE_ASIO)")
        if (ASIO_SDK_PATH AND EXISTS "${ASIO_SDK_PATH}/common/iasiodrv.h")
            target_compile_definitions(${PROJECT_NAME} PUBLIC JUCE_ASIO=1)
            target_include_directories(${PROJECT_NAME} PUBLIC "${ASIO_SDK_PATH}/common")
            message(STATUS "ASIO enabled (SDK: ${ASIO_SDK_PATH})")
        else()
            message(STATUS "ASIO disabled; set ASIO_SDK_PATH to the Steinberg ASIO SDK to enable it")
        endif()
    endif()
endif()

# CLAP format: JUCE has no native support, so the plugin is wrapped with
# clap-juce-extensions (MIT, the standard route used by Surge, Chow, etc.).
# It reuses the shared-code target built by juce_add_plugin unchanged and
# emits a TONE3000_CLAP target whose .clap lands in the artefacts dir next
# to VST3/LV2. Like the LV2 URI, the CLAP_ID is the plugin's permanent
# identity in hosts. Never change it once released.
if (NOT HEADLESS AND BUILD_CLAP)
    # Pinned to a commit: the repo's tags track the CLAP protocol version
    # (0.26.0 = 2022, pre-JUCE 8) and there are no wrapper releases; JUCE 9
    # compatibility (including the embedded editor scale fix, #183) only
    # exists on main.
    CPMAddPackage(
        NAME clap-juce-extensions
        GITHUB_REPOSITORY free-audio/clap-juce-extensions
        GIT_TAG c1a5ad025f95d01e03267857fa8276ebeed16500
        SOURCE_DIR ${LIB_DIR}/clap-juce-extensions
        EXCLUDE_FROM_ALL YES
    )
    clap_juce_extensions_plugin(TARGET ${PROJECT_NAME}
        CLAP_ID "com.tone3000.plugin"
        CLAP_FEATURES audio-effect distortion)
endif()

# Visual Studio Only. This covers generated sources too, and those are only
# under the repo when the build dir is.
cmake_path(SET _repo NORMALIZE "${CMAKE_CURRENT_SOURCE_DIR}/..")
cmake_path(IS_PREFIX _repo "${CMAKE_BINARY_DIR}" _build_in_repo)
if(_build_in_repo)
    source_group(TREE ${_repo})
endif()

# Gradle's debug variant compiles native code at -O0. For the DSP that is not
# a cosmetic difference: a 48-frame USB Direct callback has a 1 ms deadline,
# and an unoptimized NAM model (plus a second model and an IR) misses it often
# enough to overrun the capture ring. Keep debug symbols and asserts, optimize
# the audio path. Same rationale and idiom as android/probe/src/main/cpp.
#
# JUCE's juce_recommended_config_flags adds "$<Debug:-g -O0>" as an *interface*
# option, so a plain target-level -O3 lands before it and loses. Linking our
# own interface target last makes -O3 the final optimizer flag.
if (T3K_ANDROID AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_library(t3k_debug_o3 INTERFACE)
    target_compile_options(t3k_debug_o3 INTERFACE -O3)
    target_link_libraries(${PROJECT_NAME} PRIVATE t3k_debug_o3)
    if (TARGET NAM)
        target_compile_options(NAM PRIVATE -O3)
        target_link_libraries(NAM PRIVATE t3k_debug_o3)
    endif()
endif()
