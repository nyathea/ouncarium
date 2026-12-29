// SPDX-License-Identifier: GPL-2.0-or-later
/* The guest's graphics card: a virtio GPU with Virgl's 3D commands, which a
 * renderer (runtime/graphics) draws. */
#pragma once

#include "runtime/devices/virtio.hpp"
#include "runtime/graphics/renderer.hpp"

#include <array>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>

namespace ouncarium::devices {

struct ScreenSize final {
	unsigned width{};
	unsigned height{};
};
/* The console's own, in the hand. */
constexpr ScreenSize console_screen{1920, 1080};

class Gpu final : public Device {
public:
	Gpu(ScreenSize screen, std::shared_ptr<graphics::Renderer> renderer);
	~Gpu() override;

	/* What the card did in a while. Times are in milliseconds. */
	struct Use final {
		unsigned pictures{};
		/* Times between one picture and the next, by how long they were. More than
		 * a second counts as nothing to draw. */
		unsigned over_25{}, over_50{}, over_150{};
		double longest_gap{};
		/* Doing what the guest asked for, before the host's GPU gets it. */
		double drawing{}, longest_drawing{};
		/* From then on until the host's GPU is done. */
		double waiting{}, longest_waiting{};
	};
	/* Since this reader's last call. On any thread. */
	enum class Reader : unsigned { log, overlay, count };
	[[nodiscard]] Use take_use(Reader reader);
	/* About the programs that use Vulkan; empty when there are none. On any thread. */
	[[nodiscard]] std::string describe_vulkan();

private:
	/* A request whose answer says that all work up to it is done. */
	struct Fenced final {
		Request request;
		std::unique_ptr<graphics::Work> work;
		std::uint32_t type{};
		unsigned long long since{};
	};

	/* The same for the work of a Vulkan program's queue. */
	struct VulkanFenced final {
		Request request;
		std::uint32_t type{};
		std::uint32_t context{};
		std::uint32_t ring{};
		std::uint64_t fence{};
	};
	/* What the guest sees of a resource, in the window. */
	struct Mapped final {
		std::uint64_t distance{};
		std::shared_ptr<void> hold;
	};

	void handle(Request &&request) override;
	void answer_request(Request &&request);
	void count_picture();
	void run() override;
	void reset() override;
	[[nodiscard]] std::uint64_t window() const override;
	void read_config(std::size_t offset, std::span<std::byte> bytes) override;
	/* These return the type of the answer. */
	std::uint32_t execute(const Request &request, std::uint32_t command, std::uint32_t context);
	std::uint32_t attach_backing(const Request &request);
	std::uint32_t submit(const Request &request);
	std::uint32_t show_layers(const Request &request);
	std::uint32_t create_blob(const Request &request);
	std::uint32_t map_blob(const Request &request, std::uint32_t &caching);
	void unmap(std::uint32_t resource);
	/* On any thread. */
	void retire(std::uint32_t context, std::uint32_t ring, std::uint64_t fence);
	void wait_for_work();
	void stop_waiting();

	const ScreenSize screen_;
	const std::shared_ptr<graphics::Renderer> renderer_;
	graphics::VulkanPrograms *const vulkan_;
	std::unordered_map<std::uint32_t, Mapped> mapped_;
	/* The resource on the screen, and how much of it. */
	std::uint32_t shown_{};
	ScreenSize shown_size_;

	/* The waiting is another thread's, so that the guest can go on. */
	unsigned long waiter_{};
	std::mutex mutex_;
	std::condition_variable changed_;
	bool stopping_{};
	std::deque<Fenced> waiting_;
	std::deque<Fenced> done_;
	std::deque<VulkanFenced> vulkan_waiting_, vulkan_done_;

	std::mutex use_mutex_;
	std::array<Use, static_cast<unsigned>(Reader::count)> use_;
	std::string vulkan_use_;
	unsigned long long vulkan_described_{};
	unsigned long long last_picture_{};
};

} // namespace ouncarium::devices
