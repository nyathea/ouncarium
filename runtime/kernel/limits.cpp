// SPDX-License-Identifier: GPL-2.0-or-later
/* What upstream asks the host about processors and memory. Its limits are
 * those of an iOS process; a host here gives the guest a fixed budget. */
#include "platform/host_environment.hpp"
#include "platform/host_topology.hpp"
#include "uml_ounce_host.h"

namespace uml::platform {

unsigned online_processor_count() noexcept
{
	return static_cast<unsigned>(ounce_cpu_count());
}

std::uint64_t memory_planning_limit_bytes(bool) noexcept
{
	return 0;
}

void set_configured_process_memory_limit(std::size_t) noexcept
{
}

} // namespace uml::platform
