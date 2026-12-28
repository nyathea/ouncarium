// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/venus/receiver.hpp"

#include "runtime/kernel/lending.hpp"
#include "runtime/venus/door.hpp"
#include "runtime/venus/include/port.h"

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <set>
#include <string>
#include <unordered_map>

/* What it has of vkr_renderer.h and virgl_resource.h. */
extern "C" {
struct ReceiverCallbacks {
	void (*log)(int level, const char *message, void *data);
	void (*retire)(std::uint32_t context, std::uint32_t ring, std::uint64_t fence);
	void (*fatal)(std::uint32_t context);
};
std::size_t vkr_get_capset(void *capset, std::uint32_t flags);
void vkr_renderer_set_host_visible_aperture_size(std::uint64_t size);
bool vkr_renderer_init(std::uint32_t flags, const ReceiverCallbacks *callbacks);
void vkr_renderer_fini(void);
bool vkr_renderer_create_context(std::uint32_t context, std::uint32_t flags,
	std::uint32_t length, const char *name);
void vkr_renderer_destroy_context(std::uint32_t context);
bool vkr_renderer_submit_cmd(std::uint32_t context, void *commands, std::uint32_t size);
bool vkr_renderer_submit_fence(std::uint32_t context, std::uint32_t flags, std::uint64_t ring,
	std::uint64_t fence);
bool vkr_renderer_create_resource(std::uint32_t context, std::uint32_t resource,
	std::uint64_t blob, std::uint64_t size, std::uint32_t flags, int *type, int *descriptor,
	std::uint32_t *map_info, void *vulkan_info);
bool vkr_renderer_import_resource(std::uint32_t context, std::uint32_t resource, int type,
	int descriptor, std::uint64_t size);
void vkr_renderer_destroy_resource(std::uint32_t context, std::uint32_t resource);
}

namespace ouncarium::venus {
namespace {

constexpr std::uint32_t capset = 4;
/* VIRGL_RESOURCE_FD_DMABUF. */
constexpr int dma_buf = 0;

using Held = std::shared_ptr<Block>;

graphics::VulkanPrograms::Retire retire_fence;

void say_message(int, const char *message, void *)
{
	static std::atomic<unsigned> said;
	if (said.fetch_add(1, std::memory_order_relaxed) < 200)
		(void)std::fprintf(stderr, "vulkan: %.*s\n",
			static_cast<int>(std::string_view{message}.find_last_not_of('\n') + 1), message);
}

void say_fatal(std::uint32_t context)
{
	(void)std::fprintf(stderr, "vulkan: program %u sent something wrong and gets no more\n",
		context);
}

const ReceiverCallbacks callbacks{say_message,
	[](std::uint32_t context, std::uint32_t ring, std::uint64_t fence) {
		if (retire_fence)
			retire_fence(context, ring, fence);
	},
	say_fatal};

class Receiver final : public graphics::VulkanPrograms {
public:
	Receiver(void *driver, Lend lend) : lend_{std::move(lend)}
	{
		set_driver(driver);
		capabilities_.resize(vkr_get_capset(nullptr, 0));
		(void)vkr_get_capset(capabilities_.data(), 0);
		vkr_renderer_set_host_visible_aperture_size(graphics::VulkanPrograms::window);
		/* Threads of its own say when the GPU is done. */
		constexpr std::uint32_t threads = 1U << 0U, calls_back = 1U << 1U;
		started_ = vkr_renderer_init(threads | calls_back, &callbacks);
	}
	~Receiver() override
	{
		reset();
		if (started_)
			vkr_renderer_fini();
		retire_fence = {};
	}

	std::span<const std::byte> capabilities() const noexcept override { return capabilities_; }
	void set_retire(Retire retire) override { retire_fence = std::move(retire); }

	bool create_context(std::uint32_t context, std::string_view name) override
	{
		if (!started_ || contexts_.contains(context) ||
		    !vkr_renderer_create_context(context, capset,
			    static_cast<std::uint32_t>(name.size()), name.data()))
			return false;
		contexts_.insert(context);
		(void)std::fprintf(stderr, "vulkan: program %u is %.*s\n", context,
			static_cast<int>(name.size()), name.data());
		return true;
	}
	bool has_context(std::uint32_t context) const noexcept override
	{
		return contexts_.contains(context);
	}
	bool destroy_context(std::uint32_t context) override
	{
		if (contexts_.erase(context) == 0)
			return false;
		vkr_renderer_destroy_context(context);
		for (auto &[number, resource] : resources_)
			resource.contexts.erase(context);
		return true;
	}
	bool submit(std::uint32_t context, std::span<std::uint32_t> words) override
	{
		return has_context(context) && (words.empty() || vkr_renderer_submit_cmd(context,
			words.data(), static_cast<std::uint32_t>(words.size_bytes())));
	}
	bool fence(std::uint32_t context, std::uint32_t ring, std::uint64_t fence) override
	{
		return has_context(context) && vkr_renderer_submit_fence(context, 0, ring, fence);
	}

