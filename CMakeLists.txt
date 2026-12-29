# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.25)
project(ouncarium LANGUAGES C CXX ASM)

# The day of the build: 20261228.0 for a release, 20261228-test1 before it.
set(OUNCARIUM_VERSION 20261229-test7)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
if(NOT OUNCARIUM_HOST MATCHES "^(linux|horizon)$")
    message(FATAL_ERROR "configure with one of the toolchain files in cmake/")
endif()

# No path of the computer that builds this gets into the program.
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-ffile-prefix-map=${PROJECT_SOURCE_DIR}/=>)

set(KERNARIUM ${PROJECT_SOURCE_DIR}/build/kernarium CACHE PATH "Prepared Kernarium tree (tools/sources.sh)")
if(NOT EXISTS ${KERNARIUM}/darwin/cpu/engine.hpp)
    message(FATAL_ERROR "no Kernarium sources in ${KERNARIUM}: run build.sh")
endif()
set(MESA ${PROJECT_SOURCE_DIR}/build/mesa)
set(D ${KERNARIUM}/darwin)
set(A ${D}/cpu/arm64)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# --- generated sources ------------------------------------------------------

set(GEN ${CMAKE_BINARY_DIR}/gen)
if(OUNCARIUM_HOST STREQUAL "horizon")
    set(HOST_COUNTER cntpct_el0)
else()
    set(HOST_COUNTER cntvct_el0)
