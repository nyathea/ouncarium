#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds Ouncarium from its sources. This gets the sources of the other projects that it is
# made of, builds them, and makes the program for the console:
#   build/sdcard/switch/ouncarium.nro
# The first time takes a while. After that only what has changed is built again.
# get-android.py gets Android, which the program needs beside it.
set -e
root=$(cd "$(dirname "$0")" && pwd)
cd "$root"
. tools/common.sh

# --- what has to be there ---------------------------------------------------------
[ "$(uname -s) $(uname -m)" = "Darwin arm64" ] || fail "This needs a Mac with Apple silicon."
missing=
need() {
	missing="$missing
  $1"
}
command -v /usr/bin/clang > /dev/null && /usr/bin/clang --version > /dev/null 2>&1 ||
	need "Xcode's command line tools:  xcode-select --install"
command -v brew > /dev/null || need "Homebrew:  https://brew.sh"
for tool in cmake:cmake ninja:ninja gmake:make python3:python zstd:zstd; do
	command -v "${tool%:*}" > /dev/null || need "${tool%:*}:  brew install ${tool#*:}"
done
[ -n "$OUNCARIUM_LLVM" ] || [ -x "$(brew --prefix llvm 2> /dev/null)/bin/clang" ] || need "LLVM:  brew install llvm"
[ -x "${gcc}gcc" ] || need "devkitPro's pacman:  https://devkitpro.org/wiki/devkitPro_pacman"
for file in libounce/switch.specs portlibs/switch2/include/kaihen.h switch2vars.sh; do
	[ -e "$devkitpro/$file" ] || {
		need "The Switch 2 devkit:  install.sh of https://github.com/ouncebrew/ounce-devkit"
		break
	}
done
[ -e "$devkitpro/portlibs/switch/lib/libz.a" ] || need "zlib for the Switch:  sudo dkp-pacman -S switch-zlib"
docker info > /dev/null 2>&1 || need "Docker, running:  https://www.docker.com (or OrbStack, or Colima)"
[ -z "$missing" ] || fail "Please install these first:$missing"

# --- the parts --------------------------------------------------------------------
# part NAME DESCRIPTION SCRIPT [ARGUMENT] -- FILE...: builds a part whose files have changed.
part() {
	name=$1 description=$2 script=$3 argument=
	shift 3
	[ "$1" = -- ] || { argument=$1; shift; }
	shift
	if changed "$name" "$script" tools/common.sh tools/sources.sh "$@"; then
		echo "== $description"
		part_hash=$now
		logged "$name" "$script" $argument
		echo "$part_hash" > "$stamps/$name"
	fi
}
if ! docker image inspect "$image" > /dev/null 2>&1; then
	tools/sources.sh mesa
	echo "== The container with Mesa's compilers (once, about a quarter of an hour)"
	logged container docker build -t "$image" build/mesa/src/switch2/toolchain
fi
echo "== Sources"
tools/sources.sh
part mesa "Mesa" tools/build-mesa.sh horizon -- patches/mesa/*.patch tools/ouncevk-memory.py tools/glslang-preamble.py
part venus "Venus" tools/build-venus.sh horizon -- $(find runtime/venus/include -type f | sort)
part ffmpeg "FFmpeg" tools/build-ffmpeg.sh -- patches/ffmpeg/*.patch
part kernel "Linux" tools/build-kernel.sh -- $(find kernel -type f | sort)

echo "== Ouncarium"
[ -f build/horizon/build.ninja ] || logged configure cmake -S . -B build/horizon -G Ninja \
	-DCMAKE_TOOLCHAIN_FILE=cmake/horizon.cmake
logged program ninja -C build/horizon program
mkdir -p build/sdcard/switch
cp build/horizon/ouncarium.nro build/sdcard/switch/
echo
echo "The program is build/sdcard/switch/ouncarium.nro."
[ -f build/sdcard/switch/ouncarium/android/system.img ] ||
	echo "Android comes with: python3 get-android.py"
