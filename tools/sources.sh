#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Gets the sources of other projects, in build/, and puts our changes (patches/,
# kernel/patches) on top:
#   tools/sources.sh [kernarium] [mesa] [venus] [libounce] [ffmpeg] [linux]     all without an argument
# Each is a fixed version, and is checked. A source whose version and patches are still the
# same stays as it is; else it is made anew, WITHOUT what was changed in it by hand.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/tools/common.sh"

# checkout NAME URL COMMIT DIRECTORY [PATCH...]
checkout() {
	name=$1 url=$2 commit=$3 tree=$4
	shift 4
	echo "$commit" > "$stamps/$name.commit"
	if [ -d "$tree/.git" ] && ! changed "source-$name" "$stamps/$name.commit" "$@"; then
		return
	fi
	echo "$name: getting $url at $(echo "$commit" | cut -c1-12)"
	mkdir -p "$tree"
	[ -d "$tree/.git" ] || git init -q "$tree"
	git -C "$tree" cat-file -e "$commit^{commit}" 2>/dev/null ||
		git -C "$tree" fetch -q --depth 1 "$url" "$commit"
	git -C "$tree" -c advice.detachedHead=false checkout -q -f --detach "$commit"
	git -C "$tree" clean -ffdq
	for patch in "$@"; do
		git -C "$tree" apply --whitespace=nowarn "$patch" || fail "$name: ${patch##*/} does not fit"
	done
	changed "source-$name" "$stamps/$name.commit" "$@" || true
	done_with "source-$name"
}

# download URL SHA256 FILE
download() {
	mkdir -p "$(dirname "$3")"
	if [ ! -f "$3" ]; then
		echo "getting $1"
		curl -fL --progress-bar -o "$3.part" "$1"
		mv "$3.part" "$3"
	fi
	echo "$2  $3" | sha256 -c - > /dev/null ||
		fail "$3 is not the file that is expected. Delete it and try again."
}

