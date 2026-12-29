// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

/* How fast the console is at the moment. Its clocks depend on the game, on the
 * dock and on what else the system decides, and a log says little without them. */
class Speed final {
public:
	Speed();

	struct Measured final {
		double megahertz;          /* of the core this runs on */
		double memory_nanoseconds; /* for one read from RAM */
	};
	/* Takes about five milliseconds. */
	[[nodiscard]] Measured measure();
	/* Only the first part, which takes one or two milliseconds. */
	[[nodiscard]] static double megahertz();
	/* For one read from anywhere in this memory, which stays as it is. Small pages
	 * make it slower. Takes a few milliseconds. */
	[[nodiscard]] static double read_nanoseconds(const void *memory, std::size_t bytes);
	/* What the converted code (tools/aot) pays for itself, in cycles, where all is in
	 * the nearest cache: a read and a read with its check, one waiting for the other
	 * and by itself, and a call with its return, as the CPU has it and through the
	 * table of branches. Takes about a millisecond. */
	struct Overhead final {
		double read, checked_read, read_alone, checked_read_alone, call, table_call;
	};
	[[nodiscard]] static Overhead overhead();

private:
	struct alignas(64) Line final {
		std::uint32_t next;
	};
	/* One way round through all lines, in no order that a CPU foresees. */
	std::vector<Line> lines_;
	std::uint32_t at_{};
};

/* How busy the GPU is, as its own driver tells. */
class GpuLoad final {
public:
	GpuLoad() = default;
	~GpuLoad() { close(); }
	GpuLoad(const GpuLoad &) = delete;
	GpuLoad &operator=(const GpuLoad &) = delete;

	/* Only while the graphics driver is open. */
	void sample();
	void close();
	/* The average and the most since this reader's last call, in percent. */
	enum class Reader : unsigned { log, overlay, count };
	struct Taken final {
		double average, most;
	};
	[[nodiscard]] std::optional<Taken> take(Reader reader);
	/* Why there is none, or 0. */
	[[nodiscard]] std::uint32_t failure() const { return failure_; }

private:
	std::uint32_t file_{}, failure_{};
	bool open_{};
	struct Samples final {
		std::uint64_t sum;
		std::uint32_t most, count;
	};
	std::array<Samples, static_cast<unsigned>(Reader::count)> samples_{};
};
