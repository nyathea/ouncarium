// SPDX-License-Identifier: GPL-2.0-or-later
#include "app_code.hpp"

#include "host/horizon/kernel_console.hpp"
#include "host/port/ahead_code.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <utility>

#include <switch.h>

namespace {

constexpr s64 between = 50'000'000;
constexpr std::size_t name_length = 15;

/* The names in a folder, in order. */
std::vector<std::string> names_in(const std::string &folder)
{
	std::vector<std::string> names;
	DIR *const directory = opendir(folder.c_str());
	if (directory == nullptr)
		return names;
	while (const dirent *const entry = readdir(directory))
		if (entry->d_name[0] != '.')
			names.emplace_back(entry->d_name);
	closedir(directory);
	std::sort(names.begin(), names.end());
	return names;
}

} // namespace

void AppCode::start(const char *folder, unsigned cpus,
	std::function<void(std::string_view)> tell)
{
	if (running_)
		return;
	apps_.clear();
	for (const auto &package : names_in(folder)) {
		const std::string inside = std::string{folder} + "/" + package;
		App app{.package = package,
			.task = package.substr(package.size() - std::min(package.size(), name_length)),
			.files = {}};
		for (const auto &name : names_in(inside))
			if (name.ends_with(".bin"))
				app.files.push_back(inside + "/" + name);
		if (!app.files.empty())
			apps_.push_back(std::move(app));
	}
	if (apps_.empty())
		return;
	cpus_ = cpus;
	tell_ = std::move(tell);
	ending_ = false;
	pthread_attr_t attributes;
	pthread_attr_init(&attributes);
	pthread_attr_setstacksize(&attributes, 128 << 10);
	running_ = pthread_create(&thread_, &attributes, [](void *self) -> void * {
		static_cast<AppCode *>(self)->run();
		return nullptr;
	}, this) == 0;
	pthread_attr_destroy(&attributes);
}

void AppCode::run()
{
	/* Above the guest CPUs, or it would have to wait for one of them to sleep. */
	(void)svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2B);
	while (!ending_.load(std::memory_order_relaxed) && !apps_.empty()) {
		for (unsigned cpu = 0; cpu < cpus_; ++cpu) {
			ouncarium::Running task{};
			if (ouncarium::cpu_sleeps(static_cast<int>(cpu)) ||
			    !ouncarium::cpu_runs(static_cast<int>(cpu), task))
				continue;
			const std::string_view name{task.name, strnlen(task.name, sizeof(task.name))};
			const auto app = std::find_if(apps_.begin(), apps_.end(),
				[name](const App &one) { return one.task == name; });
			if (app == apps_.end())
				continue;
			load(*app);
			apps_.erase(app);
		}
		svcSleepThread(between);
	}
}

void AppCode::load(const App &app)
{
	for (const auto &file : app.files) {
		if (ending_.load(std::memory_order_relaxed))
			return;
		struct stat status {};
		(void)stat(file.c_str(), &status);
		const u64 start = armGetSystemTick();
		const std::string failure = ouncarium::add_app_code(file.c_str());
		const double seconds = static_cast<double>(armGetSystemTick() - start) /
			static_cast<double>(armGetSystemTickFreq());
		const auto name = file.substr(file.rfind('/') + 1);
		char text[256];
		if (failure.empty())
			std::snprintf(text, sizeof(text), "app code: %s of %s is ready after %.2f s, "
				"%.1f MiB\n", name.c_str(), app.package.c_str(), seconds,
				static_cast<double>(status.st_size) / (1 << 20));
		else
			std::snprintf(text, sizeof(text), "app code: %s of %s is not used: %s\n",
				name.c_str(), app.package.c_str(), failure.c_str());
		tell_(text);
	}
}

void AppCode::stop()
{
	ending_ = true;
	if (std::exchange(running_, false))
		pthread_join(thread_, nullptr);
}