kernarium() {
	checkout kernarium https://github.com/imxieyi/Kernarium.git \
		4c56c337e5f5ab658e9fe49706e817cba2ffb61d "$root/build/kernarium" "$root"/patches/kernarium/*.patch
}

# Mesa as OunceVK has it.
mesa() {
	checkout mesa https://github.com/ouncebrew/ouncevk.git \
		97d70925dcd8ccab07f308e9dfd0ee5812e4a01c "$root/build/mesa/src" "$root"/patches/mesa/*.patch
}

# The receiver of the guest's Vulkan calls: virglrenderer's Venus and the generator of its
# protocol, both with Kernarium's patches.
venus() {
	kernarium
	venus=$root/build/venus
	series() {
		sed -n "s|^patch	\([^	]*\).*|$1/\1|p" "$1/series.tsv"
	}
	# No path here has a space but perhaps the project's own.
	IFS='
'
	checkout venus-protocol https://gitlab.freedesktop.org/virgl/venus-protocol.git \
		ca19b6358d7cc491bc3e4de76f04c6700876a8fa "$venus/venus-protocol" \
		$(series "$root/build/kernarium/tools/rootfs/vulkan/patches/venus-protocol")
	checkout virglrenderer https://gitlab.freedesktop.org/virgl/virglrenderer.git \
		e0a1caf3b147bb26dfe524dbb85ded1177e7e49e "$venus/virglrenderer" \
		$(series "$root/build/kernarium/dependencies/patches/virglrenderer") \
		"$root"/patches/virglrenderer/*.patch
	unset IFS
	checkout vulkan-headers https://github.com/KhronosGroup/Vulkan-Headers.git \
		6802bb4733b63ed5efd3adb308a6c885ef180ea1 "$venus/vulkan-headers"
}

# Only for its malloc, which host/horizon/heap.c builds in another way.
libounce() {
	checkout libounce https://github.com/ouncebrew/libounce.git \
		03af07a739a9a3b48704500cffcd6155692cc194 "$root/build/libounce" \
		"$root"/patches/libounce/*.patch
}

ffmpeg() {
	tree=$root/build/ffmpeg/src
	archive=$root/build/downloads/ffmpeg-7.1.tar.xz
	if [ -f "$tree/configure" ] && ! changed source-ffmpeg "$root"/patches/ffmpeg/*.patch; then
		return
	fi
	download https://ffmpeg.org/releases/ffmpeg-7.1.tar.xz \
		40973d44970dbc83ef302b0609f2e74982be2d85916dd2ee7472d30678a7abe6 "$archive"
	rm -rf "${tree:?}"
	mkdir -p "$tree"
	tar -xf "$archive" --strip-components 1 -C "$tree"
	for patch in "$root"/patches/ffmpeg/*.patch; do
		patch -s -d "$tree" -Np1 -i "$patch"
	done
	changed source-ffmpeg "$root"/patches/ffmpeg/*.patch || true
	done_with source-ffmpeg
}

# On a Mac, Linux is on a disk image, because it has files whose names differ only by letter
# case, and a Mac's disk does not tell those apart.
linux() {
	kernarium
	version=6.18.67
	tree=$root/build/kernel-tree
	mac=
	[ "$(uname -s)" != Darwin ] || mac=1
	if [ "$mac" ] && [ -f "$tree.sparseimage" ] && [ ! -e "$tree/src/Makefile" ]; then
		mkdir -p "$tree"
		hdiutil attach "$tree.sparseimage" -mountpoint "$tree" -nobrowse > /dev/null
	fi
	if [ -f "$tree/ready" ] && ! changed source-linux "$root"/kernel/patches/*.patch; then
		return
	fi
	if [ ! -f "$tree/ready" ]; then
		archive=$root/build/downloads/linux-$version.tar.xz
		download "https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-$version.tar.xz" \
			5101aecb9198c8153f6915b5f5186333b8e5f01b7f19ae465f39c14dc3a0a54c "$archive"
		echo "linux: unpacking (some minutes)"
		mkdir -p "$tree"
		if [ "$mac" ] && [ ! -f "$tree.sparseimage" ]; then
			hdiutil create -quiet -size 24g -type SPARSE -fs "Case-sensitive APFS" \
				-volname ouncarium-kernel "$tree.sparseimage"
			hdiutil attach "$tree.sparseimage" -mountpoint "$tree" -nobrowse > /dev/null
		fi
		rm -rf "${tree:?}/src"
		mkdir "$tree/src"
		tar -xf "$archive" -C "$tree/src" --strip-components 1
		git -C "$tree/src" init -q
		git -C "$tree/src" config core.ignorecase false
		git -C "$tree/src" config gc.auto 0
		git -C "$tree/src" config user.name ouncarium
		git -C "$tree/src" config user.email ouncarium@localhost
		linux_commit "Linux $version" e54dfec17cac3f50213b82f6fffecdaa90c75cc6
		for directory in common/patches mainline-6.18/patches/series; do
			directory=$root/build/kernarium/kernel/$directory
			awk -F '\t' '$1 == "patch" { print $2 }' "$directory/series.tsv" | while read -r patch; do
				git -C "$tree/src" apply --whitespace=nowarn "$directory/$patch"
			done
		done
		linux_commit "Kernarium's patches" 8fa4189503e739a31d3f3757ada5e405548a4324
		git -C "$tree/src" tag kernarium
		touch "$tree/ready"
	fi
	echo "linux: our patches"
	git -C "$tree/src" reset -q --hard kernarium
	git -C "$tree/src" clean -fdq
	for patch in "$root"/kernel/patches/*.patch; do
		git -C "$tree/src" apply --whitespace=nowarn "$patch" || fail "linux: ${patch##*/} does not fit"
	done
	changed source-linux "$root"/kernel/patches/*.patch || true
	done_with source-linux
}
# linux_commit NAME TREE: the source has to be the one that our patches are for.
linux_commit() {
	git -C "$tree/src" add -A -f
	[ "$(git -C "$tree/src" write-tree)" = "$2" ] || fail "$1: not the expected source"
	git -C "$tree/src" commit -q -m "$1"
}

[ $# -gt 0 ] || set -- kernarium mesa venus libounce ffmpeg linux
for source in "$@"; do
	case $source in
	kernarium | mesa | venus | libounce | ffmpeg | linux) "$source" ;;
	*) fail "usage: $0 [kernarium] [mesa] [venus] [libounce] [ffmpeg] [linux]" ;;
	esac
done
