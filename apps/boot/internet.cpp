// SPDX-License-Identifier: GPL-2.0-or-later
#include "internet.hpp"

#include <arpa/inet.h>
#include <cstdio>

#include <switch.h>

namespace {

bool is_open = false, has_request = false;
Result why = 0;
NifmRequest request;

std::string text_of(ouncarium::network::Address address)
{
	char text[16];
	std::snprintf(text, sizeof(text), "%u.%u.%u.%u", address >> 24U, address >> 16U & 255U,
		address >> 8U & 255U, address & 255U);
	return text;
}

struct Settings final {
	ouncarium::network::Address own{}, router{}, names{};
};
Settings read_settings()
{
	u32 own = 0, mask = 0, router = 0, first = 0, second = 0;
	if (!is_open || R_FAILED(nifmGetCurrentIpConfigInfo(&own, &mask, &router, &first, &second)))
		return {};
	/* They come in the network's order. A router answers for names as a rule. */
	return {ntohl(own), ntohl(router), ntohl(first != 0 ? first : second != 0 ? second : router)};
}

} // namespace

bool open_internet()
{
	if (is_open)
		return true;
	/* Android has many connections at once, and each takes from this memory. */
	SocketInitConfig config = *socketGetDefaultInitConfig();
	config.tcp_tx_buf_max_size = 0x20000;
	config.sb_efficiency = 8;
	config.num_bsd_sessions = 4;
	why = socketInitialize(&config);
	if (R_FAILED(why))
		return false;
	why = nifmInitialize(NifmServiceType_User);
	if (R_FAILED(why)) {
		socketExit();
		return false;
	}
	/* Otherwise the system may let go of the network, because the game that this runs in
	 * place of does not use it. */
	if (R_SUCCEEDED(nifmCreateRequest(&request, true))) {
		has_request = true;
		(void)nifmRequestSubmit(&request);
	}
	is_open = true;
	return true;
}

void close_internet()
{
	if (!is_open)
		return;
	is_open = false;
	if (has_request) {
		(void)nifmRequestCancel(&request);
		nifmRequestClose(&request);
		has_request = false;
	}
	nifmExit();
	socketExit();
}

ouncarium::network::Outside find_outside()
{
	const Settings now = read_settings();
	NifmRequestState state = NifmRequestState_Invalid;
	/* Such as after airplane mode. */
	if (now.own == 0 && has_request && R_SUCCEEDED(nifmGetRequestState(&request, &state)) &&
	    state == NifmRequestState_Unknown1)
		(void)nifmRequestSubmit(&request);
	return {.names = now.names, .own = now.own};
}

std::string own_address()
{
	const auto own = read_settings().own;
	return own == 0 ? std::string{} : text_of(own);
}

std::string describe_internet()
{
	if (!is_open) {
		char text[64];
		std::snprintf(text, sizeof(text), "network: not usable (%#x)\n", why);
		return text;
	}
	const Settings now = read_settings();
	if (now.own == 0)
		return "network: the console is not connected\n";
	return "network: " + text_of(now.own) + ", router " + text_of(now.router) + ", names " +
		text_of(now.names) + "\n";
}
