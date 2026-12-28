// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

#include <switch.h>

namespace ouncarium {

/* The last step of setting up JIT memory and its result, for reports. */
struct JitStatus final {
	const char *stage;
	Result result;
};

[[nodiscard]] JitStatus jit_status() noexcept;

/* The requests to kaiHEN's loader that translated code has cost so far. */
struct JitRequests final {
	std::uint64_t count;
	std::uint64_t bytes;
	/* Pieces of code, and links between them. */
	std::uint64_t ranges;
	/* From sending to the answer, all requests together. */
	std::uint64_t ticks;
};

[[nodiscard]] JitRequests jit_requests() noexcept;

} // namespace ouncarium