	bool create_resource(std::uint32_t context, std::uint32_t resource, std::uint64_t blob,
		std::uint64_t size, std::uint32_t flags) override
	{
		if (!has_context(context) || size == 0 || resources_.contains(resource))
			return false;
		int type{}, descriptor{-1};
		std::uint32_t map_info{};
		alignas(8) std::byte vulkan_info[64]{};
		if (!vkr_renderer_create_resource(context, resource, blob, size, flags, &type,
			    &descriptor, &map_info, vulkan_info)) {
			(void)std::fprintf(stderr, "vulkan: no resource of %llu KiB for program %u\n",
				static_cast<unsigned long long>(size >> 10), context);
			return false;
		}
		auto held = hold_descriptor(descriptor);
		if (held == nullptr) {
			vkr_renderer_destroy_resource(context, resource);
			return false;
		}
		resources_[resource] = {std::move(held), type, map_info, {context}};
		return true;
	}

	bool attach(std::uint32_t context, std::uint32_t resource) override
	{
		if (!has_context(context))
			return false;
		auto found = resources_.find(resource);
		if (found == resources_.end()) {
			Block *const lent = lend_(resource);
			if (lent == nullptr)
				return false;
			found = resources_.emplace(resource, Resource{{lent, drop_block}, dma_buf, 0, {}}).first;
		}
		auto &[held, type, map_info, contexts] = found->second;
		if (contexts.contains(context))
			return true;
		/* It is the receiver's from here on, if it takes it. */
		const int descriptor = describe(*held);
		if (!vkr_renderer_import_resource(context, resource, type, descriptor, held->size)) {
			(void)venus_close(descriptor);
			return false;
		}
		contexts.insert(context);
		return true;
	}
	void detach(std::uint32_t context, std::uint32_t resource) override
	{
		const auto found = resources_.find(resource);
		if (found != resources_.end() && found->second.contexts.erase(context) != 0)
			vkr_renderer_destroy_resource(context, resource);
	}
	bool destroy_resource(std::uint32_t resource) override
	{
		const auto found = resources_.find(resource);
		if (found == resources_.end())
			return false;
		for (const auto context : found->second.contexts)
			vkr_renderer_destroy_resource(context, resource);
		resources_.erase(found);
		return true;
	}
	Mapping map(std::uint32_t resource) override
	{
		const auto found = resources_.find(resource);
		if (found == resources_.end() || found->second.held->pointer == nullptr)
			return {};
		auto &held = found->second.held;
		return {held, {held->pointer, held->size}, found->second.map_info};
	}

	void reset() override
	{
		while (!contexts_.empty())
			(void)destroy_context(*contexts_.begin());
		resources_.clear();
	}

	std::string describe_use() const override
	{
		const auto door = door_figures();
		if (door.devices_ever == 0 && contexts_.empty())
			return {};
		const auto memory = figures();
		char text[200];
		std::string lent = lending::describe();
		(void)std::snprintf(text, sizeof(text),
			"Vulkan: %u devices (%u ever), %llu MiB for them, %zu MiB of messages, %llu shared "
			"pictures, %llu refusals", door.devices, door.devices_ever,
			static_cast<unsigned long long>(door.memory >> 20), memory.bytes >> 20,
			static_cast<unsigned long long>(door.shared_images),
			static_cast<unsigned long long>(door.refused));
		return lent.empty() ? std::string{text} : text + ("\n" + lent);
	}

private:
	struct Resource final {
		Held held;
		int type{};
		std::uint32_t map_info{};
		std::set<std::uint32_t> contexts;
	};

	static void drop_block(Block *block) { drop(*block); }
	static Held hold_descriptor(int descriptor)
	{
		Block *const block = described(descriptor);
		(void)venus_close(descriptor);
		return block == nullptr ? Held{} : Held{block, drop_block};
	}

	const Lend lend_;
	std::vector<std::byte> capabilities_;
	bool started_{};
	std::set<std::uint32_t> contexts_;
	std::unordered_map<std::uint32_t, Resource> resources_;
};

} // namespace

std::unique_ptr<graphics::VulkanPrograms> make_receiver(void *get_instance_proc_addr, Lend lend)
{
	return std::make_unique<Receiver>(get_instance_proc_addr, std::move(lend));
}

} // namespace ouncarium::venus

/* What the receiver takes from the rest of virglrenderer. The parts for macOS and for
 * memory that the driver imports are never used: the door says so. */
extern "C" {

static void (*log_handler)(int, const char *, void *);

void virgl_log_set_handler(void (*handler)(int, const char *, void *), void *, void (*)(void *))
{
	log_handler = handler;
}

void virgl_prefixed_logv(const char *, int level, const char *format, va_list values)
{
	char text[512];
	(void)std::vsnprintf(text, sizeof(text), format, values);
	if (log_handler != nullptr)
		log_handler(level, text, nullptr);
}

int virgl_resource_export_fd(void *, int *descriptor)
{
	*descriptor = -1;
	return -1;
}

void *virgl_host_shm_alloc(std::uint64_t, std::uint64_t) { return nullptr; }
void virgl_host_shm_free(void *) {}
std::uint64_t virgl_resource_native_publish(int, int, void *) { return 0; }
std::uint64_t virgl_resource_native_acquire(int, int *, void **) { return 0; }
std::uint64_t virgl_resource_native_retain(std::uint64_t) { return 0; }
bool virgl_resource_native_set_metal_texture(
	std::uint64_t, void *, std::uint64_t, std::uint32_t, std::uint32_t)
{
	return false;
}
void virgl_resource_native_release(std::uint64_t) {}

} // extern "C"
