#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the parts of Mesa that draw the guest's picture, in build/mesa:
#   tools/build-mesa.sh horizon   Zink, and OunceVK's own library with our changes
#   tools/build-mesa.sh linux     the software drivers, and Zink on software Vulkan
# tools/sources.sh makes the source. The compilers are in OunceVK's container.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/tools/common.sh"
host=$1
mesa=$root/build/mesa
common="--buildtype release --wrap-mode=nodownload -Dplatforms= -Dglx=disabled -Degl=disabled
	-Dgbm=disabled -Dgles1=disabled -Dgles2=disabled -Dvideo-codecs= -Dvulkan-layers=
	-Dbuild-tests=false -Dlibunwind=disabled -Dlmsensors=disabled -Dvalgrind=disabled -Dzstd=disabled
	-Dxmlconfig=disabled --native-file /m/src/switch2/crossfiles/host.ini"
case $host in
linux)
	options="$common -Dopengl=false -Dllvm=enabled -Dshared-llvm=enabled -Dgallium-drivers=softpipe,llvmpipe,zink
		-Dvulkan-drivers=swrast -Dzlib=disabled -Dshader-cache=disabled"
	targets=all
	;;
horizon)
	# Without an API there would be no compiler for shaders.
	options="$common -Dopengl=true -Dllvm=disabled -Dgallium-drivers=zink -Dvulkan-drivers= -Dperfetto=false
		-Dandroid-libbacktrace=disabled -Ddriconf-policy=defaults-only -Dshader-cache=enabled
		-Dshader-cache-max-size=256M --cross-file /m/src/switch2/crossfiles/horizon.cross"
	targets="src/gallium/drivers/zink/libzink.a src/gallium/auxiliary/libgallium.a
		src/gallium/winsys/sw/null/libws_null.a src/compiler/nir/libnir.a
		src/compiler/libcompiler.a src/compiler/spirv/libvtn.a src/util/libmesa_util.a
		src/util/libmesa_util_simd.a src/util/blake3/libblake3.a src/util/libxmlconfig.a
		src/c11/impl/libmesa_util_c11.a src/vulkan/util/libvulkan_util.a"
	;;
*)
	fail "usage: $0 linux|horizon"
	;;
esac
"$root/tools/sources.sh" mesa

if [ "$host" = horizon ]; then
	# OunceVK's finished library. Our changes are for this version alone, so it is the
	# devkit's only while that has it.
	version=20261123.1
	sum=b7d2d6ed957a1e5139b445fdf1c59327e12666a0d41ce5474b42c805e7615ce6
	library=$mesa/ouncevk/lib/libouncevk.a
	mkdir -p "$mesa/ouncevk/lib"
	cp "$devkitpro/portlibs/switch2/lib/libouncevk.a" "$library.new" 2>/dev/null || : > "$library.new"
	if ! echo "$sum  $library.new" | shasum -a 256 -c - > /dev/null 2>&1; then
		package=ouncevk-$version-1-any.pkg.tar.zst
		mkdir -p "$root/build/downloads"
		curl -fL --progress-bar -o "$root/build/downloads/$package" \
			"https://github.com/ouncebrew/ouncevk/releases/download/$version/$package"
		zstd -dcq "$root/build/downloads/$package" |
			tar -xOf - opt/devkitpro/portlibs/switch2/lib/libouncevk.a > "$library.new"
		echo "$sum  $library.new" | shasum -a 256 -c - > /dev/null || fail "$package is not the one expected"
	fi
	python3 -I "$root/tools/ouncevk-memory.py" "$library.new"
	# Its large blocks can be RAM that Linux lends (runtime/venus/borrow_horizon.cpp), and its
	# submissions keep their room (runtime/venus/room_horizon.cpp).
	"${gcc}objcopy" \
		--redefine-sym malloc=ouncarium_gpu_malloc --redefine-sym free=ouncarium_gpu_free \
		--redefine-sym svcQueryMemory=ouncarium_gpu_query \
		--redefine-sym svcSetMemoryAttribute=ouncarium_gpu_attribute \
		--redefine-sym nvIoctl=ouncarium_gpu_ioctl \
		--add-symbol ouncevk_mem_create=.text.nvkmd_nvgpu_native_mem_create:0,function,global \
		--globalize-symbol nvkmd_nvgpu_native_mem_create --weaken-symbol nvkmd_nvgpu_native_mem_create \
		--add-symbol ouncevk_queue_set_lost=.text._vk_queue_set_lost:0,function,global \
		--globalize-symbol _vk_queue_set_lost --weaken-symbol _vk_queue_set_lost \
		"$library.new"
	mv "$library.new" "$library"
fi

mkdir -p "$mesa/tools"
cp "$root/tools/glslang-preamble.py" "$mesa/tools/glslangValidator"
chmod +x "$mesa/tools/glslangValidator"
# shellcheck disable=SC2086
docker run --rm -v "$mesa:/m" -v "$devkitpro/libounce:/ounce-nx:ro" -w /m/src "$image" sh -c '
	set -e
	export PATH=/m/tools:$PATH
	host=$1 targets=$2
	shift 2
	[ -f "/m/$host/build.ninja" ] || meson setup "/m/$host" /m/src "$@"
	ninja -C "/m/$host" -j "${JOBS:-$(nproc)}" $targets' sh "$host" "$targets" $options < /dev/null
