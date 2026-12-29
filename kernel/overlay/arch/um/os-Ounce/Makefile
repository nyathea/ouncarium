# SPDX-License-Identifier: GPL-2.0
obj-y := compat.o disk.o file.o irq.o mem.o process.o signal.o smp.o time.o skas/

USER_OBJS := $(filter %.o,$(obj-y))
# The files that are compiled like the rest of the kernel.
obj-y += app_code.o lend.o logcat.o memory.o power.o tasks.o virtio.o

CFLAGS_process.o += -Wno-main

include $(srctree)/arch/um/scripts/Makefile.rules
