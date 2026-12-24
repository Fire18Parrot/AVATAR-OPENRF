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
        minSdk = 29
        targetSdk = 35
        versionName = "0.4.0"
        versionCode = 400
        ndk { abiFilters += listOf((findProperty("abi") as String?) ?: "arm64-v8a") }   // -Pabi=x86_64 for the emulator
        externalNativeBuild { cmake { arguments += listOf("-DANDROID_STL=c++_static", "-DCMAKE_BUILD_TYPE=Release", "-DDEVOURER_LOG_MAX_LEVEL=INFO"); targets += "avatardroid" } }
    }
    externalNativeBuild { cmake { path = file("../native/CMakeLists.txt"); version = "3.31.6" } }
    buildTypes { release { isMinifyEnabled = false; signingConfig = signingConfigs.getByName("debug") } }
    compileOptions { sourceCompatibility = JavaVersion.VERSION_17; targetCompatibility = JavaVersion.VERSION_17 }
    kotlinOptions { jvmTarget = "17" }
    androidResources { noCompress += "bin" }
}
dependencies {   // unit tests only, nothing of this goes into the app
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.json:json:20240303")
}
