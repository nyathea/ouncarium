#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the receiver of the guest's Vulkan calls, virglrenderer's Venus:
#   tools/build-venus.sh horizon|linux     build/venus/HOST/libvenus.a
# tools/sources.sh makes the source.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/tools/common.sh"
host=$1
case $host in
horizon | linux) ;;
*) fail "usage: $0 horizon|linux" ;;
esac
"$root/tools/sources.sh" venus
venus=$root/build/venus
# The code that the protocol's generator writes over what is there.
mkdir -p "$venus/protocol" "$venus/$host"
contained -v "$venus:/v" -w /v -- sh -c '
	python3 -B venus-protocol/vn_protocol.py --outdir /v/protocol \
		--registry /v/vulkan-headers/registry/vk.xml --renderer &&
	cd virglrenderer/src/venus &&
	python3 -B vkr_device_object.py -o /v/protocol vkr_device_object.json'

compile='
	set -e
	export compile="$1" venus="$2" port="$3" out="$4" tools="$5"
	cd "$venus/virglrenderer/src"
	rm -f "${out:?}"/*.o "${out:?}/libvenus.a"
	# All programs are in one process, which does not end with them: ..._WORKER_THREAD makes the
	# receiver give back what a program that was ended still had.
	# Mesa has the same helpers, in other versions: only the names of the receiver stay visible.
	files="$(ls venus/*.c | grep -v vkr_library.c) mesa/util/hash_table.c mesa/util/ralloc.c
		mesa/util/u_debug.c mesa/util/u_math.c"
	echo $files | tr " " "\n" | xargs -P 8 -n 1 sh -c "$compile -std=gnu11 -O2 -w -DVENUS_RECEIVER -DNDEBUG \
		-DENABLE_RENDER_SERVER_WORKER_THREAD=1 \
		-ffunction-sections -fdata-sections -fvisibility=default \
		-I\"\$port\" -include port.h -I. -Imesa -Imesa/compat -Imesa/pipe -Igallium/include -Ivenus \
		-I\"\$venus/protocol\" -I\"\$venus/vulkan-headers/include\" -I\"\$venus/vulkan-headers/include/vulkan\" \
		-c \$0 -o \"\$out/\$(basename \$0 .c).o\""
	cd "$out"
	"${tools}ld" -r -o venus.o vkr_*.o hash_table.o ralloc.o u_*.o
	"${tools}nm" --defined-only -g venus.o | sed -nE "s/.* (vkr_renderer_.*|vkr_get_capset)$/\1/p" > names
	"${tools}objcopy" --keep-global-symbols=names venus.o receiver.o
	"${tools}ar" rcs libvenus.a receiver.o'
if [ "$host" = horizon ]; then
	sh -c "$compile" sh "${gcc}gcc -D__SWITCH__ -D_DEFAULT_SOURCE -mcpu=cortex-a78c+crypto -mtp=soft -fPIE" \
		"$venus" "$root/runtime/venus/include" "$venus/horizon" "$gcc" < /dev/null
else
	contained -v "$venus:/v" -v "$root/runtime/venus/include:/port:ro" -- \
		sh -c "$compile" sh "gcc -fPIC" /v /port /v/linux ""
fi
