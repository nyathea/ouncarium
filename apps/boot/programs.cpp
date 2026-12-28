// SPDX-License-Identifier: GPL-2.0-or-later
#include "programs.hpp"

#include "runtime/adb/shell.hpp"
#include "uml_ounce_host.h"

#include <algorithm>
#include <fcntl.h>
#include <optional>
#include <sys/stat.h>
#include <unistd.h>

#include <switch.h>

/* None of them is needed to start Android, and each starts by itself when Android is
 * up. android.ext.services, which has the services for advertisements, cannot be
 * here: Android does not start without it. */
const std::string_view usual_programs =
	"# Programs of Android that are turned off, one in each line.\n"
	"# Android is ready sooner without them. They stay on its disk.\n"
	"# A + before a name turns that program on again at the next start.\n"
	"# A line with only +all turns all of them on again.\n"
	"\n"
	"com.android.printspooler                       # printing\n"
	"com.android.messaging                          # text messages\n"
	"com.stevesoltys.seedvault                      # backup\n"
	"org.calyxos.backup.contacts                    # backup of contacts\n"
	"com.android.federatedcompute.services          # personalization\n"
	"com.android.ondevicepersonalization.services   # personalization\n"
	"com.android.healthconnect.controller           # Health Connect\n"
	"com.android.managedprovisioning                # work profiles\n";

namespace {

constexpr std::size_t most_programs = 50;
/* The first of what Android was told, since it has all of the console's pixels. */
constexpr std::string_view screen_line = "screen 1920x1080\n";
/* And the last. */
constexpr std::string_view apps_line = "apps from a PC\n";

/* The names end up in a command of the guest's. */
bool is_name(std::string_view word)
{
	return !word.empty() && word.find('.') != word.npos &&
		std::ranges::all_of(word, [](char c) {
			return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
				(c >= '0' && c <= '9') || c == '.' || c == '_';
		});
}

} // namespace

ProgramList ProgramList::parse(std::string_view text)
{
	constexpr std::string_view spaces = " \t\r";
	ProgramList list;
	bool all_on = false;
	/* Some editors begin a file with this. */
	if (text.starts_with("\xEF\xBB\xBF"))
		text.remove_prefix(3);
	while (!text.empty()) {
		const auto end = std::min(text.find('\n'), text.size());
		std::string_view line = text.substr(0, end);
		text.remove_prefix(std::min(end + 1, text.size()));
		line = line.substr(0, line.find('#'));
		const auto first = line.find_first_not_of(spaces);
		if (first == line.npos)
			continue;
		line = line.substr(first, line.find_last_not_of(spaces) - first + 1);
		const bool turn_on = line.front() == '+';
		if (turn_on)
			line.remove_prefix(1);
		if (turn_on && line == "all")
			all_on = true;
		else if (is_name(line) && list.off.size() + list.on.size() < most_programs)
			(turn_on ? list.on : list.off).emplace_back(line);
	}
	if (all_on) {
		list.on.insert(list.on.end(), list.off.begin(), list.off.end());
		list.off.clear();
	}
	return list;
}

std::string program_script(const ProgramList &list, Debugging debugging, bool larger_screen)
{
	/* Not before Android is up: the parts of it that hear of a change are not ready
	 * earlier, and fill the log with errors. What is so already stays as it is, because
	 * each change makes Android write its list and tell every program. */
	std::string script =
		"until [ \"$(getprop sys.boot_completed)\" = 1 ]; do sleep 1; done\n"
		"off=\"$(pm list packages -d --user 0)\n\"\n"
		"set_to() { case \"$off\" in *\"package:$2\n\"*) is=off;; *) is=on;; esac\n"
		"if [ $is = $1 ]; then echo \"$2 is $1\"; return; fi\n"
		"if [ $1 = off ]; then r=$(pm disable-user --user 0 $2 2>&1 </dev/null); w=disabled-user\n"
		"else r=$(pm enable --user 0 $2 2>&1 </dev/null); w=enabled; fi\n"
		"case \"$r\" in *\"new state: $w\"*) echo \"$2 is now $1\";; "
		"*) echo \"$2 stays $is: ${r%%\n*}\";; esac; }\n";
	for (const auto &name : list.off)
		script += "set_to off " + name + "\n";
	for (const auto &name : list.on)
		script += "set_to on " + name + "\n";
	/* The mark is on Android's disk and comes first, so that this never happens twice. */
	if (larger_screen)
		script += "if [ \"$(settings get global ouncarium_screen </dev/null)\" != 1080 ]; then\n"
			"settings put global ouncarium_screen 1080 </dev/null\n"
			"d=$(settings get secure display_density_forced </dev/null)\n"
			"case \"$d\" in ''|null|*[!0-9]*) ;; *) wm density $((d * 3 / 2)) </dev/null\n"
			"echo \"display size: $d is now $((d * 3 / 2)) dots per inch\";; esac; fi\n";
	/* A change starts adbd again and ends this very script, and the next try gets past it. */
	if (debugging != Debugging::leave) {
		const std::string value = debugging == Debugging::on ? "1" : "0";
		script += "if [ \"$(settings get global adb_enabled </dev/null)\" != " + value +
			" ]; then settings put global development_settings_enabled 1 </dev/null\n"
			"settings put global adb_enabled " + value + " </dev/null; sleep 5; fi\n"
			"echo \"USB debugging is " + (debugging == Debugging::on ? "on" : "off") + "\"\n";
	}
	return script + "echo done\n";
}

