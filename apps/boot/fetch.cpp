// SPDX-License-Identifier: GPL-2.0-or-later
#include "fetch.hpp"

#include <cstdint>
#include <cstdio>

#include <curl/curl.h>
#include <switch.h>

namespace {

struct Transfer final {
	Fetch &fetch;
	std::uint64_t done{};
	bool refused{};
};

std::size_t receive(char *data, std::size_t, std::size_t bytes, void *user)
{
	auto &transfer = *static_cast<Transfer *>(user);
	if (transfer.fetch.cancel.load(std::memory_order_relaxed))
		return 0;
	if (!transfer.fetch.sink(reinterpret_cast<const unsigned char *>(data), bytes)) {
		transfer.refused = true;
		return 0;
	}
	transfer.done += bytes;
	return bytes;
}

/* Is called without data too. */
int look(void *user, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
	return static_cast<Transfer *>(user)->fetch.cancel.load(std::memory_order_relaxed) ? 1 : 0;
}

/* It has a session with the console's TLS service while it is there. */
struct Library final {
	Library() { curl_global_init(CURL_GLOBAL_DEFAULT); }
	~Library() { curl_global_cleanup(); }
};

/* One that breaks is tried again so many times, if nothing comes in between. */
constexpr int most_failures = 10;

} // namespace

Fetch::End Fetch::run()
{
	const Library library;
	Transfer transfer{*this};
	/* The authorities that GitHub's certificates come from (ISRG, Sectigo, USERTrust, DigiCert),
	 * then those that the console knows. The server is checked with either. */
	const char *certificates = "romfs:/certificates.pem";
	for (int failures = 0; failures < most_failures;) {
		CURL *const curl = curl_easy_init();
		if (curl == nullptr)
			return End::failed;
		const auto before = transfer.done;
		char trouble[CURL_ERROR_SIZE] = "";
		curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
		curl_easy_setopt(curl, CURLOPT_USERAGENT, "Ouncarium");
		curl_easy_setopt(curl, CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
		curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
		curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
		curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
		curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
		curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
		curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
		curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
		curl_easy_setopt(curl, CURLOPT_CAINFO, certificates);
		curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
		curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1000L);
		curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 20L);
		curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 256L << 10);
		curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, trouble);
		curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
		curl_easy_setopt(curl, CURLOPT_WRITEDATA, &transfer);
		curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
		curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, look);
		curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &transfer);
		if (transfer.done > 0)
			curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE,
				static_cast<curl_off_t>(transfer.done));
		const CURLcode result = curl_easy_perform(curl);
		long status = 0;
		curl_off_t speed = 0;
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
		curl_easy_getinfo(curl, CURLINFO_SPEED_DOWNLOAD_T, &speed);
		curl_easy_cleanup(curl);

		char text[400];
		std::snprintf(text, sizeof(text), "download: %s%s%s, HTTP %ld, %llu bytes so far, %lld KB/s\n",
			curl_easy_strerror(result), trouble[0] != 0 ? ": " : "", trouble, status,
			static_cast<unsigned long long>(transfer.done), static_cast<long long>(speed / 1000));
		log(text);
		if (result == CURLE_OK)
			return End::whole;
		if (transfer.refused || cancel.load(std::memory_order_relaxed))
			return End::refused;
		if (status == 404)
			return End::missing;
		if (certificates != nullptr && (result == CURLE_PEER_FAILED_VERIFICATION ||
				result == CURLE_SSL_CACERT_BADFILE || result == CURLE_SSL_CONNECT_ERROR)) {
			certificates = nullptr;
			continue;
		}
		failures = transfer.done - before > 1'000'000 ? 1 : failures + 1;
		for (int tenth = 0; tenth < 30 && !cancel.load(std::memory_order_relaxed); ++tenth)
			svcSleepThread(100'000'000);
	}
	return End::failed;
}
