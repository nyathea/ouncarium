// SPDX-License-Identifier: GPL-2.0-or-later
/* The calls, the order they go in and the rates are those of Sky-OC. */
#include "clocks.hpp"
#include "battery.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <utility>

#include <kaihen.h>
#include <switch.h>

namespace {

/* Sky-OC's list above the usual rates. The system itself uses 1523.2 MHz while a game
 * loads. */
constexpr std::uint32_t cpu_rates[] = {1'203'000'000, 1'305'000'000, 1'408'000'000,
	1'523'200'000, 1'612'000'000, 1'689'600'000, 1'702'400'000};
constexpr std::uint32_t top_cpu = 1'702'400'000;
/* The RAM's above the usual ones. In the hand the user wants no more than what the system
 * itself has in the dock; there, whatever the system names as this console's limit. */
constexpr std::uint32_t ram_rates[] = {2'750'000'000, 3'200'000'000, 3'750'000'000,
	4'266'000'000};
constexpr std::uint32_t most_ram_in_hand = 3'200'000'000;
/* The system's own in the dock. */
constexpr std::uint32_t dock_gpu = 1'007'250'000;
/* Of the chip. The system has limits of its own, which are higher. */
constexpr float too_hot = 85.0F;
/* A charger and the console first agree on the power. A try that fails may also be chance,
 * or too early, so there is a second one. */
constexpr unsigned charger_tries = 2;
constexpr std::uint64_t seconds_to_first_try = 3, seconds_to_next_try = 20;
/* So many losses have a line each; the rest is only counted. */
constexpr unsigned told_losses = 8;

constexpr PcvModuleId modules[] = {PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC};
/* Places in both, and Sky-OC's numbers for the same. */
enum : unsigned { cpu, gpu, ram };

/* What the system sets by itself for each of its configurations. The odd ones are for
 * the dock. */
struct Configuration final {
	std::uint32_t id, cpu, ram, gpu;
};
constexpr Configuration configurations[] = {
	{0x00030000, 1'100'800'000, 2'133'000'000, 561'000'000},
	{0x00030001, 998'400'000, 3'200'000'000, 1'007'250'000},
	/* The same two while a game loads. */
	{0x00030002, 1'523'200'000, 2'133'000'000, 306'000'000},
	{0x00030003, 1'523'200'000, 3'200'000'000, 306'000'000},
	{0x00030004, 1'100'800'000, 2'133'000'000, 306'000'000},
	{0x00030005, 998'400'000, 3'200'000'000, 306'000'000},
};

bool is_docked(std::uint32_t configuration) { return (configuration & 1) != 0; }

Service performance, sky_oc, regulators;
[[maybe_unused]] Service cpu_regulator;
/* Of the board beside the chip, and of the CPU itself. */
TsSession sensors[2];
/* Open for as long as the rates should last: a session that ends may take its rate
 * along. */
ClkrstSession sessions[3];
bool is_open[3];

[[gnu::format(printf, 1, 2)]] std::string text(const char *format, ...)
{
	char line[320];
	va_list arguments;
	va_start(arguments, format);
	std::vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	return line;
}

double megahertz(std::uint32_t rate) { return rate / 1e6; }

/* The highest of these that is allowed; 0 when none is. */
template <std::size_t count>
std::uint32_t highest(const std::uint32_t (&rates)[count], std::uint32_t most)
{
	std::uint32_t best = 0;
	for (const std::uint32_t rate : rates)
		if (rate <= most)
			best = rate;
	return best;
}

/* The clock's hardware does not have every rate exactly. */
bool is_below(std::uint32_t rate, std::uint32_t wanted)
{
	return rate < wanted - wanted / 100;
}

/* 0 when it cannot be read. In a session of its own, so that it is what the clock has
 * and not what this program asked for. */
std::uint32_t rate_of(unsigned module)
{
	ClkrstSession session{};
	u32 rate = 0;
	if (R_FAILED(clkrstOpenSession(&session, modules[module], 3)))
		return 0;
	if (R_FAILED(clkrstGetClockRate(&session, &rate)))
		rate = 0;
	clkrstCloseSession(&session);
	return rate;
}

Result set_rate(unsigned module, std::uint32_t rate)
{
	if (!is_open[module]) {
		if (const Result result = clkrstOpenSession(&sessions[module],
			    modules[module], 3); R_FAILED(result))
			return result;
		is_open[module] = true;
	}
	Result result = clkrstSetClockRate(&sessions[module], rate);
	/* The CPU's voltage follows only the second time. */
	if (R_SUCCEEDED(result) && module == cpu) {
		svcSleepThread(300'000);
		result = clkrstSetClockRate(&sessions[module], rate);
	}
	return result;
}

/* The highest that the system names for a clock; 0 when it names none. */
std::uint32_t limit_of(unsigned module)
{
	ClkrstSession session{};
	u32 rates[32]{};
	PcvClockRatesListType type{};
	s32 count = 0;
	if (R_FAILED(clkrstOpenSession(&session, modules[module], 3)))
		return 0;
	if (R_FAILED(clkrstGetPossibleClockRates(&session, rates, 32, &type, &count)))
		count = 0;
	clkrstCloseSession(&session);
	std::uint32_t most = 0;
	for (s32 index = 0; index < count && index < 32; ++index)
		if (rates[index] > most)
			most = rates[index];
	return most;
}

/* 0 when it cannot be read. */
float temperature(TsSession &sensor)
{
	float degrees = 0;
	return R_SUCCEEDED(tsSessionGetTemperature(&sensor, &degrees)) ? degrees : 0;
}

/* The CPU's, in millivolts; 0 when it cannot be read. It is only read, never set. */
double voltage()
{
	u32 microvolts = 0;
	return R_SUCCEEDED(serviceDispatchOut(&cpu_regulator, 4, microvolts)) ?
		microvolts / 1e3 : 0;
}

/* 0 when it cannot be read. */
std::uint32_t configuration_now()
{
	u32 id = 0;
	return R_SUCCEEDED(serviceDispatchOut(&performance, 7, id)) ? id : 0;
}

/* Ends the hold on a clock, which then has what the system gives it. */
Result release(unsigned module, std::uint32_t usual)
{
	const Result result = is_open[module] ? set_rate(module, usual) : 0;
	if (is_open[module])
		clkrstCloseSession(&sessions[module]);
	is_open[module] = false;
	return result;
}

/* Sky-OC's request to hold a clock at a rate; 0 ends it. */
Result ask_sky_oc(unsigned module, std::uint32_t rate)
{
	const struct {
		u32 module, rate;
	} request{module, rate};
	return serviceDispatchIn(&sky_oc, 8, request);
}

/* Names what else runs, and gets hold of Sky-OC when that is part of it. */
std::string find_plugins(bool &has_sky_oc)
{
	Service loader, hen;
	if (R_FAILED(kaihenGetRoSession(&loader)) ||
	    R_FAILED(kaihenOpenHomebrewSession(&loader, &hen)))
		return "kaiHEN's plugins with a service: unknown\n";
	std::string said = "kaiHEN's plugins with a service:";
	for (u32 index = 0; index < 32; ++index) {
		HenPluginName name{};
		if (R_FAILED(henGetPluginName(&hen, index, &name)))
			break;
		name.name[sizeof(name.name) - 1] = '\0';
		said += std::string{" "} + name.name;
	}
	said += "\n";
	HenPluginName wanted{};
	std::strcpy(wanted.name, "sky-clk");
	if (R_SUCCEEDED(henOpenPlugin(&hen, &wanted, &sky_oc))) {
		/* The requests used here are those of this version. */
		u32 version = 0;
		has_sky_oc = R_SUCCEEDED(serviceDispatchOut(&sky_oc, 0, version)) &&
			version == 5;
		said += text("clocks: Sky-OC runs, interface %u%s\n", version,
			has_sky_oc ? ", and sets them" : ", which this program does not know");
		if (!has_sky_oc)
			serviceClose(&sky_oc);
	}
	serviceClose(&hen);
	return said;
}

} // namespace

Clocks::Rates Clocks::now()
{
	return {rate_of(cpu), rate_of(ram), rate_of(gpu)};
}

std::string Clocks::find_limits()
{
	const std::uint32_t cpu_limit = limit_of(cpu), ram_limit = limit_of(ram);
	most_cpu_ = cpu_limit != 0 && cpu_limit < top_cpu ? cpu_limit : top_cpu;
	most_ram_ = ram_limit;
	return text("clocks: the system's limits are %.1f MHz for the CPU and %.1f MHz for "
		"the RAM\n", megahertz(cpu_limit), megahertz(ram_limit));
}

std::string Clocks::raise()
{
	if (const Result result = clkrstInitialize(); R_FAILED(result))
		return text("clocks: no access (%#x), so they stay as they are\n", result);
	has_clocks_ = true;
	if (R_SUCCEEDED(tsInitialize())) {
		has_temperature_ = R_SUCCEEDED(tsOpenSession(&sensors[0], 0x41000002));
		has_cpu_temperature_ = R_SUCCEEDED(tsOpenSession(&sensors[1], 0x41000401));
	}
	if (R_SUCCEEDED(smGetService(&regulators, "rgltr"))) {
		const u32 domain = 0x3A000003;
		has_voltage_ = R_SUCCEEDED(serviceDispatchIn(&regulators, 0, domain,
			.out_num_objects = 1, .out_objects = &cpu_regulator));
	}
	has_configuration_ = R_SUCCEEDED(smGetService(&performance, "apm:sys"));
	configuration_ = has_configuration_ ? configuration_now() : 0;
	std::string said = find_plugins(has_sky_oc_);
	before_ = now();
	said += text("clocks before: configuration %#x, ", configuration_) + describe() + "\n";
	/* What cannot be put back is not changed. */
	if (before_.cpu == 0 || before_.ram == 0)
		return said + "clocks: they cannot be read, so they stay as they are\n";
	said += find_limits();
	raised_ = true;
	/* The clocks may depend on it. */
	said += describe_battery();
	has_charger_ = read_battery().powered;
	said += text("clocks: before any change the CPU runs at %.0f MHz\n", measure_());
	said += choose();
	return said + (has_power() ? "clocks raised: " : "clocks on battery: ") + describe() +
		"\n";
}

void Clocks::put(unsigned module, std::uint32_t rate)
{
	const bool is_cpu = module == cpu;
	const std::uint32_t usually = is_cpu ? usual().cpu : usual().ram;
	std::uint32_t &wanted = is_cpu ? cpu_rate_ : ram_rate_;
	std::uint32_t &reached = is_cpu ? reached_.cpu : reached_.ram;
	if (has_sky_oc_) {
		if (std::exchange(wanted, rate) == rate)
			return;
		(void)ask_sky_oc(module, rate > usually ? rate : 0);
		/* It looks at its requests about three times each second. */
		svcSleepThread(700'000'000);
		return;
	}
	wanted = rate;
	/* Not held by this run and yet too high: a run that crashed left it so. */
	if (rate > usually || (!is_open[module] && is_below(usually, rate_of(module))))
		(void)set_rate(module, rate);
	if (rate <= usually)
		(void)release(module, rate);
	/* For the voltage, and for what may slow the CPU down. */
	svcSleepThread(20'000'000);
	/* A rate that was refused is not missed later. */
	reached = rate_of(module);
	set_at_ = armGetSystemTick();
}

bool Clocks::attempt(std::string &said)
{
	const double measured = measure_();
	said += text(" %.1f = %.0f, %.0f;", megahertz(cpu_rate_), measured,
		has_voltage_ ? voltage() : 0);
	return measured >= megahertz(cpu_rate_) * 0.95;
}

/* One after the other, so that the log shows which of them slows the CPU down. */
std::string Clocks::choose()
{
	const Rates usually = usual();
	put(ram, usually.ram);
	put(cpu, usually.cpu);
	if (!has_power())
		return "clocks: no charger, so they stay as the system has them\n" + set_gpu();
	std::string said = "clocks: the CPU's rate = measured MHz, mV:";
	bool good = attempt(said);
	std::uint32_t best = usually.cpu;
	if (has_sky_oc_) {
		/* It takes long for each, so the highest goes first. */
		for (std::size_t index = std::size(cpu_rates);
		     index-- > 0 && best == usually.cpu;)
			if (cpu_rates[index] > best && cpu_rates[index] <= most_cpu_) {
				put(cpu, cpu_rates[index]);
				if (attempt(said))
					best = cpu_rates[index];
			}
	} else {
		for (const std::uint32_t rate : cpu_rates)
			if (rate > usually.cpu && rate <= most_cpu_) {
				put(cpu, rate);
				if (attempt(said))
					best = rate;
			}
	}
	/* What a higher rate did may stay for a while. */
	put(cpu, best);
	said += " kept";
	good = attempt(said);
	if (!good && best > usually.cpu) {
		put(cpu, usually.cpu);
		said += " back to";
		good = attempt(said);
	}

	said += choose_ram(good) + "\n" + set_gpu();
	slow_ = 0;
	measured_at_ = armGetSystemTick();
	try_at_ = measured_at_ + seconds_to_next_try * armGetSystemTickFreq();
	return said;
}

std::string Clocks::choose_ram(bool good)
{
	const std::uint32_t most = is_docked(configuration_) ? most_ram_ : most_ram_in_hand;
	std::string said;
	std::uint32_t best_ram = ram_rate_;
	for (const std::uint32_t rate : ram_rates) {
		if (rate <= best_ram || rate > most)
			continue;
		put(ram, rate);
		said += text(" with RAM at %.0f", megahertz(rate));
		/* Slow already without it: then the RAM is not the reason. */
		if (attempt(said) || !good)
			best_ram = rate;
	}
	if (ram_rate_ != best_ram) {
		put(ram, best_ram);
		said += text(" RAM back to %.0f", megahertz(best_ram));
		(void)attempt(said);
	}
	return said;
}

/* The system goes to the dock's configuration only when the dock has enough power. */
bool Clocks::has_power() const { return has_charger_ || is_docked(configuration_); }

bool Clocks::look_for_charger()
{
	looked_at_ = armGetSystemTick();
	const auto battery = read_battery();
	const bool powered = battery.present ? battery.powered : has_charger_;
	if (powered == std::exchange(has_charger_, powered))
		return false;
	tries_ = powered ? charger_tries : 0;
	try_at_ = looked_at_ + seconds_to_first_try * armGetSystemTickFreq();
	return true;
}

std::string Clocks::check_charger()
{
	const std::uint64_t now = armGetSystemTick(), second = armGetSystemTickFreq();
	if (now - looked_at_ >= second && look_for_charger() && !has_power())
		return choose() + "clocks on battery: " + describe() + "\n";
	if (tries_ == 0 || now < try_at_)
		return {};
	const std::uint32_t most = is_docked(configuration_) ? most_ram_ : most_ram_in_hand;
	const auto has_all = [&] {
		return cpu_rate_ >= highest(cpu_rates, most_cpu_) &&
			ram_rate_ >= highest(ram_rates, most);
	};
	if (has_all()) {
		tries_ = 0;
		return {};
	}
	--tries_;
	std::string said = "clocks: there is a charger, so higher rates get a try\n";
	if (cpu_rate_ < highest(cpu_rates, most_cpu_)) {
		said += choose();
	} else {
		said += "clocks: the CPU's rate = measured MHz, mV:";
		/* When it is slow already, a faster RAM would tell nothing. */
		if (attempt(said))
			said += choose_ram(true);
		said += "\n";
		slow_ = 0;
		measured_at_ = armGetSystemTick();
	}
	if (has_all())
		tries_ = 0;
	try_at_ = armGetSystemTick() + seconds_to_next_try * second;
	return said + "clocks with a charger: " + describe() + "\n";
}

std::string Clocks::check_cpu()
{
	if (armGetSystemTick() - measured_at_ < seconds_ * armGetSystemTickFreq())
		return {};
	measured_at_ = armGetSystemTick();
	double measured = measure_();
	const auto is_slow = [&] { return measured < megahertz(cpu_rate_) * 0.9; };
	if (!is_slow()) {
		slow_ = 0;
		return {};
	}
	/* Once may be chance: another program had this core. */
	if (++slow_ < 2)
		return {};
	slow_ = 0;
	const Rates usually = usual();
	if (cpu_rate_ <= usually.cpu && ram_rate_ <= usually.ram)
		return {};
	std::string said = text("clocks: the CPU has %.1f MHz but runs at %.0f, %.0f mV;",
		megahertz(cpu_rate_), measured, has_voltage_ ? voltage() : 0);
	if (ram_rate_ > usually.ram) {
		put(ram, usually.ram);
		measured = measure_();
		said += text(" %.0f with the RAM back to %.0f;", measured,
			megahertz(usually.ram));
	}
	if (is_slow() && cpu_rate_ > usually.cpu) {
		std::uint32_t lower = usually.cpu;
		for (const std::uint32_t rate : cpu_rates)
			if (rate < cpu_rate_ && rate > lower)
				lower = rate;
		put(cpu, lower);
		said += text(" %.0f at %.1f;", measure_(), megahertz(lower));
	}
	return said + "\n";
}

std::string Clocks::set_gpu()
{
	const bool docked = is_docked(configuration_);
	Result result = 0;
	reached_.gpu = 0;
	if (has_sky_oc_) {
		result = ask_sky_oc(gpu, docked ? dock_gpu : 0);
	} else if (docked) {
		if (is_below(rate_of(gpu), dock_gpu))
			result = set_rate(gpu, dock_gpu);
		reached_.gpu = rate_of(gpu);
	} else {
		/* In the hand it has what the system gives it. */
		result = release(gpu, usual().gpu);
	}
	return R_SUCCEEDED(result) ? std::string{} : text("clocks: the GPU's: %#x\n", result);
}

std::string Clocks::check()
{
	if (!raised_)
		return {};
	const float board = has_temperature_ ? temperature(sensors[0]) : 0;
	const float core = has_cpu_temperature_ ? temperature(sensors[1]) : 0;
	if (const float degrees = board > core ? board : core; degrees >= too_hot)
		return text("clocks: the chip has %.0f degrees, which is too hot\n",
			static_cast<double>(degrees)) + restore();
	if (const std::uint32_t id = has_configuration_ ? configuration_now() : 0;
	    id != 0 && id != configuration_) {
		configuration_ = id;
		(void)look_for_charger();
		/* There is more power in the dock. */
		const std::string said = choose();
		return said + text("clocks for configuration %#x, %s: ", id,
			is_docked(id) ? "in the dock" : "in the hand") + describe() + "\n";
	}
	if (std::string said = check_charger(); !said.empty())
		return said;
	/* On battery none is held, so none can be lost. */
	if (!has_power())
		return {};
	if (std::string said = check_cpu(); !said.empty() || has_sky_oc_)
		return said;
	const Rates have = now();
	if (!is_below(have.cpu, reached_.cpu) && !is_below(have.ram, reached_.ram) &&
	    !is_below(have.gpu, reached_.gpu))
		return {};
	const double lasted = static_cast<double>(armGetSystemTick() - set_at_) * 1e3 /
		static_cast<double>(armGetSystemTickFreq());
	put(cpu, cpu_rate_);
	put(ram, ram_rate_);
	const std::string said = set_gpu();
	if (++losses_ > told_losses)
		return {};
	return text("clocks: something set CPU %.1f, RAM %.1f, GPU %.1f MHz within %.0f ms\n",
		megahertz(have.cpu), megahertz(have.ram), megahertz(have.gpu), lasted) + said;
}

Clocks::Rates Clocks::usual() const
{
	for (const Configuration &configuration : configurations)
		if (configuration.id == configuration_)
			return {configuration.cpu, configuration.ram, configuration.gpu};
	return before_;
}

std::string Clocks::restore()
{
	if (!raised_)
		return {};
	raised_ = false;
	std::string said;
	if (has_sky_oc_) {
		for (const unsigned module : {cpu, ram, gpu})
			(void)ask_sky_oc(module, 0);
		serviceClose(&sky_oc);
		has_sky_oc_ = false;
		svcSleepThread(700'000'000);
	} else {
		if (const std::uint32_t id = has_configuration_ ? configuration_now() : 0; id != 0)
			configuration_ = id;
		const Rates rates = usual();
		for (const Result result : {release(cpu, rates.cpu), release(ram, rates.ram),
			     release(gpu, rates.gpu)})
			if (R_FAILED(result))
				said += text("clocks: %#x when they were put back\n", result);
	}
	return said + "clocks put back: " + describe() + "\n";
}

std::string Clocks::describe()
{
	if (!has_clocks_)
		return "unknown";
	const Rates have = now();
	return text("CPU %.1f MHz, RAM %.1f MHz, GPU %.1f MHz, chip %.0f degrees, "
		"CPU %.0f degrees, %.0f mV, lost %u times",
		megahertz(have.cpu), megahertz(have.ram), megahertz(have.gpu),
		static_cast<double>(has_temperature_ ? temperature(sensors[0]) : 0),
		static_cast<double>(has_cpu_temperature_ ? temperature(sensors[1]) : 0),
		has_voltage_ ? voltage() : 0, losses_);
}

Clocks::Shown Clocks::shown()
{
	if (!has_clocks_)
		return {};
	const Rates have = now();
	const float chip = has_temperature_ ? temperature(sensors[0]) : 0,
		    cores = has_cpu_temperature_ ? temperature(sensors[1]) : 0;
	return {megahertz(have.cpu), megahertz(have.ram), megahertz(have.gpu),
		static_cast<double>(chip > cores ? chip : cores)};
}
