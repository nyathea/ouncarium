#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds Ouncarium from its sources. This gets the sources of the other projects that it is
# made of, builds them, and makes the program for the console:
#   build/sdcard/switch/ouncarium.nro
# The first time takes a while. After that only what has changed is built again.
#
# It needs git and Docker, on Linux, macOS or Windows with WSL. All else is in a container
# then. A Mac with Apple silicon that has the tools itself builds without it, which is
# faster; DOCKER=1 takes the container there too.
set -e
root=$(cd "$(dirname "$0")" && pwd)
cd "$root"
. tools/common.sh

# --- what has to be there ---------------------------------------------------------
missing=
need() {
	missing="$missing
  $1"
}
look_for_tools() {
	/usr/bin/clang --version > /dev/null 2>&1 || need "Xcode's command line tools:  xcode-select --install"
	command -v brew > /dev/null || need "Homebrew:  https://brew.sh"
	for tool in cmake:cmake ninja:ninja gmake:make python3:python zstd:zstd; do
		command -v "${tool%:*}" > /dev/null || need "${tool%:*}:  brew install ${tool#*:}"
	done
	[ -n "$OUNCARIUM_LLVM" ] || [ -x "$(brew --prefix llvm 2> /dev/null)/bin/clang" ] ||
		need "LLVM:  brew install llvm"
	[ -x "${gcc}gcc" ] || need "devkitPro's pacman:  https://devkitpro.org/wiki/devkitPro_pacman"
	for file in libounce/switch.specs portlibs/switch2/include/kaihen.h switch2vars.sh; do
		[ -e "$devkitpro/$file" ] || {
			need "The Switch 2 devkit:  install.sh of https://github.com/ouncebrew/ounce-devkit"
			break
		}
	done
	for library in z:zlib curl:curl; do
		[ -e "$devkitpro/portlibs/switch/lib/lib${library%:*}.a" ] ||
			need "${library#*:} for the Switch:  sudo dkp-pacman -S switch-${library#*:}"
	done
}
if [ -z "$IN_DOCKER" ]; then
	command -v git > /dev/null || fail "Please install git first."
	docker info > /dev/null 2>&1 || fail "This needs Docker, running: https://www.docker.com"
	if ! docker image inspect "$image" > /dev/null 2>&1; then
		tools/sources.sh mesa
		echo "== The container with Mesa's compilers (once, about a quarter of an hour)"
		logged container docker build -t "$image" build/mesa/src/switch2/toolchain
	fi
	how=mac
	if [ "$DOCKER" ] || [ "$(uname -s) $(uname -m)" != "Darwin arm64" ]; then
		how=container
	else
		look_for_tools
		if [ "$missing" ]; then
			echo "Building in a container. To build without one, install:$missing"
			how=container
		fi
	fi
	# Neither can go on with what the other has begun.
	[ "$(cat build/how 2> /dev/null || echo $how)" = $how ] ||
		fail "build/ was made in another way ($(cat build/how)). Please use another copy of the project for this."
	echo $how > build/how
	if [ $how = container ]; then
		own=ouncarium-build
		if changed own-container tools/Dockerfile || ! docker image inspect $own > /dev/null 2>&1; then
			echo "== The container with all other tools (once, some minutes)"
			hash=$now
			logged own-container docker build -t $own -f tools/Dockerfile tools
			echo "$hash" > "$stamps/own-container"
		fi
		set -- --rm --init -u "$(id -u):$(id -g)" -v "$root:/ouncarium"
		# Linux has files whose names differ only by letter case. Where the disk does not tell those
		# apart, they are in a volume of Docker's.
		: > build/letter-CASE
		if [ -e build/letter-case ]; then
			mkdir -p build/kernel-tree
			docker run --rm -v ouncarium-linux:/linux $own chown "$(id -u):$(id -g)" /linux
			set -- "$@" -v ouncarium-linux:/ouncarium/build/kernel-tree
		fi
		rm -f build/letter-CASE
		exec docker run "$@" $own ./build.sh
	fi
fi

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
echo "== Sources"
tools/sources.sh
part mesa "Mesa" tools/build-mesa.sh horizon -- patches/mesa/*.patch tools/ouncevk-memory.py tools/glslang-preamble.py
part venus "Venus" tools/build-venus.sh horizon -- patches/virglrenderer/*.patch $(find runtime/venus/include -type f | sort)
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
