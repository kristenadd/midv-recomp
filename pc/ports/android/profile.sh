#!/bin/bash
# The profile the Android build lays a game's recompiled program out with (build.sh uses pc/build-android/pgo/<version>.profdata
# when it is there): an instrumented module, run on the connected cabinet from /data/local/tmp - the headless machine,
# a race with autoplay - and its profile pulled back.
#
#   pc/ports/android/profile.sh [ROM folder] [usa|world|offroad|exotica ...]
#
# Why: the cabinet's Cortex-A53 has a 32 KB instruction cache, and the recompiled programs are tens of megabytes of
# code - Off Road Challenge's race ran its code from all over the module, and its main CPU needed 24 ms a frame (the
# budget is 17.26). With the hot code laid out together (the profile's call graph; cold code out of the way) 12 ms.
# The profile has to come from the 32-bit ARM build itself: one made on another processor does not fit its functions.
#
# PROFILE_FRAMES: the run's length (4300: the power-up and a race; more covers more of the game - Off Road Challenge's
# second course needed 9000). The Cruis'n games then run again as the Android program's autoplay drives them
# (APPPLAY, PROFILE_APP_FRAMES, 10500): its second race is another course, and with the first run's profile alone
# Cruis'n USA's main CPU needed 15 ms a frame there against 8 elsewhere. The two runs' counts are added up.
# Cruis'n Exotica runs a race on each of seven tracks (MENUWHEEL picks it), two at a time: with one track's profile the
# others fell to 52 frames a second in places.
# Needs what build.sh needs, and the cabinet on adb (about 150 MB free on /data while it runs; removed afterwards).
# A profile belongs to the generated code: make it again after a change to the recompiler or the cores.
set -euo pipefail

