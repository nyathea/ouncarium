// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/devices/virtio.hpp"

#include "uml_ounce_host.h"

#include <algorithm>
#include <cstring>

namespace ouncarium::devices {
namespace {

/* The split virtqueue of the Virtio specification, version 1. */
struct Descriptor final {
	std::uint64_t address;
	std::uint32_t length;
	std::uint16_t flags;
	std::uint16_t next;
};
constexpr std::uint16_t descriptor_next = 1, descriptor_write = 2,
	descriptor_indirect = 4;
struct UsedElement final {
	std::uint32_t head;
	std::uint32_t written;
};
constexpr std::uint16_t no_interrupt = 1, no_notify = 1;
constexpr std::uint64_t feature_indirect = 1ULL << 28U, feature_version_1 = 1ULL << 32U;
constexpr int no_device = -19, no_memory = -12;

std::vector<std::unique_ptr<Device>> all;
std::span<std::byte> guest;

} // namespace

struct Device::Queue final {
	Descriptor *descriptors{};
	/* flags, index, ring[entries] */
	std::uint16_t *driver{};
	/* flags, index, then the elements */
	std::uint16_t *device{};
	std::uint16_t taken{};
	std::uint16_t given{};
	bool handled{true};

	[[nodiscard]] UsedElement *used() const noexcept
	{
		return reinterpret_cast<UsedElement *>(device + 2);
	}
	[[nodiscard]] bool waiting() const noexcept
	{
		return driver != nullptr &&
			__atomic_load_n(&driver[1], __ATOMIC_SEQ_CST) != taken;
	}
};

std::size_t Request::input_bytes() const noexcept
{
	std::size_t total = 0;
	for (const auto piece : input)
		total += piece.size();
	return total;
}

std::size_t Request::output_bytes() const noexcept
{
	std::size_t total = 0;
	for (const auto piece : output)
		total += piece.size();
	return total;
}

std::size_t Request::read(std::size_t offset, std::span<std::byte> bytes) const noexcept
{
	std::size_t done = 0;
	for (const auto piece : input) {
		if (offset >= piece.size()) {
			offset -= piece.size();
			continue;
		}
		const auto count = std::min(piece.size() - offset, bytes.size() - done);
		std::memcpy(bytes.data() + done, piece.data() + offset, count);
		done += count;
		offset = 0;
		if (done == bytes.size())
			break;
	}
	return done;
}

std::size_t Request::write(std::size_t offset, std::span<const std::byte> bytes) const noexcept
{
	std::size_t done = 0;
	for (const auto piece : output) {
		if (offset >= piece.size()) {
			offset -= piece.size();
			continue;
		}
		const auto count = std::min(piece.size() - offset, bytes.size() - done);
		std::memcpy(piece.data() + offset, bytes.data() + done, count);
		done += count;
		offset = 0;
		if (done == bytes.size())
			break;
	}
	return done;
}

Device::Device(unsigned id, unsigned queues, unsigned entries, std::uint64_t features)
	: id_{id}, entries_{entries},
	  features_{features | feature_indirect | feature_version_1}, queues_(queues)
{
}

Device::~Device() = default;

std::span<std::byte> Device::memory(std::uint64_t address, std::uint64_t length) const noexcept
{
	if (address > guest.size() || length > guest.size() - address)
		return {};
	return guest.subspan(address, length);
}

void Device::interrupt() noexcept
{
	const char byte = 1;
	/* A full pipe already holds an interrupt. */
	(void)ounce_write(interrupt_[1], &byte, 1);
}

void Device::config_changed()
{
	config_changed_.store(true, std::memory_order_release);
	if (interrupt_[1] >= 0)
		interrupt();
}

void Device::wake() noexcept
{
	woken_.store(true, std::memory_order_release);
	__atomic_fetch_add(&changes_, 1, __ATOMIC_SEQ_CST);
	ounce_wake(&changes_, 1);
}

void Device::notify(unsigned) noexcept
{
	__atomic_fetch_add(&changes_, 1, __ATOMIC_SEQ_CST);
	ounce_wake(&changes_, 1);
}

void Device::set_handled(unsigned queue, bool handled) noexcept
{
	queues_[queue].handled = handled;
}

bool Device::take(unsigned number, Request &request)
{
	auto &queue = queues_[number];
	if (!queue.waiting())
		return false;
	const auto head = queue.driver[2 + queue.taken % entries_];
	++queue.taken;
	request = {.queue = number, .head = head, .input = {}, .output = {}};

	const Descriptor *table = queue.descriptors;
	unsigned entries = entries_, index = head;
	/* No chain is longer than its table, unless it goes in circles. */
	for (unsigned count = 0; count < entries && index < entries; ++count) {
		const Descriptor entry = table[index];
		if ((entry.flags & descriptor_indirect) != 0 && table == queue.descriptors) {
			const auto indirect = memory(entry.address, entry.length);
			table = reinterpret_cast<const Descriptor *>(indirect.data());
			entries = indirect.size() / sizeof(Descriptor);
			index = 0;
			count = -1U;
			continue;
		}
		const auto piece = memory(entry.address, entry.length);
		if (!piece.empty()) {
			if ((entry.flags & descriptor_write) != 0)
				request.output.emplace_back(piece);
			else
				request.input.emplace_back(piece);
		}
		if ((entry.flags & descriptor_next) == 0)
			break;
		index = entry.next;
	}
	return true;
}

void Device::complete(const Request &request, std::size_t written)
{
	auto &queue = queues_[request.queue];
	queue.used()[queue.given % entries_] = {request.head,
		static_cast<std::uint32_t>(written)};
	++queue.given;
	__atomic_store_n(&queue.device[1], queue.given, __ATOMIC_SEQ_CST);
	if ((__atomic_load_n(&queue.driver[0], __ATOMIC_SEQ_CST) & no_interrupt) == 0)
		answered_ = true;
}

void Device::thread()
{
	run();
	for (;;) {
		const auto seen = __atomic_load_n(&changes_, __ATOMIC_SEQ_CST);
		if (stopping_.load(std::memory_order_acquire))
			return;
		if (woken_.exchange(false, std::memory_order_acq_rel))
			run();
		/* The guest need not say what this thread sees by itself. */
		for (unsigned number = 0; number < queues_.size(); ++number) {
			auto &queue = queues_[number];
			if (!queue.handled || queue.driver == nullptr)
				continue;
			Request request;
			do {
				__atomic_store_n(&queue.device[0], no_notify, __ATOMIC_SEQ_CST);
				while (take(number, request))
					handle(std::move(request));
				__atomic_store_n(&queue.device[0], 0, __ATOMIC_SEQ_CST);
			} while (queue.waiting());
		}
		if (answered_) {
			answered_ = false;
			interrupt();
		}
		(void)ounce_wait(&changes_, seen, OUNCE_FOREVER);
	}
}

bool Device::start(std::uint64_t features, std::span<const ounce_device_queue> queues)
{
	stop();
	driver_features_ = features;
	for (std::size_t index = 0; index < queues_.size() && index < queues.size(); ++index) {
		auto &queue = queues_[index];
		queue = {.handled = queue.handled};
		if (queues[index].device == 0)
			continue;
		const auto descriptors = memory(queues[index].descriptors,
			sizeof(Descriptor) * entries_);
		const auto driver = memory(queues[index].driver, 4 + 2 * entries_);
		const auto device = memory(queues[index].device,
			4 + sizeof(UsedElement) * entries_);
		if (descriptors.empty() || driver.empty() || device.empty())
			return false;
		queue.descriptors = reinterpret_cast<Descriptor *>(descriptors.data());
		queue.driver = reinterpret_cast<std::uint16_t *>(driver.data());
		queue.device = reinterpret_cast<std::uint16_t *>(device.data());
	}
	stopping_.store(false, std::memory_order_release);
	return ounce_thread_create(&thread_, [](void *device) {
		static_cast<Device *>(device)->thread();
	}, this, "device", -1) >= 0;
}

void Device::stop()
{
	if (thread_ == 0)
		return;
	stopping_.store(true, std::memory_order_release);
	wake();
	(void)ounce_thread_join(thread_);
	thread_ = 0;
	for (auto &queue : queues_)
		queue = {.handled = queue.handled};
	reset();
}

struct Calls final {
	static int describe(unsigned index, struct ounce_device &description)
	{
		if (index >= all.size())
			return no_device;
		auto &device = *all[index];
		if (device.interrupt_[0] < 0) {
			if (ounce_pipe(device.interrupt_) < 0)
				return no_memory;
			(void)ounce_nonblocking(device.interrupt_[0], 1);
			(void)ounce_nonblocking(device.interrupt_[1], 1);
		}
		description = {device.id_, static_cast<unsigned>(device.queues_.size()),
			device.entries_, device.features_, device.window(), device.interrupt_[0]};
		return 0;
	}
	static void config(unsigned index, bool writing, unsigned offset,
		std::span<std::byte> bytes)
	{
		if (writing)
			all[index]->write_config(offset, bytes);
		else
			all[index]->read_config(offset, bytes);
	}
	static bool changed(unsigned index)
	{
		return all[index]->config_changed_.exchange(false);
	}
	static int start(unsigned index, std::uint64_t features,
		std::span<const ounce_device_queue> queues)
	{
		return all[index]->start(features, queues) ? 0 : no_memory;
	}
	static void notify(unsigned index, unsigned queue)
	{
		all[index]->notify(queue);
	}
	static void reset(unsigned index)
	{
		all[index]->stop();
	}
};

void add(std::unique_ptr<Device> device)
{
	all.push_back(std::move(device));
}

void stop_all()
{
	for (const auto &device : all)
		device->stop();
}

void remove_all() noexcept
{
	all.clear();
}

void set_memory(std::span<std::byte> memory) noexcept
{
	guest = memory;
}

} // namespace ouncarium::devices

using ouncarium::devices::Calls;

extern "C" {

int ounce_device_describe(unsigned index, struct ounce_device *device)
{
	return Calls::describe(index, *device);
}

void ounce_device_config(unsigned index, int writing, unsigned offset, void *bytes,
	unsigned length)
{
	Calls::config(index, writing != 0, offset, {static_cast<std::byte *>(bytes), length});
}

int ounce_device_config_changed(unsigned index)
{
	return Calls::changed(index);
}

int ounce_device_start(unsigned index, unsigned long long features,
	const struct ounce_device_queue *queues, unsigned count)
{
	return Calls::start(index, features, {queues, count});
}

void ounce_device_notify(unsigned index, unsigned queue)
{
	Calls::notify(index, queue);
}

void ounce_device_reset(unsigned index)
{
	Calls::reset(index);
}

} // extern "C"
