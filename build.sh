#!/bin/bash
# ./build.sh          -> app/build/outputs/apk/debug/app-debug.apk for phones (arm64)
# ./build.sh x86_64   -> the same for the emulator
cd "$(dirname "$0")" || exit 1; export JAVA_HOME=${JAVA_HOME:-/usr/lib/jvm/java-17-openjdk} ANDROID_HOME=${ANDROID_HOME:-$HOME/Android/Sdk}
G=$(command -v gradle || ls -d ~/.gradle/wrapper/dists/gradle-8.13-bin/*/gradle-8.13/bin/gradle | head -1); a=${1:-arm64-v8a}
# nice and 12 workers: the computer should stay usable meanwhile.
nice "$G" --no-daemon -q assembleDebug -Pabi="$a" --max-workers=12 && cp app/build/outputs/apk/debug/app-debug.apk "avatardroid-$a.apk" && ls -la "avatardroid-$a.apk"