pc=$(cd "$(dirname "$0")/../.." && pwd)
roms=${1:-$pc/../roms}
shift || true
games=${*:-usa world offroad exotica}
sdk=${ANDROID_HOME:-$HOME/Library/Android/sdk}
ndk=${ANDROID_NDK:-$(ls -d "$sdk"/ndk/* | sort -V | tail -1)}
tc=$(ls -d "$ndk"/toolchains/llvm/prebuilt/* | head -1)/bin
adb=${ADB:-$sdk/platform-tools/adb}
host=$pc/build-host
out=$pc/build-android
pgo=$out/pgo
dev=/data/local/tmp/midv-pgo
cflags="-mcpu=cortex-a53 -mthumb -Os -static-libstdc++ -Qunused-arguments -Wl,--build-id=sha1"

# the recompiler for this machine, the headless machine for the cabinet
cmake -S "$pc" -B "$host" -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$host" --target cruisn_headless exotica_headless cruisn_mkmodule
cmake -S "$pc" -B "$out" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
	-DANDROID_ABI=armeabi-v7a -DANDROID_PLATFORM=android-26 -DANDROID_ARM_MODE=thumb -DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_CXX_FLAGS="-mcpu=cortex-a53" -DCMAKE_C_FLAGS="-mcpu=cortex-a53" >/dev/null
cmake --build "$out" --target cruisn_headless exotica_headless
mkdir -p "$pgo" "$out/push"
"$tc/llvm-strip" -o "$out/push/cruisn_headless" "$out/bin/cruisn_headless"
"$tc/llvm-strip" -o "$out/push/exotica_headless" "$out/bin/exotica_headless"
"$adb" shell "rm -rf $dev; mkdir -p $dev/raw"
"$adb" push "$out/push/cruisn_headless" "$dev/" >/dev/null

for game in $games; do
	generator=cruisn_headless
	case $game in
		usa) ver=4.5; zip=crusnusa; drive="" ;;
		world) ver=world-2.5; zip=crusnwld; drive="" ;;
		offroad) ver=offroad-1.63; zip=offroadc; drive="--gear 2500=1 --gear 2800=3" ;;   # (the autoplay picks the manual gearbox)
		exotica) ver=exotica-2.4; zip=crusnexo; drive=""; generator=exotica_headless ;;
		*) echo "unknown game $game"; exit 1 ;;
	esac
	# (Exotica: the usual floating point in few instructions, c3x_fastfp.h; the V-Unit games' profiles were made without)
	fast=; [ "$game" = exotica ] && fast=-DC3X_FAST_FP
	echo "== $game: the instrumented module"
	"$host/bin/cruisn_mkmodule" --generator "$host/bin/$generator" --compiler "$tc/armv7a-linux-androideabi26-clang++" \
		--target-flags "$cflags $fast -fprofile-generate" --src "$pc/src" --rom "$(cd "$roms" && pwd)/$zip.zip" --ver "$ver" \
		--out "$out/modules/gen-$game.so" --work "$out/modules/work-gen-$game"
	"$tc/llvm-strip" -o "$out/push/gen-$game.so" "$out/modules/gen-$game.so"
	"$adb" push "$out/push/gen-$game.so" "$roms/$zip.zip" "$dev/" >/dev/null
	rm -f "$out/push/gen-$game.so"
	echo "== $game: a race on the cabinet"
	if [ "$game" = exotica ]; then
		[ -f "$out/nv-exotica/m48t35" ] || { echo "build.sh exotica first: it makes the calibrated save"; exit 1; }
		"$adb" push "$out/push/exotica_headless" "$dev/" >/dev/null
		"$adb" push "$out/nv-exotica/." "$dev/nv/" >/dev/null
		for pair in "30 60" "95 128" "160 195" "240"; do
			"$adb" shell "cd $dev && export LLVM_PROFILE_FILE=$dev/raw/%m.profraw RECOMP_DLL=./gen-$game.so JIT=1 DCSJIT=1 STATIC=2 AUTOPILOT=600 ADJ=1C=1 RASTER_OFF=1; \
				for w in $pair; do MENUWHEEL=\$w ./exotica_headless $zip.zip --dips fbff --nvram nv --fixed-clock --every 0 --frames ${PROFILE_FRAMES:-7000} > /dev/null 2>&1 & done; wait"
		done
	else
	"$adb" shell "cd $dev && rm -f raw/* && LLVM_PROFILE_FILE=$dev/raw/%m.profraw PIN=1,2,3 DCSTHREAD=3 RASTERTHREAD=1 PALDISPLAY=1 \
		RECOMP_DLL=./gen-$game.so JIT=1 DCSJIT=1 STATIC=2 DEFAULT_NV=1 STEADY=3 ./cruisn_headless --rom $zip.zip --ver $ver \
		--frames ${PROFILE_FRAMES:-4300} --autoplay $drive > /dev/null 2>&1"
	fi
	if [ "$game" = usa ] || [ "$game" = world ]; then
		"$adb" shell "cd $dev && LLVM_PROFILE_FILE=$dev/raw/%m.profraw APPPLAY=1 PIN=1,2,3 DCSTHREAD=3 RASTERTHREAD=1 PALDISPLAY=1 \
			RECOMP_DLL=./gen-$game.so JIT=1 DCSJIT=1 STATIC=2 DEFAULT_NV=1 STEADY=3 ./cruisn_headless --rom $zip.zip --ver $ver \
			--frames ${PROFILE_APP_FRAMES:-10500} > /dev/null 2>&1"
	fi
	"$adb" shell "cd $dev && rm -f gen-$game.so $zip.zip"
	rm -rf "$pgo/raw-$game"
	"$adb" pull "$dev/raw/." "$pgo/raw-$game/" >/dev/null
	"$tc/llvm-profdata" merge -o "$pgo/$ver.profdata" "$pgo/raw-$game"/*.profraw
	rm -rf "$pgo/raw-$game"
	ls -la "$pgo/$ver.profdata"
done
"$adb" shell "rm -rf $dev"
echo "Profiles in $pgo: build.sh uses them"
