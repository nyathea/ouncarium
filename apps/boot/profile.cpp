// SPDX-License-Identifier: GPL-2.0-or-later
#include "profile.hpp"

#include "host/horizon/kernel_console.hpp"
#include "host/port/marks.hpp"

#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#include <switch.h>

namespace {

constexpr std::size_t most_samples = 700'000;
constexpr s64 between = 2'000'000;

std::uint64_t milliseconds()
{
	return armGetSystemTick() / (armGetSystemTickFreq() / 1000);
}

} // namespace

void Profile::start(unsigned cpus)
{
	if (running_)
		return;
	samples_.reserve(most_samples);
	cpus_ = cpus;
	started_ = milliseconds();
	running_ = pthread_create(&thread_, nullptr, [](void *self) -> void * {
		static_cast<Profile *>(self)->run();
		return nullptr;
	}, this) == 0;
}

void Profile::run()
{
	/* Above the guest CPUs, or it would have to wait for one of them to sleep. */
	(void)svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2B);
	while (!ending_.load(std::memory_order_relaxed) && samples_.size() + cpus_ < most_samples) {
		const auto now = static_cast<std::uint32_t>(milliseconds() - started_);
		++rounds_;
		took_ = now;
		for (unsigned cpu = 0; cpu < cpus_; ++cpu) {
			ouncarium::Running task{};
			if (ouncarium::cpu_sleeps(static_cast<int>(cpu)) ||
			    !ouncarium::cpu_runs(static_cast<int>(cpu), task))
				continue;
			Sample sample{.milliseconds = now, .thread = task.thread, .process = task.process,
				.cpu = static_cast<std::uint8_t>(cpu),
				.doing = static_cast<std::uint8_t>(
					ouncarium::marks[cpu].doing.load(std::memory_order_relaxed)),
				.nothing = 0, .name = {}};
			std::memcpy(sample.name, task.name, sizeof(sample.name));
			samples_.push_back(sample);
		}
		svcSleepThread(between);
	}
}

void Profile::stop()
{
	if (!running_)
		return;
	ending_ = true;
	pthread_join(thread_, nullptr);
	running_ = false;
}

std::string Profile::finish(const char *path)
{
	stop();
	if (samples_.empty())
		return {};
	const Head head{.magic = {'O', 'U', 'N', 'C', 'P', 'R', 'O', '3'},
		.sample_bytes = sizeof(Sample), .samples = samples_.size(),
		.rounds = rounds_, .milliseconds = took_};
	bool written = false;
	if (const int file = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666); file >= 0) {
		const auto put = [file](const void *data, std::size_t bytes) {
			return ::write(file, data, bytes) == static_cast<ssize_t>(bytes);
		};
		written = put(&head, sizeof(head)) && put(samples_.data(), samples_.size() * sizeof(Sample));
		written = fsync(file) == 0 && written;
		written = ::close(file) == 0 && written;
	}
	char text[100];
	std::snprintf(text, sizeof(text), "profile: %zu samples, %s\n", samples_.size(),
		written ? "written" : "not written");
	samples_ = {};
	return text;
}