namespace {

/* A file as text; empty if there is none. `there` says whether it could be read. */
std::string read_text(const char *path, bool &there)
{
	std::string text;
	const int file = open(path, O_RDONLY);
	there = file >= 0;
	if (!there)
		return text;
	char part[4096];
	ssize_t length;
	while ((length = read(file, part, sizeof(part))) > 0)
		text.append(part, static_cast<std::size_t>(length));
	there = length == 0;
	(void)close(file);
	return text;
}

void write_text(const char *path, std::string_view text)
{
	const int file = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (file < 0)
		return;
	(void)!write(file, text.data(), text.size());
	(void)close(file);
}

class Call final : public ouncarium::adb::Line {
public:
	Call(ouncarium::devices::Socket &socket, unsigned long long until)
		: socket_{socket}, until_{until} {}
	~Call() override { socket_.hang_up(); }
	bool send(std::string_view bytes) override { return socket_.send(bytes, until_); }
	std::optional<std::string> receive(std::size_t length) override
	{
		return socket_.receive(length, until_);
	}

private:
	ouncarium::devices::Socket &socket_;
	const unsigned long long until_;
};

} // namespace

Programs::Programs(const char *list_path, const char *done_path, bool new_disk,
	bool takes_apps)
	: done_path_{done_path}
{
	bool there = false;
	std::string text = read_text(list_path, there);
	if (!there) {
		struct stat status;
		/* Half a list could turn off what the user wants. */
		if (stat(list_path, &status) == 0)
			return;
		text = usual_programs;
		write_text(list_path, text);
	}
	const auto list = ProgramList::parse(text);
	summary_ = screen_line;
	for (const auto &name : list.off)
		summary_ += name + '\n';
	for (const auto &name : list.on)
		summary_ += '+' + name + '\n';
	const std::string before = new_disk ? std::string{} : read_text(done_path, there);
	/* What the user turned on in Android's own settings is not this program's to change. */
	const bool took_apps = before.ends_with(apps_line);
	if (takes_apps)
		summary_ += apps_line;
	/* The user can have turned it off since, so each start looks. */
	if (summary_ != before || takes_apps)
		script_ = program_script(list, takes_apps ? Debugging::on :
			took_apps ? Debugging::off : Debugging::leave, !before.starts_with(screen_line));
}

Programs::~Programs()
{
	stop();
}

std::string Programs::option()
{
	key_ = std::make_unique<ouncarium::adb::Key>([](std::span<std::byte> bytes) {
		randomGet(bytes.data(), bytes.size());
	});
	return "androidboot.kernarium.adb_key=" + key_->public_text();
}

std::unique_ptr<ouncarium::devices::Socket> Programs::device()
{
	auto socket = std::make_unique<ouncarium::devices::Socket>();
	socket_ = socket.get();
	return socket;
}

void Programs::start(std::function<void(const std::string &)> say, std::function<void()> told)
{
	say_ = std::move(say);
	told_ = std::move(told);
	if (socket_ != nullptr)
		thread_ = std::thread{[this] { tell(); }};
}

void Programs::stop()
{
	stopping_.store(true, std::memory_order_relaxed);
	if (thread_.joinable()) {
		socket_->hang_up();
		thread_.join();
	}
	socket_ = nullptr;
}

bool Programs::pause(int tenths) const
{
	while (tenths-- > 0 && !stopping_.load(std::memory_order_relaxed))
		svcSleepThread(100'000'000);
	return !stopping_.load(std::memory_order_relaxed);
}

void Programs::tell()
{
	constexpr unsigned long long second = 1'000'000'000;
	const auto end = ounce_monotonic_ns() + 600 * second;
	/* adbd starts late, and Android starts it a second time. */
	while (pause(5) && ounce_monotonic_ns() < end) {
		if (!socket_->call(ouncarium::adb::port, ounce_monotonic_ns() + second))
			continue;
		Call call{*socket_, end};
		const auto said = ouncarium::adb::run(call, *key_, script_);
		if (!said || !said->ends_with("done\n"))
			continue;
		std::string_view rest = *said;
		while (!rest.empty()) {
			const auto line = rest.substr(0, rest.find('\n'));
			rest.remove_prefix(std::min(line.size() + 1, rest.size()));
			say_("programs: " + std::string{line});
		}
		write_text(done_path_, summary_);
		told_();
		return;
	}
	if (!stopping_.load(std::memory_order_relaxed))
		say_("programs: Android could not be told; the next start tries again");
}
