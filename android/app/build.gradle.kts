plugins {
    id("com.android.application")
}

// Package name and application id. Kept equal to the iOS bundle id
// (T3K_IOS_BUNDLE_ID in plugin/CMakeLists.txt).
val t3kApplicationId = "com.TONE3000.TONE3000"

// JUCE lives in the gitignored libs/ that the native configure fills.
val juceModules = "../../libs/juce/modules"

// The app's version is the repo's: VERSION's numeric part is the version
// name, and the build number comes from CI (versionCode must grow with
// every upload).
val t3kVersionName = rootProject.file("../VERSION").readText().trim().substringBefore('-')
val t3kVersionCode = (findProperty("t3kVersionCode") as String?)?.toInt() ?: 1

// The Play upload key, when the environment names one (CI does, from its
// secrets). Without it a release build comes out unsigned.
val t3kUploadKeystore: String? = System.getenv("ANDROID_UPLOAD_KEYSTORE")?.takeIf { it.isNotEmpty() }

android {
    namespace = t3kApplicationId
    compileSdk = 36
    // NDK 29 and later declare AAudio symbols that collide with the Oboe
    // copy JUCE bundles.
    ndkVersion = "27.1.12297006"

    defaultConfig {
        applicationId = t3kApplicationId
        minSdk = 28
        targetSdk = 36
        versionCode = t3kVersionCode
        versionName = t3kVersionName

        ndk {
            abiFilters += listOf("arm64-v8a")
        }

        externalNativeBuild {
            cmake {
                // The Standalone is the whole product on Android.
                targets += listOf("TONE3000_Standalone")
                // 16 KB page-aligned libraries, which newer devices and Play
                // require (NDK 28 and later do this by default).
                arguments += listOf("-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON")
                // JUCE calls the font API of Android 10 behind runtime
                // checks. This links it weakly, so the library still loads
                // on Android 9, and makes an unchecked call a build error.
                arguments += listOf("-DANDROID_WEAK_API_DEFS=ON")
            }
        }
    }

    signingConfigs {
        if (t3kUploadKeystore != null) {
            create("upload") {
                storeFile = file(t3kUploadKeystore)
                storePassword = System.getenv("ANDROID_UPLOAD_KEYSTORE_PASSWORD")
                keyAlias = System.getenv("ANDROID_UPLOAD_KEY_ALIAS")
                keyPassword = System.getenv("ANDROID_UPLOAD_KEY_PASSWORD")
            }
        }
    }

    buildTypes {
        release {
            signingConfig = signingConfigs.findByName("upload")
            // Function names for the native code, so Play can read its crash
            // reports.
            ndk {
                debugSymbolLevel = "SYMBOL_TABLE"
            }
        }
        debug {
            // The DSP has realtime deadlines: a debug build optimizes it like
            // a release, and keeps symbols and asserts for the debugger.
            externalNativeBuild {
                cmake {
                    arguments += listOf("-DCMAKE_BUILD_TYPE=RelWithDebInfo")
                }
            }
        }
    }

    // The repo's own root CMakeLists.txt, not an Android copy of it.
    externalNativeBuild {
        cmake {
            path = file("../../CMakeLists.txt")
            version = "4.1.2"
        }
    }

    sourceSets["main"].apply {
        // JUCE's Java glue, from the modules the app compiles.
        java.srcDirs(
            "$juceModules/juce_core/native/java/app",
            "$juceModules/juce_core/native/javacore/app",
            "$juceModules/juce_core/native/javacore/init",
            "$juceModules/juce_gui_basics/native/java/app",
            "$juceModules/juce_gui_basics/native/javaopt/app",
            "$juceModules/juce_audio_devices/native/java/app",
        )
        // Factory presets ride as assets; PresetManager copies them out on
        // first use.
        assets.srcDirs("../../resources/factory-presets")
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

// The configure step patches JUCE's Java sources (cmake/patches), so they are
// compiled after it.
tasks.withType<JavaCompile>().configureEach {
    mustRunAfter(tasks.matching { it.name.startsWith("configureCMake") })
}
