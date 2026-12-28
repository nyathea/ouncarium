#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Starts Android on arm64 Linux in a container, with what tools/get-android.py put in build/sdcard:
#   tools/boot-android.sh [boot options --] [kernel options]
# apps/linux/boot.cpp has the boot options; --jit --cpus 6 --ram 4096 unless given. Android's
# log comes with the kernel option logcat=I. The disk that Android writes to is
# build/linux/data.img; delete it for a new Android. The last picture is in
# build/linux/picture.rgba: tools/picture.py build/linux/picture.rgba 1920 picture.png
#   OUNCARIUM_DRIVER   what draws: llvmpipe (unless given), softpipe, zink or blank
#   OUNCARIUM_DENSITY  dots per inch, 320 unless given
#   OUNCARIUM_TIMEOUT  the power button is pressed after so many seconds, 120 unless given
# tools/build-linux.sh makes the program.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/tools/common.sh"
android=$root/build/sdcard/switch/ouncarium/android
[ -x "$root/build/linux/boot" ] || fail "Run tools/build-linux.sh first."
[ -f "$android/system.img" ] || fail "Run tools/get-android.py first."
before="--jit --cpus 6 --ram 4096"
for argument in "$@"; do
	if [ "$argument" = -- ]; then
		before=
		while [ "$1" != -- ]; do before="$before $1"; shift; done
		shift
		break
	fi
done
data=$root/build/linux/data.img
[ -f "$data" ] || python3 -I - "$android/data.recipe" "$data" <<'PYTHON'
import struct, sys
recipe = open(sys.argv[1], "rb").read()
with open(sys.argv[2], "wb") as disk:
    disk.truncate(struct.unpack_from("<Q", recipe)[0])
    at = 8
    while at < len(recipe):
        offset, _, stored = struct.unpack_from("<QQQ", recipe, at)
        disk.seek(offset)
        disk.write(recipe[at + 24:at + 24 + stored])
        at += 24 + stored
PYTHON
[ ! -f "$android/aot.bin" ] || before="--ahead /card/aot.bin --ahead-after 0 $before"
# Its input is a pipe that never has anything: /dev/null could always be read.
# shellcheck disable=SC2046,SC2086
exec docker run --rm -i -e LD_LIBRARY_PATH=/build/linux/vulkan --security-opt seccomp=unconfined \
	-v "$root/build:/build" -v "$android:/card:ro" "$image" \
	sh -c 'mkfifo /tmp/in; exec 3<>/tmp/in; exec "$@" <&3' sh \
	timeout -s TERM -k 20 "${OUNCARIUM_TIMEOUT:-120}" \
	/build/linux/boot --gpu "${OUNCARIUM_DRIVER:-llvmpipe}" --picture /build/linux/picture.rgba --net \
	$before /build/kernel/vmlinux console=ttyS0 $(cat "$android/options.txt") \
	androidboot.lcd_density="${OUNCARIUM_DENSITY:-320}" \
	initrd=/card/system.img ubd0r=/card/system.img ubd1=/build/linux/data.img "$@"
