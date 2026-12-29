#!/bin/bash
# Builds the Android game program as one APK per game - Cruis'n USA and Cruis'n World - for 32-bit ARM (armeabi-v7a,
# the Arcade1Up cabinet's Cortex-A53s), with the Android SDK's command-line tools (no Gradle). One game an APK: the
# cabinet has little room (installing needs about twice an APK's size), and Grid Start shows each as a tile of its own.
#
#   pc/ports/android/build.sh [ROM folder] [usa|world|offroad|exotica ...]
#
# ROM folder: the one with crusnusa.zip and crusnwld.zip (MAME's sets); roms/ in the repository's main folder by default.
# Needs: the Android SDK (ANDROID_HOME, or ~/Library/Android/sdk) with an NDK, build-tools and a platform; a JDK
# (17 or newer); CMake and Ninja; a C++ compiler for this machine (the recompiler runs here: it reads the ROMs and
# writes the games' programs as C++, which the NDK compiles for the cabinet).
#
# Writes pc/build-android/CruisnUSA.apk (package com.kaddington.midvrecomp.usa) and CruisnWorld.apk
# (com.kaddington.midvrecomp.world), signed with a key of their own (ports/android/debug.keystore, made the first time,
# not committed), and each game's recompiled program, pc/build-android/libmidv_<game>.so: it goes on the memory card
# beside the ROM set, so that the app takes 2 MB of the cabinet's own storage, not 30-50 (src/platform/card_module_android.h).
# With CODE_IN_APK=1 the APK holds the program instead, for a device without a card. The two belong together: push the
# program again whenever the APK is made again. Both are the player's own copies, not ones to hand out.
#   adb push crusnusa.zip pc/build-android/libmidv_usa.so /storage/<card>/Android/data/com.kaddington.midvrecomp.usa/files/
#   adb install -r pc/build-android/CruisnUSA.apk
#   adb shell am start -n com.kaddington.midvrecomp.usa/com.kaddington.midvrecomp.MidvActivity
set -euo pipefail

