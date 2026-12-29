// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <string>

/* Higher clocks while a guest runs and the console has a charger or is in the dock: the
 * CPU's highest, the RAM at 3200 MHz in the hand and at its highest in the dock, and the
 * GPU at 1007 MHz in the dock, which is what the system gives it there. The system picks
 * the voltages. On battery the clocks stay as the system has them.
 *
 * The CPU can have a rate and yet run at half of it, so the highest is the highest that
 * is also measured. A faster RAM must not cost the CPU's speed either; without a charger
 * it does.
 *
 * When Sky-OC runs, it is asked for these rates, because it puts back what others set.
 *
 * Nothing promises that the system takes a rate back when the program ends, so
 * restore() must run on every way out. All calls are for one thread. */
class Clocks final {
public:
	/* What measures the CPU's real clock in MHz, and the seconds from one time to the
	 * next while a guest runs. */
	explicit Clocks(double (*measure)(), unsigned seconds = 5)
		: measure_{measure}, seconds_{seconds} {}

	/* What there is to say about it, as lines for the log. */
	[[nodiscard]] std::string raise();
	/* A few times each second. The system and other programs change the clocks too,
	 * the dock comes and goes, and a hot console gets its own clocks back. Empty when
	 * there is nothing to say. */
	[[nodiscard]] std::string check();
	[[nodiscard]] std::string restore();
	/* For the log: the rates that are set, the temperature, and how often the rates
	 * were lost. */
	[[nodiscard]] std::string describe();
	/* The same as numbers, in MHz and degrees; 0 for what is not known. */
	struct Shown final {
		double cpu, ram, gpu, degrees;
	};
	[[nodiscard]] Shown shown();

private:
	struct Rates final {
		std::uint32_t cpu, ram, gpu; /* 0: not known, or left alone */
	};
	[[nodiscard]] static Rates now();
	/* What the system would have set. */
	[[nodiscard]] Rates usual() const;
	[[nodiscard]] std::string find_limits();
	/* Tries the CPU's rates from the usual one up and keeps the highest real one, then
	 * the RAM's as long as the CPU stays as fast. On battery, the usual ones. */
	[[nodiscard]] std::string choose();
	/* Its second part. `good`: the CPU has its speed with the RAM as it is. */
	[[nodiscard]] std::string choose_ram(bool good);
	[[nodiscard]] bool has_power() const;
	/* Whether it came or went since the last time. */
	bool look_for_charger();
	/* Higher rates when a charger has come, the usual ones when it is gone. */
	[[nodiscard]] std::string check_charger();
	/* Goes back a step when the CPU no longer keeps the rate it has. */
	[[nodiscard]] std::string check_cpu();
	/* In the dock only. */
	[[nodiscard]] std::string set_gpu();
	/* Holds the CPU or the RAM at a rate, or lets go of it for the usual one. */
	void put(unsigned module, std::uint32_t rate);
	/* Measures the CPU and says so. Whether its rate is real. */
	[[nodiscard]] bool attempt(std::string &said);

	double (*const measure_)();
	const unsigned seconds_;
	Rates before_{};
	/* What the clocks had after they were set: a part may refuse. */
	Rates reached_{};
	std::uint32_t most_cpu_{}, most_ram_{};
	std::uint32_t cpu_rate_{}, ram_rate_{};
	std::uint64_t measured_at_{};
	int slow_{};
	bool has_charger_{};
	unsigned tries_{}; /* that are left for this charger */
	std::uint64_t looked_at_{}, try_at_{};
	std::uint32_t configuration_{};
	std::uint64_t set_at_{};
	unsigned losses_{};
	bool raised_{};
	bool has_sky_oc_{};
	bool has_clocks_{}, has_temperature_{}, has_cpu_temperature_{}, has_voltage_{};
	bool has_configuration_{};
};
