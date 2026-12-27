#!/bin/bash
# Builds libt4u.so for phones into app/src/main/jniLibs, after get_radio.sh. ANDROID_HOME: the SDK with NDK 28.2.13676358 and CMake 3.31.6.
cd "$(dirname "$0")" || exit 1; S=${ANDROID_HOME:?}; A=${1:-arm64-v8a}; N=$S/ndk/28.2.13676358; C=$S/cmake/3.31.6/bin; B=${T4U_BUILD:-build/$A}; W=${T4U_WSDR:-$PWD/build/wifi-sdr}
"$C/cmake" -G Ninja -DCMAKE_MAKE_PROGRAM="$C/ninja" -S . -B "$B" -DCMAKE_TOOLCHAIN_FILE="$N/build/cmake/android.toolchain.cmake" -DANDROID_ABI="$A" -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release -DDEVOURER_LOG_MAX_LEVEL=INFO -DT4U_WSDR="$W" -DT4U_FW="${T4U_FW:-$W/fw}" > /dev/null && "$C/cmake" --build "$B" | grep -E "error|FAILED"
mkdir -p ../../app/src/main/jniLibs/"$A" && "$N/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" -o ../../app/src/main/jniLibs/"$A"/libt4u.so "$B/libt4u.so" && ls -la ../../app/src/main/jniLibs/"$A"
touch ../CMakeLists.txt   # the app looks for the library when it configures: make it look again
