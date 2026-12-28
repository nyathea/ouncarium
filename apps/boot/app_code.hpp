// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <functional>
#include <pthread.h>
#include <string>
#include <string_view>
#include <vector>

/* Code of apps that was made ahead of time, like aot.bin for Android's own: the files *.bin in a
 * folder with the name of the app's package. They take memory only from when the app first
 * runs, and then until the program ends. */
class AppCode final {
public:
	/* `tell` gets lines for the log, from another thread. Without such files nothing starts. */
	void start(const char *folder, unsigned cpus, std::function<void(std::string_view)> tell);
	/* It reads the kernel's memory, so this comes before that goes. */
	void stop();
	~AppCode() { stop(); }

private:
	struct App final {
		std::string package;
		/* What Android calls its first thread: the last 15 letters of the package. */
		std::string task;
		std::vector<std::string> files;
	};

	void run();
	void load(const App &app);

	std::vector<App> apps_;
	std::function<void(std::string_view)> tell_;
	std::atomic<bool> ending_{};
	pthread_t thread_{};
	unsigned cpus_{};
	bool running_{};
};
