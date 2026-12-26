#!/bin/bash
# make_source.sh <calspeed.chd> [work folder] : makes src/game/g_*.cpp, game.h and names.h from the player's own copy of the game.
# Needs Ghidra 12.2 with its decompiler's source (Homebrew's has it), make, bison, flex, clang++, python3. About 2 GB in the work folder.
#   GHIDRA=<folder with support/analyzeHeadless>   OUT=<folder for the C++, src/game otherwise>
set -euo pipefail
[ $# -ge 1 ] || { sed -n 2,4p "$0"; exit 1; }
here=$(cd "$(dirname "$0")" && pwd); pc=$(cd "$here/../.." && pwd); chd=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
work=${2:-$pc/build-calspeed-source}; mkdir -p "$work"; work=$(cd "$work" && pwd); out=${OUT:-$here/../src/game}
ghidra=${GHIDRA:-$(ls -d /opt/homebrew/Cellar/ghidra/*/libexec 2>/dev/null | sort -V | tail -1)}
[ -x "$ghidra/support/analyzeHeadless" ] || { echo "no Ghidra: set GHIDRA to its folder"; exit 1; }
case $(uname -s)-$(uname -m) in Darwin-arm64) os=mac_arm_64;; Darwin-*) os=mac_x86_64;; Linux-aarch64) os=linux_arm_64;; *) os=linux_x86_64;; esac
cd "$work"; export PYTHONDONTWRITEBYTECODE=1

echo "1 the disk's files"
if [ ! -f fs/CODE/vmunix ]; then
	[ -f miniz.o ] || cc -O2 -c "$pc/third_party/miniz/miniz.c" -o miniz.o
	[ -f lzma.o ] || cc -O2 -c "$pc/third_party/lzma/LzmaDec.c" -o lzma.o
	clang++ -std=c++20 -O2 -I"$pc/src" -I"$pc/third_party/miniz" -I"$pc/third_party/lzma" "$here/chddump.cpp" "$pc/src/machine/chd_reader.cpp" miniz.o lzma.o -o chddump
	./chddump "$chd" disk.img; python3 "$pc/tools/csfs.py" disk.img fs | tail -1; rm disk.img
fi
python3 "$here/elfprog.py" fs/CODE/vmunix prog.bin syms.txt

echo "2 Ghidra with the changed printer (a copy; the installed one stays as it is)"
if [ ! -f gh/patched ]; then
	rm -rf gh; cp -R "$ghidra" gh; chmod -R u+w gh; cp -R gh/Ghidra/Features/Decompiler/src/decompile dc
	(cd dc && patch -p1 < "$here/ghidra/printc.patch" && cd cpp && make -j8 ghidra_opt > ../make.log 2>&1) || { tail "$work/dc/make.log"; exit 1; }
	mkdir -p gh/Ghidra/Features/Decompiler/os/$os; cp dc/cpp/ghidra_opt gh/Ghidra/Features/Decompiler/os/$os/decompile; rm -rf dc; touch gh/patched
fi

echo "3 the program's functions as text"
rm -rf project; mkdir project
gh/support/analyzeHeadless project calspeed -import prog.bin -processor MIPS:LE:64:64-32addr -cspec o32 -loader BinaryLoader -loader-baseAddr 0x80000000 \
	-scriptPath "$here/ghidra" -preScript Names.java "$work/syms.txt" -postScript Export.java "$work/syms.txt" "$work/x.c" pid > ghidra.log 2>&1 || { tail ghidra.log; exit 1; }
grep -E "(Names|Export).java> (named|functions)" ghidra.log | sed 's/.*java> //; s/ (GhidraScript).*//'

echo "4 the C++"
python3 "$here/port.py" x.c syms.txt "$out"
