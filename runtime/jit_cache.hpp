// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>

namespace ouncarium {

/* Gives each of `executors` JIT executors the largest code cache that this
 * host's executable memory holds for all of them, and at most `most` bytes
 * including the cache's tables. Upstream's own default assumes far more memory
 * than the console has, and every run then fails. Call it before the first use
 * of the JIT; the process keeps the first answer. False without JIT memory. */
[[nodiscard]] bool fit_jit_cache(unsigned executors, std::size_t most) noexcept;

} // namespace ouncarium
