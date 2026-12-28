// SPDX-License-Identifier: GPL-2.0-or-later
/* Virtio devices for the guest kernel (kernel/overlay/arch/um/os-Ounce/virtio.c),
 * the same on both hosts. A device is a class with a thread of its own, which
 * handles what the guest puts in its queues. */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

struct ounce_device_queue;

namespace ouncarium::devices {

/* One entry of a queue: memory of the guest's that the device reads, and then
 * memory that it writes. */
struct Request final {
	unsigned queue{};
	std::uint16_t head{};
	std::vector<std::span<const std::byte>> input;
	std::vector<std::span<std::byte>> output;

	[[nodiscard]] std::size_t input_bytes() const noexcept;
	[[nodiscard]] std::size_t output_bytes() const noexcept;
	/* Copies from `offset` of the input. Returns the bytes there were. */
	std::size_t read(std::size_t offset, std::span<std::byte> bytes) const noexcept;
	std::size_t write(std::size_t offset, std::span<const std::byte> bytes) const noexcept;
};

class Device {
public:
	/* The number and size of the queues and the features do not change. */
	Device(unsigned id, unsigned queues, unsigned entries, std::uint64_t features);
	virtual ~Device();
	Device(const Device &) = delete;
	Device &operator=(const Device &) = delete;

protected:
	/* These run on the device's thread. */
	virtual void handle(Request &&request) = 0;
	/* After wake(), and before the first request. */
	virtual void run() {}
	/* The guest let go of the device: forget everything of it. The thread has
	 * ended. */
	virtual void reset() {}
	virtual void read_config(std::size_t offset, std::span<std::byte> bytes) = 0;
	virtual void write_config(std::size_t, std::span<const std::byte>) {}
	/* The size of the device's shared memory (runtime/kernel/window.hpp). */
	[[nodiscard]] virtual std::uint64_t window() const { return 0; }

	/* Ends a request, which may be long after handle(). On the device's thread
	 * only. `written` counts the bytes put in its output. */
	void complete(const Request &request, std::size_t written);
	/* Takes the next request of a queue that handle() is not given, such as the
	 * empty buffers of a network card. Returns whether there was one. */
	bool take(unsigned queue, Request &request);
	/* Queues whose requests handle() gets; all of them at first. */
	void set_handled(unsigned queue, bool handled) noexcept;
	/* Has the thread call run(). Usable on any thread. */
	void wake() noexcept;
	/* Tells the guest to read the configuration again. */
	void config_changed();
	[[nodiscard]] std::uint64_t driver_features() const noexcept { return driver_features_; }
	/* Memory of the guest's, or an empty span when not all of it exists. */
	[[nodiscard]] std::span<std::byte> memory(std::uint64_t address, std::uint64_t length) const noexcept;

private:
	friend struct Calls;
	friend void stop_all();
	struct Queue;

	bool start(std::uint64_t features, std::span<const ounce_device_queue> queues);
	void stop();
	void notify(unsigned queue) noexcept;
	void thread();
	void interrupt() noexcept;

	const unsigned id_;
	const unsigned entries_;
	const std::uint64_t features_;
	std::uint64_t driver_features_{};
	std::vector<Queue> queues_;
	unsigned long thread_{};
	unsigned changes_{};
	std::atomic<bool> stopping_{false};
	std::atomic<bool> woken_{false};
	std::atomic<bool> config_changed_{false};
	int interrupt_[2]{-1, -1};
	bool answered_{false};
};

/* Adds a device to the guest's machine. Before run_kernel() only. */
void add(std::unique_ptr<Device> device);
/* Ends every device's thread. run_kernel() does so when the kernel has ended, because the
 * threads look at the queues, which are in guest RAM. */
void stop_all();
/* After run_kernel(). */
void remove_all() noexcept;
/* Where guest RAM starts for the host, and how much there is; run_kernel()
 * says so. */
void set_memory(std::span<std::byte> memory) noexcept;

} // namespace ouncarium::devices
