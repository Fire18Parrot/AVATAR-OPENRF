plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}
android {
    namespace = "com.avatardroid.app"
    compileSdk = 35
    buildToolsVersion = "35.0.1"
    ndkVersion = "28.2.13676358"
    defaultConfig {
        applicationId = "com.avatardroid.app"
        // 29 = Android 10: the recorder uses the gallery's way of writing files that came with it.
        minSdk = 29
        targetSdk = 35
        versionName = "0.6.1"
        // Version 0.6.1 as a number that rises with each release.
        versionCode = 601
        ndk { abiFilters += listOf((findProperty("abi") as String?) ?: "arm64-v8a") }   // -Pabi=x86_64 for the emulator
        externalNativeBuild { cmake { arguments += listOf("-DANDROID_STL=c++_static", "-DCMAKE_BUILD_TYPE=Release", "-DDEVOURER_LOG_MAX_LEVEL=INFO"); targets += "avatardroid" } }
    }
    externalNativeBuild { cmake { path = file("../native/CMakeLists.txt"); version = "3.31.6" } }
    // [G] signed with the debug key as well: a phone takes an update only with the same key, and all releases so far had this one.
    buildTypes { release { isMinifyEnabled = false; signingConfig = signingConfigs.getByName("debug") } }
    compileOptions { sourceCompatibility = JavaVersion.VERSION_17; targetCompatibility = JavaVersion.VERSION_17 }
    kotlinOptions { jvmTarget = "17" }
    // The tables and beacons are read as files, and would only be unpacked again.
    androidResources { noCompress += "bin" }
}
dependencies {   // unit tests only, nothing of this goes into the app
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.json:json:20240303")
}
