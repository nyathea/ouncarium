// SPDX-License-Identifier: GPL-2.0-or-later
/* Which of Android's programs are turned off: a list on the SD card, which the user can
 * change. Android has a command for it and remembers the answer on its own disk, so
 * this only runs that command, once after each change of the list. */
#pragma once

#include "runtime/adb/key.hpp"
#include "runtime/devices/socket.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

/* What is in the list when there is none yet. */
extern const std::string_view usual_programs;

struct ProgramList final {
	std::vector<std::string> off, on;

	static ProgramList parse(std::string_view text);
	bool operator==(const ProgramList &) const = default;
};
/* Android's "USB debugging", without which it takes no apps from a PC. Android then still
 * asks its user about each PC. */
enum class Debugging { leave, off, on };
/* The shell's part of it. Its last line is "done" if Android took all of it. With
 * `larger_screen`, a disk from when Android had 1280x720 keeps the display size that its
 * user chose: Android remembers it as dots per inch. */
std::string program_script(const ProgramList &list, Debugging debugging, bool larger_screen);

class Programs final {
public:
	/* `list` is made if there is none; `done` remembers what Android was told last. A
	 * new disk remembers nothing. With `takes_apps`, a PC may bring apps. */
	Programs(const char *list, const char *done, bool new_disk, bool takes_apps);
	~Programs();

	/* Whether Android has to be told something; if not, there is no line to it. */
	[[nodiscard]] bool needed() const noexcept { return !script_.empty(); }
	/* Before the guest starts: its kernel's option, and its device. */
	std::string option();
	std::unique_ptr<ouncarium::devices::Socket> device();
	/* Tells Android when it can listen. `say` gets a line for each program, and `told` is
	 * called when Android has done all of it; both on another thread. */
	void start(std::function<void(const std::string &)> say, std::function<void()> told);
	/* While the device is still there. */
	void stop();

private:
	void tell();
	[[nodiscard]] bool pause(int tenths) const;

	const char *const done_path_;
	std::string script_, summary_;
	std::function<void(const std::string &)> say_;
	std::function<void()> told_;
	std::unique_ptr<ouncarium::adb::Key> key_;
	ouncarium::devices::Socket *socket_{};
	std::atomic<bool> stopping_{false};
	std::thread thread_;
};