endif()
set(ELF ${GEN}/elf)
file(GLOB_RECURSE _asm_inputs CONFIGURE_DEPENDS ${D}/cpu/*.S ${D}/cpu/*.inc ${D}/cpu/*.h)
file(GLOB _gadget_generators CONFIGURE_DEPENDS ${A}/gadgets/engine/*.py)
set(_converted
    ${ELF}/cpu/arm64/gadgets/engine.S
    ${ELF}/cpu/arm64/native_environment.S
    ${ELF}/cpu/arm64/jit/jit_tlb_translate.S
    ${ELF}/cpu/arm64/jit/jit_a32_cold.S
    ${ELF}/cpu/arm64/jit/jit_a32_frame.S
    ${ELF}/cpu/arm64/jit/jit_sme_transition.S
    ${ELF}/cpu/arm64/jit/v2/v2_trampolines.S
)
add_custom_command(
    OUTPUT ${_converted} ${GEN}/streaming_forms.hpp ${GEN}/a32_forms.hpp
    COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}/macho
    COMMAND
        ${Python3_EXECUTABLE} -B ${A}/gadgets/engine/generate_streaming.py
        --loader ${KERNARIUM}/tools/arm64-tests/sme_encoding_table.py
        --table ${A}/detail/sme_encodings.hpp
        --assembly ${GEN}/macho/streaming_generated.inc
        --memory-assembly ${GEN}/macho/streaming_memory.inc
        --header ${GEN}/streaming_forms.hpp
    COMMAND
        ${Python3_EXECUTABLE} -B ${A}/gadgets/engine/generate_a32.py
        --table ${A}/aarch32/a32_encodings.hpp
        --assembly ${GEN}/macho/a32_generated.inc
        --header ${GEN}/a32_forms.hpp
    COMMAND
        ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tools/elfize.py ${D}/cpu ${ELF}/cpu --counter ${HOST_COUNTER}
        --extra ${GEN}/macho/streaming_generated.inc ${ELF}/generated/streaming_generated.inc
        --extra ${GEN}/macho/streaming_memory.inc ${ELF}/generated/streaming_memory.inc
        --extra ${GEN}/macho/a32_generated.inc ${ELF}/generated/a32_generated.inc
    COMMAND ${CMAKE_COMMAND} -E touch ${_converted}
    DEPENDS ${_asm_inputs} ${_gadget_generators} ${PROJECT_SOURCE_DIR}/tools/elfize.py
    COMMENT "Generating the gadget sources and converting them to ELF"
    VERBATIM
)

# --- configuration shared with upstream -------------------------------------

add_library(engine_config INTERFACE)
target_compile_definitions(engine_config INTERFACE
    DARWIN_UML_X86_64_GUEST=0
    DARWIN_UML_X86_64_USERSPACE_ONLY=0
    DARWIN_UML_X86_64_JIT=0
    DARWIN_UML_GUEST_PAGE_SIZE=4096
    DARWIN_UML_GUEST_PAGE_SHIFT=12
    DARWIN_UML_GUEST_ADDRESS_LIMIT=0x0000800000000000ULL
    DARWIN_UML_NATIVE_ADDRESS_START=0x0000000c00000000ULL
    DARWIN_UML_NATIVE_ADDRESS_END=0x0000000f80000000ULL
    DARWIN_UML_NATIVE_LINK_ADDRESS=0x0000000c00000000ULL
    DARWIN_UML_NATIVE_ADDRESS_CEILING=0x0000000f80000000ULL
    DARWIN_UML_MACOS_NATIVE_ADDRESS=0x0000600000000000ULL
    DARWIN_UML_NATIVE_HIGH_PLACEMENT=0
    DARWIN_UML_NATIVE_AUXILIARY_MINIMUM=0x0000000040000000ULL
    DARWIN_UML_NATIVE_AUXILIARY_MAXIMUM=0x0000000100000000ULL
    DARWIN_UML_NATIVE_VHOST_USER_SHMEM_RESERVATION=0x0000000040008000ULL
    DARWIN_UML_NATIVE_STUB_PAGES=3
    DARWIN_UML_SIGRETURN_TRAMPOLINE=0x00007fffffffff00ULL
    DARWIN_UML_SIGNED_KERNEL_CARRIER=0
    # Android's libraries, translated ahead of time (host/port/ahead_code.hpp).
    UML_AOT=1
    UML_AOT_GADGETS_ONLY=1
    UML_AOT_CATCHES_ILLEGAL=0
    UML_AOT_DIAGNOSTICS=0
    UML_GADGET_CACHE_CENSUS=0
    UML_GADGET_CACHE_SLOTS=262144
    UML_GADGET_BLOCK_INSTRUCTIONS=64
    # Upstream has 8. Android goes round among many more processes.
    UML_GADGET_RESIDENT_GENERATIONS=32
    UML_GADGET_EXECUTION_HISTOGRAM=0
    UML_JIT_RUNTIME_DIAGNOSTICS=0
    UML_JIT_MEASUREMENT=0
    UML_MEMORY_ALLOCATION_TESTING=0
    UML_MEMORY_COUNT_AUDIT=0
    UML_MEMORY_HAS_NATIVE_VM=0
    UML_WIRE_ANONYMOUS_GUEST_RAM=0
)
# Horizon commits what is reserved, so the metadata heap grows by segments (patch 0010)
# up to a real limit, and the tests on Linux have to do with the same.
target_compile_definitions(engine_config INTERFACE "UML_HEAP_REGION_BYTES=(std::size_t{512}<<20)"
    "UML_HEAP_SEGMENT_BYTES=8388608")
if(OUNCARIUM_HOST STREQUAL "horizon")
    target_include_directories(engine_config BEFORE INTERFACE host/horizon/include)
endif()
target_include_directories(engine_config INTERFACE host/compat/include ${D} ${D}/include ${PROJECT_SOURCE_DIR})
# -fsigned-char: upstream is developed where char is signed.
target_compile_options(engine_config INTERFACE
    $<$<COMPILE_LANGUAGE:C,CXX>:-fsigned-char>
    "SHELL:$<$<COMPILE_LANGUAGE:C,CXX>:-include ounce_darwin_compat.h>"
    $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wno-unused-command-line-argument>)

# --- assembly ---------------------------------------------------------------

# An object from a converted upstream .S file (tools/assemble.py).
if(DEFINED ENV{DEVKITPRO})
    set(BINUTILS $ENV{DEVKITPRO}/devkitA64/bin/aarch64-none-elf-)
else()
    set(BINUTILS /opt/devkitpro/devkitA64/bin/aarch64-none-elf-)
endif()
function(engine_assembly TARGET)
    foreach(_source IN LISTS ARGN)
        get_filename_component(_name ${_source} NAME_WE)
        set(_object ${CMAKE_BINARY_DIR}/asm/${_name}.o)
        separate_arguments(_flags UNIX_COMMAND "${CMAKE_ASM_FLAGS}")
        add_custom_command(
            OUTPUT ${_object}
            COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/asm
            COMMAND
                ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tools/assemble.py --binutils ${BINUTILS}
                -o ${_object} -- ${CMAKE_ASM_COMPILER}
                --target=${CMAKE_ASM_COMPILER_TARGET} ${_flags}
                "-D$<JOIN:$<TARGET_PROPERTY:engine_config,INTERFACE_COMPILE_DEFINITIONS>,;-D>"
                -I${D} -I${D}/include -I${ELF}/generated ${_source}
            DEPENDS ${_source} ${PROJECT_SOURCE_DIR}/tools/assemble.py
            COMMAND_EXPAND_LISTS
            VERBATIM
        )
        target_sources(${TARGET} PRIVATE ${_object})
        set_source_files_properties(${_object} PROPERTIES EXTERNAL_OBJECT ON GENERATED ON)
    endforeach()
endfunction()

# --- memory -----------------------------------------------------------------

add_library(engine_memory STATIC
    ${D}/memory/domain_heap.cpp
    ${D}/memory/guest_ram_commitment.cpp
    ${D}/memory/static_guest_memory.cpp
    ${D}/memory/mmu/address_layout.cpp
    ${D}/memory/mmu/address_space.cpp
    ${D}/memory/mmu/code_holders.cpp
    ${D}/memory/mmu/execution_gate.cpp
    ${D}/memory/mmu/mapped_backing.cpp
    host/port/shared_backing.cpp
)
target_link_libraries(engine_memory PUBLIC engine_config)

# --- cpu --------------------------------------------------------------------

file(GLOB _aarch32 CONFIGURE_DEPENDS ${A}/aarch32/*.cpp)
file(GLOB _a32_builders CONFIGURE_DEPENDS ${A}/gadgets/a32/*.cpp)
add_library(engine_cpu STATIC
    ${A}/code_synchronization.cpp
    ${A}/detail/sm0_spill.cpp
    ${A}/floating_exception.cpp
    ${A}/fp_environment.cpp
    ${A}/memory_transfer.cpp
    ${A}/tlb.cpp
    ${_aarch32}
    ${A}/gadgets/afp_twin.cpp
    ${A}/gadgets/gadget_memory_selection.cpp
    ${A}/gadgets/gadget_scalar_selection.cpp
    ${A}/gadgets/gadget_simd_selection.cpp
    ${A}/gadgets/execution_histogram.cpp
    ${A}/gadgets/executor.cpp
    ${A}/gadgets/scalar_forwarding.cpp
    ${A}/gadgets/program_builder.cpp
    ${A}/gadgets/program_execution.cpp
    ${A}/gadgets/software_helpers.cpp
    ${A}/gadgets/software_floating_helpers.cpp
    ${A}/gadgets/software_crypto_helpers.cpp
    ${A}/gadgets/complex_memory_helpers.cpp
    ${A}/gadgets/program_builder_sme.cpp
    ${A}/gadgets/program_builder_streaming.cpp
    ${A}/gadgets/sme_helpers.cpp
    ${_a32_builders}
    ${A}/gadgets/engine_adapter.cpp
    ${A}/aot/aot_cross_access.cpp
    ${A}/aot/aot_runtime.cpp
    host/port/ahead_code.cpp
    host/${OUNCARIUM_HOST}/ahead_memory.cpp
    ${GEN}/streaming_forms.hpp
    ${GEN}/a32_forms.hpp
    host/port/guest_sampler.cpp
)
target_include_directories(engine_cpu PRIVATE ${GEN})
engine_assembly(engine_cpu
    ${ELF}/cpu/arm64/native_environment.S
    ${ELF}/cpu/arm64/gadgets/engine.S
)
target_link_libraries(engine_cpu PUBLIC engine_memory)

# --- jit --------------------------------------------------------------------

file(GLOB _jit_v2 CONFIGURE_DEPENDS ${A}/jit/v2/*.cpp)
file(GLOB _jit_a32 CONFIGURE_DEPENDS ${A}/jit/a32/*.cpp)
add_library(engine_jit STATIC
    ${A}/jit/jit_arena.cpp
    ${A}/jit/jit_compiler_families.cpp
    ${A}/jit/jit_compiler_simd_arithmetic.cpp
    ${A}/jit/jit_emitter.cpp
    ${_jit_v2}
    ${_jit_a32}
    ${A}/jit/jit_cache_geometry.cpp
    ${A}/jit/jit_executor_a32.cpp
    ${A}/jit/jit_executor_cache.cpp
    ${A}/jit/jit_executor_execution.cpp
    ${A}/jit/jit_executor_lifecycle.cpp
    ${A}/jit/jit_executor_pool.cpp
    ${A}/jit/jit_executor_linking.cpp
    ${A}/jit/jit_executor_v2.cpp
    ${A}/jit/jit_linking.cpp
    ${A}/jit/jit_memory_preparation.cpp
    ${A}/jit/jit_publication_state.cpp
    ${A}/jit/jit_semantic_atomic.cpp
    ${A}/jit/jit_semantic_classes.cpp
    ${A}/jit/jit_semantic_load_store.cpp
    ${A}/jit/jit_semantic_memory.cpp
    ${A}/jit/jit_semantic_reservation.cpp
    ${A}/jit/jit_semantic_sme.cpp
    host/port/tiered_engine.cpp
    host/port/code_publisher.cpp
    ${D}/cpu/engine_factory.cpp
    host/${OUNCARIUM_HOST}/executable_memory.cpp
)
engine_assembly(engine_jit
    ${ELF}/cpu/arm64/jit/jit_tlb_translate.S
    ${ELF}/cpu/arm64/jit/jit_a32_cold.S
    ${ELF}/cpu/arm64/jit/jit_a32_frame.S
    ${ELF}/cpu/arm64/jit/jit_sme_transition.S
    ${ELF}/cpu/arm64/jit/v2/v2_trampolines.S
)
target_link_libraries(engine_jit PUBLIC engine_cpu)

# --- host -------------------------------------------------------------------

file(GLOB _host_sources CONFIGURE_DEPENDS host/${OUNCARIUM_HOST}/host*.c host/${OUNCARIUM_HOST}/host*.cpp)
if(OUNCARIUM_HOST STREQUAL "horizon")
    list(APPEND _host_sources host/horizon/kernel_files.cpp)
endif()
add_library(engine_host STATIC host/port/host_cpu.cpp host/port/clock.cpp ${_host_sources})
target_link_libraries(engine_host PUBLIC engine_config)

# --- code of apps made ahead of time ------------------------------------------

add_custom_command(
    OUTPUT ${GEN}/convert/a64_table.inc
    COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}/convert
    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tools/make-a64-table.py
        ${KERNARIUM} ${GEN}/convert/a64_table.inc
    DEPENDS ${PROJECT_SOURCE_DIR}/tools/make-a64-table.py
    COMMENT "Generating the table of arm64's instructions"
)
add_library(convert STATIC
    convert/assembler.cpp convert/decode.cpp convert/library.cpp convert/plan.cpp
    convert/unit.cpp ${GEN}/convert/a64_table.inc
)
target_include_directories(convert PUBLIC ${PROJECT_SOURCE_DIR} PRIVATE ${GEN}/convert)
target_link_libraries(convert PUBLIC engine_host)
# decode.cpp has the compiler sort that table.
set_source_files_properties(convert/decode.cpp PROPERTIES COMPILE_OPTIONS
    "$<IF:$<CXX_COMPILER_ID:GNU>,-fconstexpr-ops-limit=1000000000,-fconstexpr-steps=200000000>")

# --- the program around the kernel ------------------------------------------

set(KERNEL_ABI ${PROJECT_SOURCE_DIR}/kernel/overlay/arch/um/os-Ounce)
target_include_directories(engine_host PUBLIC ${KERNEL_ABI}/host)
add_library(kernel_runtime STATIC
    runtime/adb/key.cpp
    runtime/adb/shell.cpp
    runtime/devices/battery.cpp runtime/devices/sound.cpp
    runtime/devices/gpu.cpp
    runtime/devices/network.cpp
    runtime/network/router.cpp
    runtime/devices/socket.cpp
    runtime/devices/touchscreen.cpp
    runtime/devices/video.cpp
    runtime/devices/virtio.cpp
    runtime/graphics/blank.cpp
    runtime/graphics/check.cpp
    runtime/jit_cache.cpp
    runtime/kernel/beat.cpp
    runtime/kernel/image.cpp
    runtime/kernel/limits.cpp
    runtime/kernel/run.cpp
    runtime/kernel/lending.cpp
    runtime/kernel/memory_use.cpp
    runtime/kernel/app_code.cpp
    runtime/kernel/window.cpp
    runtime/video/headers.cpp
    runtime/video/worker.cpp
    ${D}/platform/apple/h264_stream.cpp
    ${D}/platform/apple/hevc_stream.cpp
    ${D}/platform/apple/vp9_stream.cpp
    ${D}/memory/mmu/static_api.cpp
    ${D}/platform/run_routing.cpp
    ${D}/runtime/context.cpp
    ${D}/runtime/guest_selector.cpp
    ${D}/runtime/static_guest.cpp
)
target_compile_definitions(kernel_runtime PRIVATE UML_DEFAULT_EXECUTION_ENGINE_JIT=0 UML_RUN_ROUTING_TESTING=0)
# Mesa's description of the commands that its Virgl driver sends.
target_include_directories(kernel_runtime PRIVATE
    ${D}/device/vhost_user ${MESA}/src/src/virtio/virtio-gpu)
# What the input devices' description takes from Kernarium's kernel.
target_include_directories(kernel_runtime PUBLIC ${KERNARIUM}/kernel/common/input
    ${KERNARIUM}/kernel/common/video)
target_link_libraries(kernel_runtime PUBLIC engine_jit engine_host convert)

# What draws the guest's picture, on Mesa's drivers (tools/build-mesa.sh).
if(NOT EXISTS ${MESA}/${OUNCARIUM_HOST}/compile_commands.json)
    message(FATAL_ERROR "no Mesa for this host: run tools/build-mesa.sh ${OUNCARIUM_HOST}")
endif()
execute_process(
    COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tools/mesa-flags.py ${MESA} ${OUNCARIUM_HOST}
    OUTPUT_VARIABLE _mesa_flags COMMAND_ERROR_IS_FATAL ANY OUTPUT_STRIP_TRAILING_WHITESPACE
)
string(REPLACE "\n" ";" _mesa_flags "${_mesa_flags}")
# The formats that both Virgl and Mesa's drivers know, with their names in each.
file(STRINGS ${MESA}/src/src/gallium/drivers/virgl/virgl_encode.c _formats REGEX "^ *CONV_FORMAT\\(")
list(TRANSFORM _formats REPLACE "^ *CONV_FORMAT" "FORMAT")
list(JOIN _formats "\n" _formats)
file(CONFIGURE OUTPUT ${GEN}/graphics/virgl_formats.inc CONTENT "@_formats@\n" @ONLY)
add_library(graphics STATIC
    runtime/graphics/composer.cpp
    runtime/graphics/context.cpp
    runtime/graphics/planes.cpp
    runtime/graphics/screen_${OUNCARIUM_HOST}.cpp
    runtime/graphics/virgl.cpp
    runtime/graphics/virgl_capabilities.cpp
)
target_include_directories(graphics PRIVATE ${PROJECT_SOURCE_DIR} ${GEN}/graphics ${KERNEL_ABI}/host)
target_compile_options(graphics PRIVATE ${_mesa_flags} -Wall -Wextra)

# The guest's Vulkan programs, with virglrenderer's receiver (tools/build-venus.sh).
set(VENUS ${PROJECT_SOURCE_DIR}/build/venus)
if(NOT EXISTS ${VENUS}/${OUNCARIUM_HOST}/libvenus.a)
    message(FATAL_ERROR "no Venus for this host: run tools/build-venus.sh ${OUNCARIUM_HOST}")
endif()
add_library(venus STATIC runtime/venus/borrow_${OUNCARIUM_HOST}.cpp runtime/venus/borrow_check.cpp runtime/venus/door.cpp runtime/venus/memory.cpp runtime/venus/receiver.cpp)
if(OUNCARIUM_HOST STREQUAL horizon)
    target_sources(venus PRIVATE runtime/venus/room_horizon.cpp)
endif()
target_include_directories(venus PRIVATE ${PROJECT_SOURCE_DIR})
target_include_directories(venus SYSTEM PRIVATE ${VENUS}/vulkan-headers/include)
target_compile_options(venus PRIVATE -Wall -Wextra)
target_link_libraries(venus PRIVATE kernel_runtime)

if(OUNCARIUM_HOST STREQUAL "linux")
    add_library(boot_main OBJECT apps/linux/boot.cpp)
    target_link_libraries(boot_main PUBLIC kernel_runtime)
endif()

# --- the console's program ---------------------------------------------------

if(OUNCARIUM_HOST STREQUAL "horizon")
    set(LIBOUNCE ${DEVKITPRO}/libounce)
    set(PROGRAM ${CMAKE_BINARY_DIR}/ouncarium)

    # What decodes the guest's videos, with FFmpeg (tools/build-ffmpeg.sh).
    set(FFMPEG ${PROJECT_SOURCE_DIR}/build/ffmpeg/horizon/out)
    add_library(video STATIC runtime/video/check.cpp runtime/video/software.cpp runtime/video/decoder_horizon.cpp)
    target_include_directories(video SYSTEM PRIVATE ${FFMPEG}/include)
    target_link_libraries(video PUBLIC kernel_runtime)

    # A terminal and its picture; without anything of a host's.
    add_library(terminal STATIC
        runtime/terminal/meters.cpp
        runtime/terminal/screen.cpp
        runtime/terminal/terminal.cpp
    )
    target_include_directories(terminal PUBLIC ${PROJECT_SOURCE_DIR})
    target_compile_options(terminal PRIVATE -Wall -Wextra)

    # Zink, and OunceVK below it, which tools/build-mesa.sh gets.
    set(_archives ${MESA}/ouncevk/lib/libouncevk.a)
    foreach(_archive
        gallium/drivers/zink/libzink.a gallium/auxiliary/libgallium.a gallium/winsys/sw/null/libws_null.a
        compiler/nir/libnir.a compiler/libcompiler.a compiler/spirv/libvtn.a util/libmesa_util.a
        util/libmesa_util_simd.a util/blake3/libblake3.a util/libxmlconfig.a c11/impl/libmesa_util_c11.a
        vulkan/util/libvulkan_util.a
    )
        list(APPEND _archives ${MESA}/horizon/src/${_archive})
    endforeach()
    list(APPEND _archives ${VENUS}/horizon/libvenus.a ${FFMPEG}/lib/libavcodec.a ${FFMPEG}/lib/libavutil.a)

    # The files that the program brings: the kernel, and two short videos for its test.
    set(_kernel ${PROJECT_SOURCE_DIR}/build/kernel/vmlinux)
    set(_files ${CMAKE_BINARY_DIR}/romfs)
    set(_clips ${PROJECT_SOURCE_DIR}/runtime/video/clips/h264.clip ${PROJECT_SOURCE_DIR}/runtime/video/clips/vp9.clip
        ${PROJECT_SOURCE_DIR}/apps/boot/certificates.pem)
    add_custom_command(
        OUTPUT ${_files}/vmlinux
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tools/check_svc.py ${_kernel}
        COMMAND ${CMAKE_COMMAND} -E rm -rf ${_files}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_files}
        COMMAND ${CMAKE_COMMAND} -E copy ${_clips} ${_files}
        COMMAND ${BINUTILS}strip -o ${_files}/vmlinux ${_kernel}
        DEPENDS ${_kernel} ${_clips} tools/check_svc.py
        VERBATIM
    )

    # What unpacks a download. It is Linux's.
    add_library(xz STATIC third_party/xz/xz_crc32.c third_party/xz/xz_dec_lzma2.c third_party/xz/xz_dec_stream.c)

    add_library(boot OBJECT
        apps/boot/android.cpp
        apps/boot/battery.cpp
        apps/boot/clocks.cpp
        apps/boot/console_check.cpp
        apps/boot/disk.cpp
        apps/boot/display.cpp
        apps/boot/fetch.cpp
        apps/boot/internet.cpp
        apps/boot/main.cpp
        apps/boot/menu.cpp
        apps/boot/overlay.cpp
        apps/boot/partitions.cpp
        apps/boot/profile.cpp
        apps/boot/programs.cpp
        apps/boot/speaker.cpp
        apps/boot/speed.cpp
        apps/boot/touches.cpp
        apps/boot/unpack.cpp
    )
    target_link_libraries(boot PUBLIC kernel_runtime terminal)
    set_property(SOURCE apps/boot/main.cpp APPEND PROPERTY COMPILE_DEFINITIONS "OUNCARIUM_VERSION=\"${OUNCARIUM_VERSION}\"")

    # GCC, as for the library: Clang's thread-local variables are not there yet when a thread
    # first allocates.
    set(_heap ${CMAKE_BINARY_DIR}/heap.o)
    set(_nx ${PROJECT_SOURCE_DIR}/build/libounce/nx)
    add_custom_command(
        OUTPUT ${_heap}
        COMMAND
            ${DEVKITA64}/bin/aarch64-none-elf-gcc -mcpu=cortex-a78c+crypto -mtp=soft -fPIC -ftls-model=local-exec -O2
            -DNDEBUG -D__SWITCH__ -D__SWITCH2__ -DLIBNX_NO_DEPRECATION -ffunction-sections -fdata-sections -Wall
            -I${_nx} -I${_nx}/source -I${_nx}/include -I${_nx}/external/bsd/include
            -I${_nx}/external/mimalloc/include -iquote ${_nx}/include/switch
            -c ${PROJECT_SOURCE_DIR}/host/horizon/heap.c -o ${_heap}
        COMMAND ${DEVKITA64}/bin/aarch64-none-elf-objcopy --wildcard --localize-symbol=mi_* --localize-symbol=_mi_*
            --localize-symbol=__mi_* ${_heap}
        DEPENDS host/horizon/heap.c ${_nx}/source/switch2/malloc/malloc.c ${_nx}/external/mimalloc/src/bitmap.c
        VERBATIM
    )

    set(_libraries xz graphics venus video kernel_runtime convert terminal engine_jit engine_cpu engine_memory engine_host)
    list(TRANSFORM _libraries REPLACE "(.+)" "$<TARGET_FILE:\\1>" OUTPUT_VARIABLE _library_files)
    add_custom_command(
        OUTPUT ${PROGRAM}.nro
        COMMAND
            ${DEVKITA64}/bin/aarch64-none-elf-g++ -specs=${LIBOUNCE}/switch.specs
            -mcpu=cortex-a78c+crypto -mtp=soft -fPIE -Wl,-Map,${PROGRAM}.map
            -Wl,--wrap=pthread_create -Wl,--wrap=fcntl -Wl,--wrap=abort
            -Wl,--wrap=vi2PresentLayer -Wl,--wrap=gsvSyncReadCounter -Wl,--no-warn-rwx-segments
            $<TARGET_OBJECTS:boot> ${_heap} -Wl,--start-group ${_library_files} ${_archives} -Wl,--end-group
            -L${DEVKITPRO}/portlibs/switch2/lib -L${DEVKITPRO}/portlibs/switch/lib -L${LIBOUNCE}/lib
            -lcurl -lz -lkaihen -lnx -o ${PROGRAM}.elf
        COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tools/check_svc.py ${PROGRAM}.elf
        COMMAND ${DEVKITPRO}/tools/bin/nacptool --create "Ouncarium" "Ouncarium" ${OUNCARIUM_VERSION} ${PROGRAM}.nacp
        COMMAND
            ${DEVKITPRO}/tools/bin/elf2nro ${PROGRAM}.elf ${PROGRAM}.nro --icon=${PROJECT_SOURCE_DIR}/apps/boot/icon.jpg
            --nacp=${PROGRAM}.nacp --romfsdir=${_files}
        DEPENDS boot ${_heap} ${_libraries} ${_archives} $<TARGET_OBJECTS:boot> ${_files}/vmlinux apps/boot/icon.jpg tools/check_svc.py
        COMMAND_EXPAND_LISTS
        VERBATIM
    )
    add_custom_target(program ALL DEPENDS ${PROGRAM}.nro)
endif()
