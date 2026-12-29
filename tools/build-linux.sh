#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds build/linux/boot, which starts the same kernel and Android on arm64 Linux in a
# container, for work on them without a console (tools/boot-android.sh). Its picture comes
# from Mesa's software drivers. Needs what build.sh makes; the first time takes some minutes.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
. "$root/tools/common.sh"
cd "$root"
[ -f build/kernel/vmlinux ] || fail "Run build.sh first."
if [ ! -d build/sysroot-linux/usr/include ]; then
	mkdir -p build/sysroot-linux
	docker run --rm "$image" sh -c 'tar -C / -chf - usr/include usr/lib/aarch64-linux-gnu \
		usr/lib/gcc/aarch64-linux-gnu 2>/dev/null' | tar -C build/sysroot-linux -xf -
	cp "$devkitpro"/portlibs/switch/include/z*.h build/sysroot-linux/usr/include/
fi
echo "== Mesa"
logged mesa-linux tools/build-mesa.sh linux
echo "== Venus"
logged venus-linux tools/build-venus.sh linux
echo "== boot"
[ -f build/linux/build.ninja ] || logged configure-linux cmake -S . -B build/linux -G Ninja \
	-DCMAKE_TOOLCHAIN_FILE=cmake/linux.cmake
logged linux ninja -C build/linux boot_main graphics venus
# The Mac has no linker for it.
docker run --rm -v "$root/build:/build" -v "$root/host/linux:/host:ro" "$image" sh -c '
	set -e
	cd /build/linux
	m=/build/mesa/linux/src
	# Zink looks for the system'"'"'s Vulkan. Here that is Mesa'"'"'s software driver.
	mkdir -p vulkan
	gcc -shared -fPIC -Wl,--no-as-needed -o vulkan/libvulkan.so.1 /host/vulkan.c \
		-L$m/gallium/targets/lavapipe -l:libvulkan_lvp.so -Wl,-rpath,$m/gallium/targets/lavapipe
	g++ -Wl,--gc-sections -o boot $(find CMakeFiles/boot_main.dir -name "*.obj" -o -name "*.o") libgraphics.a \
		-Wl,--start-group libvenus.a /build/venus/linux/libvenus.a libkernel_runtime.a libconvert.a libengine_jit.a \
		libengine_cpu.a libengine_memory.a libengine_host.a \
		$m/gallium/drivers/llvmpipe/libllvmpipe.a $m/gallium/drivers/softpipe/libsoftpipe.a \
		$m/gallium/drivers/zink/libzink.a $m/gallium/winsys/sw/null/libws_null.a \
		$m/gallium/auxiliary/libgallium.a $m/compiler/nir/libnir.a $m/compiler/libcompiler.a \
		$m/compiler/spirv/libvtn.a $m/util/libmesa_util.a $m/util/libmesa_util_simd.a \
		$m/util/blake3/libblake3.a $m/util/libxmlconfig.a $m/c11/impl/libmesa_util_c11.a \
		$m/loader/libloader.a $m/vulkan/util/libvulkan_util.a -Wl,--end-group \
		-L/usr/lib/llvm-15/lib -lLLVM-15 -ldrm -ldl -lpthread'
