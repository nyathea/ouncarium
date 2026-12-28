// SPDX-License-Identifier: GPL-2.0-or-later
/* The commands of the video device, from Kernarium's kernel. The header names integers as
 * Linux's do, and differently from them. */
#pragma once

#define __u8 ouncarium_video_u8
#define __u32 ouncarium_video_u32
#define __u64 ouncarium_video_u64
#define __s32 ouncarium_video_s32
#define __s64 ouncarium_video_s64
#define __le16 ouncarium_video_le16
#define __le32 ouncarium_video_le32
#define __le64 ouncarium_video_le64
#include "virtio_video.h"
#undef __u8
#undef __u32
#undef __u64
#undef __s32
#undef __s64
#undef __le16
#undef __le32
#undef __le64
