#!/bin/bash
# This project's software renderer against MAME's, picture for picture (README.md beside this file).
#   compare.sh <name> <mame set> <version> <from> <to> <play 0|1> [pokes "hexaddr=hexword,..."] [pokes from frame]
# Environment: MAME (default D:/Mame/mame.exe, or mame on the PATH elsewhere), ROMS (D:/Mame/roms), WORK (a scratch folder, required), DSW (f9bf),
# BUILD (the build folder's bin: build/bin/Release on Windows, build-mac/bin on macOS),
# KEEPREC (1: the recording stays, for a game program's --replay), POKETO (the pokes end at this frame), ZIP (the zip of a clone's parent set: ZIP=crusnwld for crusnwld24).
# MAME runs without a window, with its own nvram / cfg / snapshot folders under WORK: the user's MAME is not touched.
here="$(cd "$(dirname "$0")" && pwd)"
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) exe=.exe; BUILD=${BUILD:-$here/../../build/bin/Release}; MAME=${MAME:-D:/Mame/mame.exe} ;;
  *) exe=; BUILD=${BUILD:-$here/../../build-mac/bin}; MAME=${MAME:-$(command -v mame)} ;;
esac
H="$BUILD/cruisn_headless$exe"
ROMS=${ROMS:-D:/Mame/roms}
[ -n "$WORK" ] || { echo "WORK is not set"; exit 1; }
zip=${ZIP:-$2}; name=$1; set_=$2; ver=$3; from=$4; to=$5; play=$6; pokes=$7; pfrom=${8:-1400}
w="$WORK/run_$name"; mkdir -p "$w/nvram/$set_" "$w/ours" "$w/snap" "$WORK/res"
# the same CMOS on both sides: this project's defaults
DEFAULT_NV=1 "$H" --rom "$ROMS/$zip.zip" --ver $ver --frames 1 --save-nv "$w/nvram/$set_/nvram" >/dev/null 2>&1
cd "$w"
( export M_OUT=rec.bin M_FROM=$from M_TO=$to M_DSW=${DSW:-f9bf}; [ "$play" = 1 ] && export M_PLAY=1; [ -n "$pokes" ] && export M_POKE="$pokes" M_POKEFROM=$pfrom M_POKETO=${POKETO:-1000000000}
  "$MAME" $set_ -noreadconfig -rompath "$ROMS" -video none -sound none -nothrottle -skip_gameinfo -nvram_directory nvram -cfg_directory cfg -snapshot_directory snap -autoboot_delay 0 -autoboot_script "$(cygpath -m "$here/record.lua" 2>/dev/null || echo "$here/record.lua")" > mame.log 2>&1 )
REPLAY=rec.bin SHOTFROM=$from SHOTDIR=ours "$H" --rom "$ROMS/$zip.zip" --ver $ver > ours.log 2>&1
[ -n "$KEEPREC" ] || rm -f "$w/rec.bin"
# (exact.py with Python and its packages; the same comparison built as mamecmp_exact otherwise)
if [ -x "$BUILD/mamecmp_exact$exe" ]; then "$BUILD/mamecmp_exact$exe" ours snap $from $to "$WORK/res/$name" clean
else python "$here/exact.py" ours snap $from $to "$WORK/res/$name" clean; fi | tee "$WORK/res/$name.txt"
