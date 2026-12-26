#!/bin/bash
# Builds California Speed (calspeed/) as an APK for the Arcade1Up cabinet: 32-bit ARM, the package
# com.kaddington.midvrecomp.calspeed. Needs what build.sh needs, and the game's own source files made from the player's
# copy (calspeed/tools/port.py). The disk image is not in it:
#   adb push calspeed.chd /storage/<card>/Android/data/com.kaddington.midvrecomp.calspeed/files/
#   DEBUGGABLE=1: simpleperf may attach
set -euo pipefail
pc=$(cd "$(dirname "$0")/../.." && pwd); port=$pc/ports/android; out=$pc/build-android-calspeed
sdk=${ANDROID_HOME:-$HOME/Library/Android/sdk}; ndk=${ANDROID_NDK:-$(ls -d "$sdk"/ndk/* | sort -V | tail -1)}
tools=$(ls -d "$sdk"/build-tools/* | sort -V | tail -1); platform=$(ls -d "$sdk"/platforms/android-* | sort -V | tail -1)/android.jar
tc=$(ls -d "$ndk"/toolchains/llvm/prebuilt/* | head -1)/bin; java_home=${JAVA_HOME:-$(/usr/libexec/java_home 2>/dev/null || dirname "$(dirname "$(command -v javac)")")}
[ -f "$pc/calspeed/src/game/game.h" ] || { echo "no calspeed/src/game/game.h: make the game's source first (calspeed/tools/port.py)"; exit 1; }
[ -f "$port/debug.keystore" ] || { echo "no debug.keystore: build.sh makes it"; exit 1; }
flags="-mcpu=cortex-a53 ${CFLAGS_EXTRA:-}"
cmake -S "$pc/calspeed" -B "$out" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" -DANDROID_ABI=armeabi-v7a \
	-DANDROID_PLATFORM=android-26 -DANDROID_ARM_MODE=${ARM_MODE:-thumb} -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="$flags" -DCMAKE_C_FLAGS="$flags" >/dev/null
cmake --build "$out" --target calspeed
stage=$out/apk; rm -rf "$stage" "$out/classes"; mkdir -p "$stage/lib/armeabi-v7a" "$out/classes"
"$java_home/bin/javac" --release 8 -nowarn -classpath "$platform" -d "$out/classes" $(find "$port/src" -name '*.java') 2>&1 | grep -v 'warning: \[options\]\|^[0-9] warning' || true
"$tools/d8" --release --min-api 26 --lib "$platform" --output "$stage" $(find "$out/classes" -name '*.class')
"$tc/llvm-strip" -o "$stage/lib/armeabi-v7a/libcalspeed.so" "$out/libcalspeed.so"
sed -e 's/package="com.kaddington.midvrecomp"/package="com.kaddington.midvrecomp.calspeed"/' -e 's/android:label="MidV Recomp"/android:label="California Speed"/' \
	-e 's/android:name=".MidvActivity"/android:name="com.kaddington.midvrecomp.MidvActivity"/' -e 's/android:value="midv"/android:value="calspeed"/' "$port/AndroidManifest.xml" > "$stage/AndroidManifest.xml"
[ -n "${DEBUGGABLE:-}" ] && sed -i '' -e 's/android:isGame="true"/android:isGame="true" android:debuggable="true"/' "$stage/AndroidManifest.xml"
"$tools/aapt2" link -o "$stage/unsigned.apk" -I "$platform" --manifest "$stage/AndroidManifest.xml"
(cd "$stage" && zip -q -j unsigned.apk classes.dex && zip -q -0 -r unsigned.apk lib)
"$tools/zipalign" -f -p 4 "$stage/unsigned.apk" "$stage/aligned.apk"
"$tools/apksigner" sign --ks "$port/debug.keystore" --ks-pass pass:android --key-pass pass:android --out "$out/CaliforniaSpeed.apk" "$stage/aligned.apk"
"$tools/apksigner" verify "$out/CaliforniaSpeed.apk"; ls -la "$out/CaliforniaSpeed.apk"
