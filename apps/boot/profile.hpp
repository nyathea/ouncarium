// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <pthread.h>
#include <string>
#include <vector>

#include <atomic>

/* What the guest CPUs are busy with, and for which task, 500 times per second. It reads what
 * they say about themselves (host/port/marks.hpp). tools/profile.py reads the file. */
class Profile final {
public:
	void start(unsigned cpus);
	/* It reads the kernel's memory, so this comes before that goes. */
	void stop();
	/* Writes the file after stop(). Returns a line for the log. */
	std::string finish(const char *path);
	~Profile() { stop(); }

	struct Sample final {
		std::uint32_t milliseconds;
		std::uint32_t thread;
		std::uint32_t process;
		std::uint8_t cpu;
		std::uint8_t doing;
		std::uint16_t nothing;
		char name[16];
	};
	struct Head final {
		char magic[8];
		std::uint64_t sample_bytes;
		std::uint64_t samples;
		std::uint64_t rounds; /* with nothing to note in some of them */
		std::uint64_t milliseconds;
	};

private:
	void run();

	std::vector<Sample> samples_;
	std::atomic<bool> ending_{};
	std::uint64_t started_{};
	std::uint64_t rounds_{};
	std::uint32_t took_{};
	pthread_t thread_{};
	unsigned cpus_{};
	bool running_{};
};
