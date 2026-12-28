// SPDX-License-Identifier: GPL-2.0-or-later
/* Upstream's sampler suspends threads and reads their registers through Mach.
 * It is a diagnostic; registering returns null, which its callers take as
 * "sampling is off". */
#include "cpu/arm64/gadgets/guest_sampler.hpp"

namespace uml::cpu::arm64::gadgets::diagnostics {

GuestSamplingSlot *guest_sampling_register(const SampledExecutor &) noexcept
{
	return nullptr;
}
void guest_sampling_enter(GuestSamplingSlot &) noexcept {}
void guest_sampling_leave(GuestSamplingSlot &) noexcept {}
void guest_sampling_thread(GuestSamplingSlot &, const std::uint64_t *) noexcept {}
void guest_sampling_unregister(GuestSamplingSlot &) noexcept {}

} // namespace uml::cpu::arm64::gadgets::diagnostics