pc=$(cd "$(dirname "$0")/../.." && pwd)
port=$pc/ports/android
roms=${1:-$pc/../roms}
shift || true
games=${*:-usa world offroad exotica}
sdk=${ANDROID_HOME:-$HOME/Library/Android/sdk}
ndk=${ANDROID_NDK:-$(ls -d "$sdk"/ndk/* | sort -V | tail -1)}
build_tools=$(ls -d "$sdk"/build-tools/* | sort -V | tail -1)
platform=$(ls -d "$sdk"/platforms/android-* | sort -V | tail -1)/android.jar
tc=$(ls -d "$ndk"/toolchains/llvm/prebuilt/* | head -1)/bin
java_home=${JAVA_HOME:-$(/usr/libexec/java_home 2>/dev/null || dirname "$(dirname "$(command -v javac)")")}
host=$pc/build-host
out=$pc/build-android
cflags="-mcpu=cortex-a53"
for z in crusnusa crusnwld offroadc crusnexo; do [ -f "$roms/$z.zip" ] || echo "(no $roms/$z.zip: its game's APK cannot be made)"; done

# 1. the recompiler, for this machine
cmake -S "$pc" -B "$host" -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$host" --target cruisn_headless exotica_headless cruisn_mkmodule

# 2. the game's library, for the cabinet
cmake -S "$pc" -B "$out" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
	-DANDROID_ABI=armeabi-v7a -DANDROID_PLATFORM=android-26 -DANDROID_ARM_MODE=thumb -DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_CXX_FLAGS="$cflags" -DCMAKE_C_FLAGS="$cflags" >/dev/null
cmake --build "$out" --target midv_android
# 4. the activity's Java
rm -rf "$out/classes" "$out/dex"
mkdir -p "$out/classes" "$out/dex"
"$java_home/bin/javac" --release 8 -nowarn -classpath "$platform" -d "$out/classes" $(find "$port/src" -name '*.java') 2>&1 | grep -v 'warning: \[options\]' || true
"$build_tools/d8" --release --min-api 26 --lib "$platform" --output "$out/dex" $(find "$out/classes" -name '*.class')

keystore=$port/debug.keystore
if [ ! -f "$keystore" ]; then
	"$java_home/bin/keytool" -genkeypair -keystore "$keystore" -storepass android -keypass android \
		-alias midvrecomp -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=MidV Recomp" >/dev/null
fi

for game in $games; do
	generator=cruisn_headless
	case $game in
		usa) ver=4.5; zip=crusnusa; label="Cruis'n USA"; apk=CruisnUSA ;;
		world) ver=world-2.5; zip=crusnwld; label="Cruis'n World"; apk=CruisnWorld ;;
		offroad) ver=offroad-1.63; zip=offroadc; label="Off Road Challenge"; apk=OffRoadChallenge ;;
		exotica) ver=exotica-2.4; zip=crusnexo; label="Cruis'n Exotica"; apk=CruisnExotica; generator=exotica_headless ;;
		*) echo "unknown game $game"; exit 1 ;;
	esac
	stage=$out/apk-$game
	lib=$stage/lib/armeabi-v7a
	rm -rf "$stage"
	mkdir -p "$lib" "$stage/assets/roms"
	"$tc/llvm-strip" -o "$lib/libmidv.so" "$out/libmidv.so"
	# 3. the game's recompiled program (made again when the cores or the generated code change: about a minute)
	module=$out/modules/libmidv_$game.so
	# (the profile of a race on the cabinet, when profile.sh has made one: the hot code laid out together - Off Road
	#  Challenge's main CPU 24 -> 12 ms a frame on the Cortex-A53; without it the module is made as it is)
	pgo_flags=""
	if [ -f "$out/pgo/$ver.profdata" ]; then
		pgo_flags="-ffunction-sections -fprofile-use=$out/pgo/$ver.profdata -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date"
		echo "$game: laid out with the profile $out/pgo/$ver.profdata"
	else
		echo "$game: no profile (ports/android/profile.sh makes one on the cabinet; Off Road Challenge needs it for full speed)"
	fi
	# (Exotica: the usual floating point in few instructions, c3x_fastfp.h; the V-Unit games' profiles were made without)
	fast=; [ "$game" = exotica ] && fast=-DC3X_FAST_FP
	"$host/bin/cruisn_mkmodule" --generator "$host/bin/$generator" --compiler "$tc/armv7a-linux-androideabi26-clang++" \
		--target-flags "$cflags -mthumb -Os -static-libstdc++ -Qunused-arguments -Wl,--build-id=sha1 $fast $pgo_flags" --src "$pc/src" --rom "$(cd "$roms" && pwd)/$zip.zip" --ver "$ver" \
		--out "$module" --work "$out/modules/work-$game"
	"$tc/llvm-strip" -o "$out/libmidv_$game.so" "$module"
	[ -n "${CODE_IN_APK:-}" ] && cp "$out/libmidv_$game.so" "$lib/"
	# (the ROM set in the APK only when asked for: the cabinet has little room - otherwise the app reads it from its own
	#  folder on the memory card, /storage/<card>/Android/data/<package>/files/<zip>.zip)
	[ -n "${INCLUDE_ROMS:-}" ] && cp "$roms/$zip.zip" "$stage/assets/roms/"
	echo "$game" > "$stage/assets/game.txt"
	# (Cruis'n Exotica wants its controls calibrated before anything else: a new board's save, made here once)
	if [ "$game" = exotica ]; then
		if [ ! -f "$out/nv-exotica/m48t35" ]; then
			mkdir -p "$out/nv-exotica"
			"$host/bin/exotica_headless" "$roms/$zip.zip" --dips fbff --inputs "$port/exotica_calibration.txt" --frames 2400 --every 0 --save-nvram "$out/nv-exotica" >/dev/null
		fi
		mkdir -p "$stage/assets/nv"
		cp "$out"/nv-exotica/* "$stage/assets/nv/"
	fi
	# 5. the APK: its own package and name; the libraries stored (mapped from the APK as they are) and aligned to pages,
	#    the ROM set as an asset
	sed -e "s/package=\"com.kaddington.midvrecomp\"/package=\"com.kaddington.midvrecomp.$game\"/" -e "s/android:label=\"MidV Recomp\"/android:label=\"$label\"/" \
		-e "s/android:name=\".MidvActivity\"/android:name=\"com.kaddington.midvrecomp.MidvActivity\"/" "$port/AndroidManifest.xml" > "$stage/AndroidManifest.xml"
	# (DEBUGGABLE=1: simpleperf may attach to it - the profiles of the cabinet)
	[ -n "${DEBUGGABLE:-}" ] && sed -i '' -e 's/android:isGame="true"/android:isGame="true" android:debuggable="true"/' "$stage/AndroidManifest.xml"
	"$build_tools/aapt2" link -o "$stage/base.apk" -I "$platform" --manifest "$stage/AndroidManifest.xml" -A "$stage/assets"
	cp "$stage/base.apk" "$stage/unsigned.apk"
	(cd "$out/dex" && zip -q -j "$stage/unsigned.apk" classes.dex)
	(cd "$stage" && zip -q -0 -r "$stage/unsigned.apk" lib)
	"$build_tools/zipalign" -f -p 4 "$stage/unsigned.apk" "$stage/aligned.apk"
	"$build_tools/apksigner" sign --ks "$keystore" --ks-pass pass:android --key-pass pass:android --out "$out/$apk.apk" "$stage/aligned.apk"
	"$build_tools/apksigner" verify "$out/$apk.apk"
	ls -la "$out/$apk.apk" "$out/libmidv_$game.so"
done
