#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build FFmpeg's decoders for the videos that the console's own decoder does not take, in
# build/ffmpeg/horizon. FFmpeg 7.1 as it is built here is under the LGPL 2.1 or later.
# tools/sources.sh makes the source.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/tools/common.sh"
"$root/tools/sources.sh" ffmpeg
export DEVKITPRO="$devkitpro"
. "$devkitpro/switch2vars.sh"
mkdir -p "$root/build/ffmpeg/horizon"
cd "$root/build/ffmpeg/horizon"
# The library keeps the text of these options, so no path of this computer is among them.
[ -f config.h ] || ../src/configure --prefix=/ \
	--enable-cross-compile --cross-prefix=aarch64-none-elf- --target-os=horizon --arch=aarch64 \
	--enable-pic --disable-shared --enable-static --disable-programs --disable-doc --disable-debug \
	--disable-autodetect --disable-network --disable-everything --disable-avdevice --disable-avformat \
	--disable-avfilter --disable-swscale --disable-swresample --disable-postproc --disable-runtime-cpudetect \
	--enable-avcodec --enable-neon --enable-decoder=h264,hevc,vp9 \
	--extra-cflags="$CPPFLAGS $CFLAGS -D_GNU_SOURCE" --extra-ldflags="$LDFLAGS"
grep -q "define HAVE_PTHREADS 1" config.h || fail "FFmpeg found no threads"
grep -q "define CONFIG_GPL 0" config.h || fail "FFmpeg would be under the GPL"
make -j"$(sysctl -n hw.logicalcpu)" install DESTDIR="$PWD/out" ECFLAGS="-ffile-prefix-map=$root/build/ffmpeg/="
