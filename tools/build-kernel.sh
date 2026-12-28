#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the guest's Linux: build/kernel/vmlinux, one arm64 program for the console and for
# arm64 Linux. Arguments go to make. tools/sources.sh makes the source.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/tools/common.sh"
tree=$root/build/kernel-tree
llvm=${OUNCARIUM_LLVM:-$(brew --prefix llvm)/bin}
compat=$root/build/kernarium/kernel/mainline-6.18/build/toolchain/darwin-host
"$root/tools/sources.sh" linux
out=$tree/out
src=$tree/src
mkdir -p "$out"
# Our own files are in kernel/overlay; changes of Linux's are in kernel/patches.
rsync -rc --delete "$root/kernel/overlay/arch/um/os-Ounce/" "$src/arch/um/os-Ounce/"
rsync -c "$root/kernel/overlay/arch/um/Makefile-os-Ounce" "$src/arch/um/"
# The build's own tools read ELF files, and macOS has no elf.h.
elf=$root/build/host-include
if [ ! -s "$elf/elf.h" ]; then
	mkdir -p "$elf/bits"
	docker run --rm "$image" cat /usr/include/elf.h > "$elf/elf.h"
	echo '#include <sys/cdefs.h>' > "$elf/features.h"
	: > "$elf/bits/auxv.h"
fi
uapi="-idirafter $out/arch/arm64/include/generated/uapi -idirafter $src/arch/arm64/include/uapi -idirafter $src/include/uapi -idirafter $out/include/generated/uapi"
kmake() {
	PATH="$compat/bin:$PATH" KBUILD_BUILD_USER=ouncarium KBUILD_BUILD_HOST=ouncarium \
	gmake -C "$src" O="$out" ARCH=um SUBARCH=arm64 UML_HOST_OS=Ounce \
		CC="$llvm/clang" HOSTCC="$llvm/clang" LD="${gcc}ld" OUNCE_LD="${gcc}ld" \
		AR="$llvm/llvm-ar" NM="$llvm/llvm-nm" OBJCOPY="$llvm/llvm-objcopy" \
		OBJDUMP="$llvm/llvm-objdump" READELF="$llvm/llvm-readelf" STRIP="$llvm/llvm-strip" \
		HOSTCFLAGS="-include $compat/host_compat.h -I$compat/include -idirafter $elf $uapi" "$@"
}
boot=$root/kernel/config/boot.fragment
android=$root/kernel/config/android.fragment
if [ ! -f "$out/.config" ] || [ "$boot" -nt "$out/.config" ] || [ "$android" -nt "$out/.config" ]; then
	cat "$boot" "$android" > "$out/.config"
	kmake -s olddefconfig
	touch "$out/.config"
	# An option that Kconfig dropped or forced should not be a surprise.
	cat "$boot" "$android" | grep -E '^(CONFIG_|# CONFIG_.* is not set)' |
	while read -r line; do
		case $line in
		'#'*) name=${line#\# }; name=${name% is not set}
		      if grep -q "^$name=" "$out/.config"; then echo "config: $name came back"; fi ;;
		*) grep -qxF "$line" "$out/.config" || echo "config: $line was dropped" ;;
		esac
	done
fi
kmake -j"$(sysctl -n hw.logicalcpu)" "$@"
mkdir -p "$root/build/kernel"
cp "$out/vmlinux" "$root/build/kernel/vmlinux"
