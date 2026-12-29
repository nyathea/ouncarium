// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/venus/door.hpp"

#include "runtime/kernel/lending.hpp"
#include "runtime/kernel/window.hpp"
#include "runtime/venus/borrow.hpp"
#include "runtime/venus/include/port.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ouncarium::venus {
namespace {

/* DRM_FORMAT_MOD_LINEAR. It is what the guest's Android gives all its buffers. How the
 * driver really orders the pixels stays between the driver and itself. */
constexpr std::uint64_t linear = 0;
constexpr auto dma_buf = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

PFN_vkGetInstanceProcAddr driver;

/* Android draws the windows of its programs with Vulkan, each program with an instance and a
 * device of its own. The driver takes 32 MiB for a device, some milliseconds to make one, and has
 * not many. So all programs whose windows Android draws have one together: their windows were
 * drawn by one device before too, Zink's. A program that uses Vulkan itself has its own. */
constexpr std::string_view windows = "android framework";

struct Device;

struct Instance final {
	VkInstance handle{};
#define FUNCTION(name) PFN_vk##name name{}
	FUNCTION(EnumeratePhysicalDevices);
	FUNCTION(EnumeratePhysicalDeviceGroups);
	FUNCTION(EnumerateDeviceExtensionProperties);
	FUNCTION(GetPhysicalDeviceMemoryProperties);
	FUNCTION(GetPhysicalDeviceMemoryProperties2);
	FUNCTION(GetPhysicalDeviceFormatProperties2);
	FUNCTION(GetPhysicalDeviceImageFormatProperties2);
	FUNCTION(GetPhysicalDeviceExternalBufferProperties);
	FUNCTION(CreateDevice);
	FUNCTION(GetDeviceProcAddr);
	FUNCTION(DestroyInstance);
	/* It goes after the last of its devices, which can be later than the program that had both:
	 * the driver looks into it while it ends a device. */
	std::atomic<unsigned> users{1};
	/* For the windows of all programs: how many have it, and their device. */
	bool for_windows{};
	unsigned programs{1};
	Device *device{};
};

struct Device final {
	VkDevice handle{};
	FUNCTION(DestroyDevice);
	FUNCTION(AllocateMemory);
	FUNCTION(FreeMemory);
	FUNCTION(MapMemory);
	FUNCTION(CreateImage);
	FUNCTION(DestroyImage);
	FUNCTION(CreateBuffer);
	FUNCTION(CreateSemaphore);
	FUNCTION(CreateFence);
	FUNCTION(GetDeviceImageMemoryRequirements);
	FUNCTION(GetDeviceBufferMemoryRequirements);
	FUNCTION(GetImageSubresourceLayout);
	FUNCTION(GetDeviceQueue);
	FUNCTION(GetDeviceQueue2);
	FUNCTION(QueueSubmit);
	FUNCTION(QueueSubmit2);
	FUNCTION(QueueBindSparse);
	FUNCTION(QueueWaitIdle);
	FUNCTION(DeviceWaitIdle);
	FUNCTION(DestroyFence);
	FUNCTION(WaitForFences);
#undef FUNCTION
	/* How many programs have it, and what the first asked for. */
	unsigned programs{1};
	std::vector<std::string> wanted;
	/* A queue takes work from one thread at a time. */
	std::mutex queue_mutex;
	Instance *instance{};
	VkPhysicalDeviceMemoryProperties types{};
	/* The device itself goes when the last memory of its is gone. */
	std::atomic<unsigned> users{1};
};

struct State final {
	std::shared_mutex mutex;
	std::unordered_map<VkInstance, std::unique_ptr<Instance>> instances;
	std::unordered_map<VkPhysicalDevice, Instance *> physical;
	std::unordered_map<VkDevice, Device *> devices;
	std::unordered_map<VkQueue, Device *> queues;
	/* Everything that a guest's program may name by its VkDeviceMemory. */
	std::unordered_map<VkDeviceMemory, Block *> memory;
	DoorFigures figures;
	/* While the instance or the device for the windows is made. Before the other one. */
	std::mutex windows_mutex;
	Instance *for_windows{};
};

State &state()
{
	[[clang::no_destroy]] static State made;
	return made;
}

Instance *instance_of(VkPhysicalDevice physical)
{
	std::shared_lock lock{state().mutex};
	const auto found = state().physical.find(physical);
	return found == state().physical.end() ? nullptr : found->second;
}

Device &device_of(VkDevice device)
{
	std::shared_lock lock{state().mutex};
	return *state().devices.find(device)->second;
}

void leave(Instance *instance)
{
	if (instance->users.fetch_sub(1, std::memory_order_acq_rel) != 1)
		return;
	instance->DestroyInstance(instance->handle, nullptr);
	delete instance;
}

void leave(Device *device)
{
	if (device->users.fetch_sub(1, std::memory_order_acq_rel) != 1)
		return;
	device->DestroyDevice(device->handle, nullptr);
	leave(device->instance);
	delete device;
	bool last = false;
	{
		std::shared_lock lock{state().mutex};
		last = state().devices.empty();
	}
	if (last)
		lending::return_all();
}

template <typename Struct>
const Struct *find(const void *chain, VkStructureType type)
{
	for (auto *entry = static_cast<const VkBaseInStructure *>(chain); entry != nullptr;
	     entry = entry->pNext)
		if (entry->sType == type)
			return reinterpret_cast<const Struct *>(entry);
	return nullptr;
}

/* A picture of a film has an area for each. */
std::uint32_t areas_of(VkFormat format) noexcept
{
	switch (format) {
	case VK_FORMAT_G8_B8R8_2PLANE_420_UNORM:
		return 2;
	case VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM:
		return 3;
	default:
		return 1;
	}
}

/* How the driver orders what the guest calls linear. The CPU writes the films. */
VkImageTiling real_tiling(VkFormat format) noexcept
{
	return areas_of(format) > 1 ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL;
}

/* The receiver has decoded these structures from the guest's stream for this one call, so
 * they may change. */
void unlink(const void *head, std::initializer_list<VkStructureType> types)
{
	auto *before = const_cast<VkBaseOutStructure *>(
		static_cast<const VkBaseOutStructure *>(head));
	while (before->pNext != nullptr)
		if (std::ranges::find(types, before->pNext->sType) != types.end())
			before->pNext = before->pNext->pNext;
		else
			before = before->pNext;
}

/* --- what the driver can do ---------------------------------------------------------------- */

constexpr std::string_view added[] = {
	VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
	VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
	VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME,
	VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
};

/* With the first, the receiver would make all memory itself and let the driver take it; the
 * driver has none for that which the CPU and the GPU see the same way. The others are the
 * guest's own business. */
constexpr std::string_view hidden[] = {
	VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME,
	VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME,
	VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
	"VK_EXT_map_memory_placed",
	"VK_EXT_physical_device_drm",
	VK_KHR_SWAPCHAIN_EXTENSION_NAME,
};

bool is_one_of(std::span<const std::string_view> names, std::string_view name)
{
	return std::ranges::find(names, name) != names.end();
}

VKAPI_ATTR VkResult VKAPI_CALL list_extensions(VkPhysicalDevice physical, const char *layer,
	std::uint32_t *count, VkExtensionProperties *properties)
{
	const Instance *const instance = instance_of(physical);
	if (instance == nullptr)
		return VK_ERROR_INITIALIZATION_FAILED;
	std::uint32_t known = 0;
	VkResult result =
		instance->EnumerateDeviceExtensionProperties(physical, layer, &known, nullptr);
	std::vector<VkExtensionProperties> all(known);
	if (result == VK_SUCCESS)
		result = instance->EnumerateDeviceExtensionProperties(
			physical, layer, &known, all.data());
	if (result != VK_SUCCESS)
		return result;
	std::erase_if(all, [](const VkExtensionProperties &entry) {
		return is_one_of(hidden, entry.extensionName) || is_one_of(added, entry.extensionName);
	});
	for (const std::string_view name : added) {
		VkExtensionProperties entry{};
		std::memcpy(entry.extensionName, name.data(), name.size());
		/* The newest that any of them has is 2; the receiver takes less. */
		entry.specVersion = name == VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME ? 2 : 1;
		all.push_back(entry);
	}
	if (properties == nullptr) {
		*count = static_cast<std::uint32_t>(all.size());
		return VK_SUCCESS;
	}
	const std::uint32_t room = *count;
	*count = std::min(room, static_cast<std::uint32_t>(all.size()));
	std::copy_n(all.begin(), *count, properties);
	return *count < all.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

/* A program would have to ask for the CPU's cache to be cleaned for memory that is cached and
 * not coherent. Its requests do not come this far. */
void keep_coherent_types(VkPhysicalDeviceMemoryProperties &all)
{
	while (all.memoryTypeCount > 1) {
		const auto flags = all.memoryTypes[all.memoryTypeCount - 1].propertyFlags;
		if ((flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0 ||
		    (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0)
			break;
		--all.memoryTypeCount;
	}
}

VKAPI_ATTR void VKAPI_CALL describe_memory(
	VkPhysicalDevice physical, VkPhysicalDeviceMemoryProperties *properties)
{
	instance_of(physical)->GetPhysicalDeviceMemoryProperties(physical, properties);
	keep_coherent_types(*properties);
}

VKAPI_ATTR void VKAPI_CALL describe_memory2(
	VkPhysicalDevice physical, VkPhysicalDeviceMemoryProperties2 *properties)
{
	instance_of(physical)->GetPhysicalDeviceMemoryProperties2(physical, properties);
	keep_coherent_types(properties->memoryProperties);
}

constexpr VkExternalMemoryProperties shareable{
	.externalMemoryFeatures = VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT |
		VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT,
	.exportFromImportedHandleTypes = dma_buf,
	.compatibleHandleTypes = dma_buf,
};

VKAPI_ATTR void VKAPI_CALL describe_external_buffer(VkPhysicalDevice,
	const VkPhysicalDeviceExternalBufferInfo *info, VkExternalBufferProperties *properties)
{
	properties->externalMemoryProperties =
		info->handleType == dma_buf ? shareable : VkExternalMemoryProperties{};
}

VKAPI_ATTR void VKAPI_CALL describe_format(
	VkPhysicalDevice physical, VkFormat format, VkFormatProperties2 *properties)
{
	const Instance &instance = *instance_of(physical);
	/* The driver leaves alone what it does not know. */
	instance.GetPhysicalDeviceFormatProperties2(physical, format, properties);
	const VkFormatFeatureFlags features = properties->formatProperties.optimalTilingFeatures;
	const std::uint32_t entries = features != 0 ? 1 : 0, areas = areas_of(format);
	if (auto *const list = const_cast<VkDrmFormatModifierPropertiesListEXT *>(
			find<VkDrmFormatModifierPropertiesListEXT>(properties->pNext,
				VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT))) {
		if (list->pDrmFormatModifierProperties != nullptr &&
		    list->drmFormatModifierCount != 0 && entries != 0)
			list->pDrmFormatModifierProperties[0] = {linear, areas, features};
		list->drmFormatModifierCount = entries;
	}
	if (auto *const list = const_cast<VkDrmFormatModifierPropertiesList2EXT *>(
			find<VkDrmFormatModifierPropertiesList2EXT>(properties->pNext,
				VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_2_EXT))) {
		const auto *const more = find<VkFormatProperties3>(
			properties->pNext, VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3);
		if (list->pDrmFormatModifierProperties != nullptr &&
		    list->drmFormatModifierCount != 0 && entries != 0)
			list->pDrmFormatModifierProperties[0] = {linear, areas,
				more != nullptr ? more->optimalTilingFeatures : features};
		list->drmFormatModifierCount = entries;
	}
}

VKAPI_ATTR VkResult VKAPI_CALL describe_image_format(VkPhysicalDevice physical,
	const VkPhysicalDeviceImageFormatInfo2 *info, VkImageFormatProperties2 *properties)
{
	const auto *const external = find<VkPhysicalDeviceExternalImageFormatInfo>(
		info->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO);
	const bool shared = external != nullptr && external->handleType != 0;
	if (shared && external->handleType != dma_buf)
		return VK_ERROR_FORMAT_NOT_SUPPORTED;
	auto *const changed = const_cast<VkPhysicalDeviceImageFormatInfo2 *>(info);
	if (info->tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT) {
		const auto *const modifier = find<VkPhysicalDeviceImageDrmFormatModifierInfoEXT>(
			info->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT);
		if (modifier != nullptr && modifier->drmFormatModifier != linear)
			return VK_ERROR_FORMAT_NOT_SUPPORTED;
		changed->tiling = real_tiling(info->format);
	}
	unlink(info, {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT});
	const VkResult result = instance_of(physical)->GetPhysicalDeviceImageFormatProperties2(
		physical, info, properties);
	if (auto *const answer = const_cast<VkExternalImageFormatProperties *>(
			find<VkExternalImageFormatProperties>(properties->pNext,
				VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES)))
		answer->externalMemoryProperties =
			shared && result == VK_SUCCESS ? shareable : VkExternalMemoryProperties{};
	return result;
}

/* --- the devices --------------------------------------------------------------------------- */

VKAPI_ATTR VkResult VKAPI_CALL list_devices(
	VkInstance handle, std::uint32_t *count, VkPhysicalDevice *devices)
{
	Instance *instance{};
	{
		std::shared_lock lock{state().mutex};
		instance = state().instances.at(handle).get();
	}
	const VkResult result = instance->EnumeratePhysicalDevices(handle, count, devices);
	if (devices != nullptr && result >= VK_SUCCESS) {
		std::unique_lock lock{state().mutex};
		for (std::uint32_t i = 0; i < *count; ++i)
			state().physical[devices[i]] = instance;
	}
	return result;
}

VKAPI_ATTR VkResult VKAPI_CALL list_groups(
	VkInstance handle, std::uint32_t *count, VkPhysicalDeviceGroupProperties *groups)
{
	Instance *instance{};
	{
		std::shared_lock lock{state().mutex};
		instance = state().instances.at(handle).get();
	}
	const VkResult result = instance->EnumeratePhysicalDeviceGroups(handle, count, groups);
	if (groups != nullptr && result >= VK_SUCCESS) {
		std::unique_lock lock{state().mutex};
		for (std::uint32_t i = 0; i < *count; ++i)
			for (std::uint32_t k = 0; k < groups[i].physicalDeviceCount; ++k)
				state().physical[groups[i].physicalDevices[k]] = instance;
	}
	return result;
}

/* What a program wants of a device, to compare. */
std::vector<std::string> describe_wish(const VkDeviceCreateInfo &info)
{
	std::vector<std::string> wish;
	for (std::uint32_t i = 0; i < info.queueCreateInfoCount; ++i) {
		const auto &queue = info.pQueueCreateInfos[i];
		wish.push_back("queues " + std::to_string(queue.queueFamilyIndex) + ' ' +
			std::to_string(queue.queueCount) + ' ' + std::to_string(queue.flags));
	}
	const auto *features = info.pEnabledFeatures;
	for (auto *entry = static_cast<const VkBaseInStructure *>(info.pNext); entry != nullptr;
	     entry = entry->pNext) {
		wish.push_back("structure " + std::to_string(entry->sType));
		if (entry->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
			features = &reinterpret_cast<const VkPhysicalDeviceFeatures2 *>(entry)->features;
	}
	if (features != nullptr)
		wish.emplace_back(reinterpret_cast<const char *>(features), sizeof(*features));
	for (std::uint32_t i = 0; i < info.enabledExtensionCount; ++i)
		wish.emplace_back(info.ppEnabledExtensionNames[i]);
	return wish;
}

VKAPI_ATTR VkResult VKAPI_CALL create_device(VkPhysicalDevice physical,
	const VkDeviceCreateInfo *wanted, const VkAllocationCallbacks *, VkDevice *made)
{
	Instance &instance = *instance_of(physical);
	auto wish = describe_wish(*wanted);
	std::unique_lock windows_lock{state().windows_mutex, std::defer_lock};
	if (instance.for_windows) {
		windows_lock.lock();
		std::unique_lock lock{state().mutex};
		if (instance.device != nullptr && instance.device->wanted == wish) {
			++instance.device->programs;
			++state().figures.windows;
			*made = instance.device->handle;
			return VK_SUCCESS;
		}
	}
	VkDeviceCreateInfo info = *wanted;
	std::vector<const char *> names;
	for (std::uint32_t i = 0; i < info.enabledExtensionCount; ++i)
		if (!is_one_of(added, info.ppEnabledExtensionNames[i]))
			names.push_back(info.ppEnabledExtensionNames[i]);
	info.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
	info.ppEnabledExtensionNames = names.data();
	/* The driver's largest block for a device. */
	find_room(std::size_t{32} << 20);
	const VkResult result = instance.CreateDevice(physical, &info, nullptr, made);
	if (result != VK_SUCCESS) {
		(void)std::fprintf(stderr, "vulkan: a program gets no device (result %d)\n", result);
		std::unique_lock lock{state().mutex};
		++state().figures.refused;
		return result;
	}
	auto *const device = new Device;
	device->handle = *made;
	device->wanted = std::move(wish);
	device->instance = &instance;
	instance.users.fetch_add(1, std::memory_order_relaxed);
#define LOOK_UP(name) \
	device->name = reinterpret_cast<PFN_vk##name>(instance.GetDeviceProcAddr(*made, "vk" #name))
	LOOK_UP(DestroyDevice);
	LOOK_UP(AllocateMemory);
	LOOK_UP(FreeMemory);
	LOOK_UP(MapMemory);
	LOOK_UP(CreateImage);
	LOOK_UP(DestroyImage);
	LOOK_UP(CreateBuffer);
	LOOK_UP(CreateSemaphore);
	LOOK_UP(CreateFence);
	LOOK_UP(GetDeviceImageMemoryRequirements);
	LOOK_UP(GetDeviceBufferMemoryRequirements);
	LOOK_UP(GetImageSubresourceLayout);
	LOOK_UP(GetDeviceQueue);
	LOOK_UP(GetDeviceQueue2);
	LOOK_UP(QueueSubmit);
	LOOK_UP(QueueSubmit2);
	LOOK_UP(QueueBindSparse);
	LOOK_UP(QueueWaitIdle);
	LOOK_UP(DeviceWaitIdle);
	LOOK_UP(DestroyFence);
	LOOK_UP(WaitForFences);
#undef LOOK_UP
	instance.GetPhysicalDeviceMemoryProperties(physical, &device->types);
	std::unique_lock lock{state().mutex};
	state().devices[*made] = device;
	if (instance.for_windows) {
		++state().figures.windows;
		if (instance.device == nullptr)
			instance.device = device;
	}
	++state().figures.devices;
	++state().figures.devices_ever;
	return result;
}

VKAPI_ATTR void VKAPI_CALL destroy_device(VkDevice handle, const VkAllocationCallbacks *)
{
	if (handle == VK_NULL_HANDLE)
		return;
	Device *device{};
	{
		std::unique_lock lock{state().mutex};
		const auto entry = state().devices.find(handle);
		device = entry->second;
		if (device->instance->for_windows)
			--state().figures.windows;
		if (--device->programs != 0)
			return;
		if (device->instance->device == device)
			device->instance->device = nullptr;
		std::erase_if(state().queues,
			[&](const auto &known) { return known.second == device; });
		state().devices.erase(entry);
		--state().figures.devices;
	}
	leave(device);
}

VKAPI_ATTR void VKAPI_CALL destroy_instance(VkInstance handle, const VkAllocationCallbacks *)
{
	std::unique_ptr<Instance> gone;
	{
		std::unique_lock lock{state().mutex};
		const auto entry = state().instances.find(handle);
		if (entry == state().instances.end() || --entry->second->programs != 0)
			return;
		if (state().for_windows == entry->second.get())
			state().for_windows = nullptr;
		gone = std::move(entry->second);
		state().instances.erase(entry);
		std::erase_if(state().physical,
			[&](const auto &known) { return known.second == gone.get(); });
	}
	leave(gone.release());
}

/* --- the queues ----------------------------------------------------------------------------- */

void know(VkQueue queue, Device &device)
{
	std::unique_lock lock{state().mutex};
	state().queues[queue] = &device;
}

Device &device_of(VkQueue queue)
{
	std::shared_lock lock{state().mutex};
	return *state().queues.find(queue)->second;
}

VKAPI_ATTR void VKAPI_CALL find_queue(
	VkDevice handle, std::uint32_t family, std::uint32_t index, VkQueue *queue)
{
	Device &device = device_of(handle);
	device.GetDeviceQueue(handle, family, index, queue);
	know(*queue, device);
}

VKAPI_ATTR void VKAPI_CALL find_queue2(
	VkDevice handle, const VkDeviceQueueInfo2 *info, VkQueue *queue)
{
	Device &device = device_of(handle);
	device.GetDeviceQueue2(handle, info, queue);
	know(*queue, device);
}

VKAPI_ATTR VkResult VKAPI_CALL submit(
	VkQueue queue, std::uint32_t count, const VkSubmitInfo *work, VkFence fence)
{
	Device &device = device_of(queue);
	const std::lock_guard lock{device.queue_mutex};
	return device.QueueSubmit(queue, count, work, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL submit2(
	VkQueue queue, std::uint32_t count, const VkSubmitInfo2 *work, VkFence fence)
{
	Device &device = device_of(queue);
	const std::lock_guard lock{device.queue_mutex};
	return device.QueueSubmit2(queue, count, work, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL bind_sparse(
	VkQueue queue, std::uint32_t count, const VkBindSparseInfo *work, VkFence fence)
{
	Device &device = device_of(queue);
	const std::lock_guard lock{device.queue_mutex};
	return device.QueueBindSparse(queue, count, work, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL wait_for_queue(VkQueue queue)
{
	Device &device = device_of(queue);
	const std::lock_guard lock{device.queue_mutex};
	return device.QueueWaitIdle(queue);
}

/* For what one program did. Others may go on meanwhile. */
VKAPI_ATTR VkResult VKAPI_CALL wait_for_device(VkDevice handle)
{
	Device &device = device_of(handle);
	std::vector<VkQueue> queues;
	{
		std::shared_lock lock{state().mutex};
		if (device.programs > 1)
			for (const auto &[queue, owner] : state().queues)
				if (owner == &device)
					queues.push_back(queue);
	}
	if (queues.empty()) {
		const std::lock_guard lock{device.queue_mutex};
		return device.DeviceWaitIdle(handle);
	}
	constexpr VkFenceCreateInfo info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
	VkResult result = VK_SUCCESS;
	for (const VkQueue queue : queues) {
		VkFence done{};
		if (const VkResult made = device.CreateFence(handle, &info, nullptr, &done);
		    made != VK_SUCCESS)
			return made;
		VkResult waited{};
		{
			const std::lock_guard lock{device.queue_mutex};
			waited = device.QueueSubmit(queue, 0, nullptr, done);
		}
		if (waited == VK_SUCCESS)
			waited = device.WaitForFences(handle, 1, &done, VK_TRUE, ~std::uint64_t{});
		device.DestroyFence(handle, done, nullptr);
		if (waited != VK_SUCCESS)
			result = waited;
	}
	return result;
}

/* In MiB. Takes it for a moment, so only for a line in the log. */
std::size_t largest_piece()
{
	std::size_t known = 0;
	for (std::size_t step = 1024; step != 0; step /= 2)
		if (void *const piece = std::malloc((known + step) << 20); piece != nullptr) {
			known += step;
			std::free(piece);
		}
	return known;
}

/* --- the memory ---------------------------------------------------------------------------- */

Block *block_of(VkDeviceMemory memory)
{
	std::shared_lock lock{state().mutex};
	const auto found = state().memory.find(memory);
	return found == state().memory.end() ? nullptr : found->second;
}

/* Before the driver can give its number to other memory. */
void forget(const Block &gone)
{
	std::unique_lock lock{state().mutex};
	state().memory.erase(reinterpret_cast<VkDeviceMemory>(gone.memory));
	state().figures.memory -= gone.size;
}

/* Whether Linux lends the memory for this. Waits for it. */
bool borrow(std::size_t size, bool visible)
{
	if (size < smallest_borrowed(visible) || (visible && !can_borrow_visible()))
		return false;
	/* The driver puts what only the GPU sees together from pieces. */
	return lending::prepare(size, visible);
}

VKAPI_ATTR VkResult VKAPI_CALL allocate(VkDevice handle, const VkMemoryAllocateInfo *info,
	const VkAllocationCallbacks *, VkDeviceMemory *made)
{
	Device &device = device_of(handle);
	if (const auto *const import = find<VkImportMemoryFdInfoKHR>(
			info->pNext, VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR);
	    import != nullptr && import->handleType != 0) {
		Block *const block = described(import->fd);
		if (block == nullptr)
			return VK_ERROR_INVALID_EXTERNAL_HANDLE;
		if (block->memory == 0) {
			drop(*block);
			return VK_ERROR_INVALID_EXTERNAL_HANDLE;
		}
		/* What described() held stays held until free_memory(). */
		*made = reinterpret_cast<VkDeviceMemory>(block->memory);
		(void)venus_close(import->fd);
		std::unique_lock lock{state().mutex};
		state().memory[*made] = block;
		return VK_SUCCESS;
	}

	const bool shared = find<VkExportMemoryAllocateInfo>(
		info->pNext, VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO) != nullptr;
	const bool visible = (device.types.memoryTypes[info->memoryTypeIndex].propertyFlags &
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
	unlink(info, {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
		VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR});
	/* A picture's own memory can be compressed, which others could not read. */
	if (shared && !visible)
		unlink(info, {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO});
	auto *const block = new Block;
	VkMemoryAllocateInfo real = *info;
	/* The guest maps whole pages, and the kernel's graphics driver whole 16 KiB. */
	if (visible)
		real.allocationSize = (real.allocationSize + window_alignment - 1) &
			~VkDeviceSize{window_alignment - 1};
	const bool borrowed = borrow(real.allocationSize, visible);
	if (!borrowed)
		find_room(real.allocationSize);
	VkImportMemoryHostPointerInfoEXT pages{};
	if (visible && window_memory_is_separate()) {
		/* The test host: the guest can have only what is in the window's memory. */
		if (borrowed && (block->pointer = lending::take(real.allocationSize)) != nullptr)
			std::memset(block->pointer, 0, real.allocationSize);
		else
			block->pointer = allocate_window_memory(real.allocationSize);
		pages.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
		pages.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
		pages.pHostPointer = block->pointer;
		pages.pNext = real.pNext;
		real.pNext = &pages;
	}
	VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
	if (!visible || !window_memory_is_separate() || block->pointer != nullptr) {
		std::optional<Borrowing> borrowing;
		if (borrowed)
			borrowing.emplace();
		result = device.AllocateMemory(handle, &real, nullptr, made);
		borrowing.reset();
		if (result != VK_SUCCESS && borrowed) {
			static std::atomic<unsigned> said;
			if (said.fetch_add(1, std::memory_order_relaxed) < 8)
				(void)std::fprintf(stderr, "vulkan: %llu KiB of memory of type %u could not be "
					"borrowed (result %d)\n",
					static_cast<unsigned long long>(real.allocationSize >> 10),
					info->memoryTypeIndex, result);
			result = device.AllocateMemory(handle, &real, nullptr, made);
		}
	}
	void *pointer = block->pointer;
	if (result == VK_SUCCESS && visible) {
		result = device.MapMemory(handle, *made, 0, VK_WHOLE_SIZE, 0, &pointer);
		if (result != VK_SUCCESS)
			device.FreeMemory(handle, *made, nullptr);
	}
	if (result != VK_SUCCESS) {
		if (block->pointer != nullptr && !lending::give(block->pointer))
			free_window_memory(block->pointer, real.allocationSize);
		delete block;
		std::unique_lock lock{state().mutex};
		if (state().figures.refused++ < 8)
			(void)std::fprintf(stderr, "vulkan: no %llu KiB of memory of type %u (result %d); the "
				"largest free piece has %zu MiB, the programs have %llu\n",
				static_cast<unsigned long long>(real.allocationSize >> 10),
				info->memoryTypeIndex, result, largest_piece(),
				static_cast<unsigned long long>(state().figures.memory >> 20));
		return result;
	}
	block->pointer = static_cast<std::byte *>(pointer);
	block->size = real.allocationSize;
	block->memory = reinterpret_cast<std::uint64_t>(*made);
	block->memory_type = info->memoryTypeIndex;
	device.users.fetch_add(1, std::memory_order_relaxed);
	block->release = [owner = &device](Block &gone) {
		forget(gone);
		owner->FreeMemory(owner->handle, reinterpret_cast<VkDeviceMemory>(gone.memory),
			nullptr);
		if (gone.pointer != nullptr && window_memory_is_separate() &&
		    !lending::give(gone.pointer))
			free_window_memory(gone.pointer, gone.size);
		leave(owner);
	};
	std::unique_lock lock{state().mutex};
	state().memory[*made] = block;
	state().figures.memory += block->size;
	return result;
}

VKAPI_ATTR void VKAPI_CALL free_memory(
	VkDevice, VkDeviceMemory memory, const VkAllocationCallbacks *)
{
	if (memory == VK_NULL_HANDLE)
		return;
	if (Block *const block = block_of(memory); block != nullptr)
		drop(*block);
}

VKAPI_ATTR VkResult VKAPI_CALL export_memory(
	VkDevice, const VkMemoryGetFdInfoKHR *info, int *descriptor)
{
	Block *const block = block_of(info->memory);
	if (block == nullptr || info->handleType != dma_buf)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	*descriptor = describe(*block);
	return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL describe_descriptor(VkDevice,
	VkExternalMemoryHandleTypeFlagBits type, int descriptor, VkMemoryFdPropertiesKHR *properties)
{
	Block *const block = type == dma_buf ? described(descriptor) : nullptr;
	if (block == nullptr)
		return VK_ERROR_INVALID_EXTERNAL_HANDLE;
	properties->memoryTypeBits = block->memory != 0 ? 1U << block->memory_type : 0;
	drop(*block);
	return VK_SUCCESS;
}

/* --- the images and buffers ---------------------------------------------------------------- */

/* True for one that others see too. */
bool make_ordinary(const VkImageCreateInfo *info)
{
	auto *const changed = const_cast<VkImageCreateInfo *>(info);
	const bool shared = info->tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
	if (shared)
		changed->tiling = real_tiling(info->format);
	unlink(info, {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
		VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT,
		VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT});
	return shared;
}

VKAPI_ATTR VkResult VKAPI_CALL create_image(VkDevice handle, const VkImageCreateInfo *info,
	const VkAllocationCallbacks *, VkImage *made)
{
	Device &device = device_of(handle);
	const bool shared = make_ordinary(info);
	const VkResult result = device.CreateImage(handle, info, nullptr, made);
	if (shared) {
		std::unique_lock lock{state().mutex};
		if (state().figures.shared_images++ < 4 || result != VK_SUCCESS)
			(void)std::fprintf(stderr,
				"vulkan: a picture for the screen: %ux%u, format %d, usage %#x (result %d)\n",
				info->extent.width, info->extent.height, info->format, info->usage, result);
	}
	return result;
}

VKAPI_ATTR void VKAPI_CALL describe_image_memory(VkDevice handle,
	const VkDeviceImageMemoryRequirements *info, VkMemoryRequirements2 *needed)
{
	(void)make_ordinary(info->pCreateInfo);
	auto *const changed = const_cast<VkDeviceImageMemoryRequirements *>(info);
	if (changed->planeAspect >= VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT)
		changed->planeAspect = VK_IMAGE_ASPECT_COLOR_BIT;
	device_of(handle).GetDeviceImageMemoryRequirements(handle, info, needed);
}

VKAPI_ATTR VkResult VKAPI_CALL describe_modifier(
	VkDevice, VkImage, VkImageDrmFormatModifierPropertiesEXT *properties)
{
	properties->drmFormatModifier = linear;
	return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL describe_layout(VkDevice handle, VkImage image,
	const VkImageSubresource *part, VkSubresourceLayout *layout)
{
	VkImageSubresource real = *part;
	/* Only one with several areas has a second. */
	if (real.aspectMask >= VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT)
		real.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	device_of(handle).GetImageSubresourceLayout(handle, image, &real, layout);
}

VKAPI_ATTR VkResult VKAPI_CALL create_buffer(VkDevice handle, const VkBufferCreateInfo *info,
	const VkAllocationCallbacks *, VkBuffer *made)
{
	unlink(info, {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO});
	return device_of(handle).CreateBuffer(handle, info, nullptr, made);
}

VKAPI_ATTR void VKAPI_CALL describe_buffer_memory(VkDevice handle,
	const VkDeviceBufferMemoryRequirements *info, VkMemoryRequirements2 *needed)
{
	unlink(info->pCreateInfo, {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO});
	device_of(handle).GetDeviceBufferMemoryRequirements(handle, info, needed);
}

VKAPI_ATTR VkResult VKAPI_CALL create_semaphore(VkDevice handle,
	const VkSemaphoreCreateInfo *info, const VkAllocationCallbacks *, VkSemaphore *made)
{
	unlink(info, {VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO});
	return device_of(handle).CreateSemaphore(handle, info, nullptr, made);
}

VKAPI_ATTR VkResult VKAPI_CALL create_fence(VkDevice handle, const VkFenceCreateInfo *info,
	const VkAllocationCallbacks *, VkFence *made)
{
	unlink(info, {VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO});
	return device_of(handle).CreateFence(handle, info, nullptr, made);
}

/* --- the way in ---------------------------------------------------------------------------- */

struct Entry final {
	std::string_view name;
	PFN_vkVoidFunction function;
};

template <typename Function>
PFN_vkVoidFunction plain(Function *function)
{
	return reinterpret_cast<PFN_vkVoidFunction>(function);
}

PFN_vkVoidFunction of(std::span<const Entry> entries, std::string_view name)
{
	const auto found = std::ranges::find(entries, name, &Entry::name);
	return found == entries.end() ? nullptr : found->function;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL find_in_device(VkDevice handle, const char *name)
{
	static const Entry entries[] = {
		{"vkDestroyDevice", plain(destroy_device)},
		{"vkAllocateMemory", plain(allocate)},
		{"vkFreeMemory", plain(free_memory)},
		{"vkGetMemoryFdKHR", plain(export_memory)},
		{"vkGetMemoryFdPropertiesKHR", plain(describe_descriptor)},
		{"vkCreateImage", plain(create_image)},
		{"vkCreateBuffer", plain(create_buffer)},
		{"vkCreateSemaphore", plain(create_semaphore)},
		{"vkCreateFence", plain(create_fence)},
		{"vkGetDeviceImageMemoryRequirements", plain(describe_image_memory)},
		{"vkGetDeviceImageMemoryRequirementsKHR", plain(describe_image_memory)},
		{"vkGetDeviceBufferMemoryRequirements", plain(describe_buffer_memory)},
		{"vkGetDeviceBufferMemoryRequirementsKHR", plain(describe_buffer_memory)},
		{"vkGetImageDrmFormatModifierPropertiesEXT", plain(describe_modifier)},
		{"vkGetImageSubresourceLayout", plain(describe_layout)},
		{"vkGetDeviceQueue", plain(find_queue)},
		{"vkGetDeviceQueue2", plain(find_queue2)},
		{"vkQueueSubmit", plain(submit)},
		{"vkQueueSubmit2", plain(submit2)},
		{"vkQueueSubmit2KHR", plain(submit2)},
		{"vkQueueBindSparse", plain(bind_sparse)},
		{"vkQueueWaitIdle", plain(wait_for_queue)},
		{"vkDeviceWaitIdle", plain(wait_for_device)},
	};
	if (const auto own = of(entries, name); own != nullptr)
		return own;
	std::shared_lock lock{state().mutex};
	Instance &instance = *state().instances.begin()->second;
	return instance.GetDeviceProcAddr(handle, name);
}

VKAPI_ATTR VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo *info,
	const VkAllocationCallbacks *, VkInstance *made)
{
	const auto *const program = info->pApplicationInfo;
	const bool for_windows = program != nullptr && program->pApplicationName != nullptr &&
		program->pApplicationName == windows;
	std::unique_lock windows_lock{state().windows_mutex, std::defer_lock};
	if (for_windows) {
		windows_lock.lock();
		std::unique_lock lock{state().mutex};
		if (state().for_windows != nullptr) {
			++state().for_windows->programs;
			*made = state().for_windows->handle;
			return VK_SUCCESS;
		}
	}
	const VkResult result = reinterpret_cast<PFN_vkCreateInstance>(
		driver(nullptr, "vkCreateInstance"))(info, nullptr, made);
	if (result != VK_SUCCESS) {
		(void)std::fprintf(stderr, "vulkan: no instance (result %d)\n", result);
		return result;
	}
	auto instance = std::make_unique<Instance>();
	instance->handle = *made;
#define LOOK_UP(name) \
	instance->name = reinterpret_cast<PFN_vk##name>(driver(*made, "vk" #name))
	LOOK_UP(EnumeratePhysicalDevices);
	LOOK_UP(EnumeratePhysicalDeviceGroups);
	LOOK_UP(EnumerateDeviceExtensionProperties);
	LOOK_UP(GetPhysicalDeviceMemoryProperties);
	LOOK_UP(GetPhysicalDeviceMemoryProperties2);
	LOOK_UP(GetPhysicalDeviceFormatProperties2);
	LOOK_UP(GetPhysicalDeviceImageFormatProperties2);
	LOOK_UP(GetPhysicalDeviceExternalBufferProperties);
	LOOK_UP(CreateDevice);
	LOOK_UP(GetDeviceProcAddr);
	LOOK_UP(DestroyInstance);
#undef LOOK_UP
	instance->for_windows = for_windows;
	std::unique_lock lock{state().mutex};
	if (for_windows)
		state().for_windows = instance.get();
	state().instances[*made] = std::move(instance);
	return result;
}

} // namespace

void set_driver(void *get_instance_proc_addr) noexcept
{
	driver = reinterpret_cast<PFN_vkGetInstanceProcAddr>(get_instance_proc_addr);
}

Block *lend(std::uint64_t memory, std::uint32_t type, std::size_t size,
	std::function<void()> release)
{
	auto *const block = new Block;
	block->memory = memory;
	block->memory_type = type;
	block->size = size;
	block->release = [done = std::move(release)](Block &gone) {
		forget(gone);
		done();
	};
	std::unique_lock lock{state().mutex};
	state().figures.memory += size;
	return block;
}

Film lend_film(bool pairs, unsigned width, unsigned height)
{
	Device *device{};
	{
		std::shared_lock lock{state().mutex};
		if (state().devices.empty())
			return {};
		device = state().devices.begin()->second;
		device->users.fetch_add(1, std::memory_order_relaxed);
	}
	const VkImageCreateInfo info{
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType = VK_IMAGE_TYPE_2D,
		.format = pairs ? VK_FORMAT_G8_B8R8_2PLANE_420_UNORM : VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM,
		.extent = {width, height, 1},
		.mipLevels = 1,
		.arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.tiling = VK_IMAGE_TILING_LINEAR,
		.usage = VK_IMAGE_USAGE_SAMPLED_BIT,
	};
	Film film;
	VkImage image{};
	VkMemoryRequirements2 needed{.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
	VkResult result = device->CreateImage(device->handle, &info, nullptr, &image);
	if (result == VK_SUCCESS) {
		for (std::uint32_t i = 0; i < areas_of(info.format); ++i) {
			const VkImageSubresource part{
				static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_PLANE_0_BIT << i), 0, 0};
			VkSubresourceLayout layout{};
			device->GetImageSubresourceLayout(device->handle, image, &part, &layout);
			film.areas.at(i) = {layout.offset, layout.rowPitch};
		}
		device->DestroyImage(device->handle, image, nullptr);
		const VkDeviceImageMemoryRequirements question{
			.sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS, .pCreateInfo = &info};
		device->GetDeviceImageMemoryRequirements(device->handle, &question, &needed);
	}
	constexpr VkMemoryPropertyFlags wanted =
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	std::uint32_t type = 0;
	while (type < device->types.memoryTypeCount &&
		((needed.memoryRequirements.memoryTypeBits >> type & 1U) == 0 ||
			(device->types.memoryTypes[type].propertyFlags & wanted) != wanted))
		++type;
	const std::size_t size = needed.memoryRequirements.size;
	VkDeviceMemory memory{};
	void *pointer{};
	if (result == VK_SUCCESS)
		result = type == device->types.memoryTypeCount ? VK_ERROR_FEATURE_NOT_PRESENT : [&] {
			const VkMemoryAllocateInfo all{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
				.allocationSize = size, .memoryTypeIndex = type};
			return device->AllocateMemory(device->handle, &all, nullptr, &memory);
		}();
	if (result == VK_SUCCESS)
		result = device->MapMemory(device->handle, memory, 0, VK_WHOLE_SIZE, 0, &pointer);
	static std::atomic<unsigned> said;
	if (result != VK_SUCCESS || said.fetch_add(1, std::memory_order_relaxed) == 0)
		(void)std::fprintf(stderr, "vulkan: a film's picture of %ux%u%s: %zu KiB, %zu bytes in a row "
			"(result %d)\n", width, height, pairs ? ", colours in pairs" : "", size >> 10,
			film.areas[0].stride, result);
	if (result != VK_SUCCESS) {
		if (memory != VK_NULL_HANDLE)
			device->FreeMemory(device->handle, memory, nullptr);
		leave(device);
		return {};
	}
	film.block = lend(reinterpret_cast<std::uint64_t>(memory), type, size, [device, memory] {
		device->FreeMemory(device->handle, memory, nullptr);
		leave(device);
	});
	film.block->pointer = static_cast<std::byte *>(pointer);
	return film;
}

DoorFigures door_figures() noexcept
{
	std::shared_lock lock{state().mutex};
	return state().figures;
}

} // namespace ouncarium::venus

/* The receiver's vkGetInstanceProcAddr (runtime/venus/include/port.h). */
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL venus_door(
	VkInstance instance, const char *name)
{
	using namespace ouncarium::venus;
	static const Entry entries[] = {
		{"vkGetInstanceProcAddr", plain(venus_door)},
		{"vkGetDeviceProcAddr", plain(find_in_device)},
		{"vkCreateInstance", plain(create_instance)},
		{"vkDestroyInstance", plain(destroy_instance)},
		{"vkEnumeratePhysicalDevices", plain(list_devices)},
		{"vkEnumeratePhysicalDeviceGroups", plain(list_groups)},
		{"vkEnumeratePhysicalDeviceGroupsKHR", plain(list_groups)},
		{"vkEnumerateDeviceExtensionProperties", plain(list_extensions)},
		{"vkGetPhysicalDeviceMemoryProperties", plain(describe_memory)},
		{"vkGetPhysicalDeviceMemoryProperties2", plain(describe_memory2)},
		{"vkGetPhysicalDeviceMemoryProperties2KHR", plain(describe_memory2)},
		{"vkGetPhysicalDeviceFormatProperties2", plain(describe_format)},
		{"vkGetPhysicalDeviceFormatProperties2KHR", plain(describe_format)},
		{"vkGetPhysicalDeviceImageFormatProperties2", plain(describe_image_format)},
		{"vkGetPhysicalDeviceImageFormatProperties2KHR", plain(describe_image_format)},
		{"vkGetPhysicalDeviceExternalBufferProperties", plain(describe_external_buffer)},
		{"vkGetPhysicalDeviceExternalBufferPropertiesKHR", plain(describe_external_buffer)},
		{"vkCreateDevice", plain(create_device)},
	};
	if (const auto own = of(entries, name); own != nullptr)
		return own;
	return driver == nullptr ? nullptr : driver(instance, name);
}
