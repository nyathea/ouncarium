// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

/* Android's files, which come from GitHub: the LineageOS that the Kernarium project builds
 * and publishes, and the code of its libraries for this program. */
struct AndroidFiles final {
	bool system, code;
	/* What has to be downloaded for those that are not there. */
	std::uint64_t missing_bytes;
};
[[nodiscard]] AndroidFiles find_android_files();

/* Gets those that are not there, on a thread of its own. */
class AndroidDownload final {
public:
	explicit AndroidDownload(std::function<void(const std::string &)> log);
	~AndroidDownload();
	AndroidDownload(const AndroidDownload &) = delete;
	AndroidDownload &operator=(const AndroidDownload &) = delete;

	struct Progress final {
		std::uint64_t done, all;
		bool finished;
	};
	[[nodiscard]] Progress progress() const
	{
		return {done_.load(std::memory_order_relaxed), all_, finished_.load(std::memory_order_acquire)};
	}
	void cancel() { cancel_.store(true, std::memory_order_relaxed); }
	/* What there is to say when it is finished. */
	[[nodiscard]] std::string result() const { return result_; }

private:
	std::string get_system();
	std::string get_code();

	const std::function<void(const std::string &)> log_;
	const std::uint64_t all_;
	std::atomic<std::uint64_t> done_{};
	std::atomic<bool> cancel_{}, finished_{};
	std::string result_;
	std::thread thread_;
};
