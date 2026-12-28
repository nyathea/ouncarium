// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/venus/borrow_check.hpp"

#include "uml_ounce_host.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <bit>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace ouncarium::venus {
namespace {

constexpr auto host = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;

double milliseconds(unsigned long long since)
{
	return static_cast<double>(ounce_monotonic_ns() - since) / 1e6;
}

} // namespace

bool check_borrowing(void *get_instance_proc_addr, std::span<std::byte> memory,
	const std::function<void(const std::string &)> &say)
{
	const auto find = reinterpret_cast<PFN_vkGetInstanceProcAddr>(get_instance_proc_addr);
	VkInstance instance{};
	VkDevice device{};
	const auto tell = [&](const char *format, auto... values) {
		char text[240];
		(void)std::snprintf(text, sizeof(text), format, values...);
		say(text);
	};
#define FUNCTION(name) const auto name = reinterpret_cast<PFN_vk##name>(find(instance, "vk" #name))
	FUNCTION(CreateInstance);
	VkApplicationInfo program{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
		.pApplicationName = "ouncarium", .apiVersion = VK_API_VERSION_1_3};
	const VkInstanceCreateInfo instance_info{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pApplicationInfo = &program};
	if (CreateInstance == nullptr ||
	    CreateInstance(&instance_info, nullptr, &instance) != VK_SUCCESS) {
		say("borrowed memory: no Vulkan");
		return false;
	}
	FUNCTION(DestroyInstance);
	FUNCTION(EnumeratePhysicalDevices);
	FUNCTION(GetPhysicalDeviceMemoryProperties);
	FUNCTION(CreateDevice);
	FUNCTION(DestroyDevice);
	FUNCTION(GetDeviceQueue);
	FUNCTION(GetMemoryHostPointerPropertiesEXT);
	FUNCTION(AllocateMemory);
	FUNCTION(FreeMemory);
	FUNCTION(MapMemory);
	FUNCTION(InvalidateMappedMemoryRanges);
	FUNCTION(CreateBuffer);
	FUNCTION(DestroyBuffer);
	FUNCTION(BindBufferMemory);
	FUNCTION(GetBufferMemoryRequirements);
	FUNCTION(GetDeviceImageMemoryRequirements);
	FUNCTION(CreateCommandPool);
	FUNCTION(DestroyCommandPool);
	FUNCTION(AllocateCommandBuffers);
	FUNCTION(BeginCommandBuffer);
	FUNCTION(CmdFillBuffer);
	FUNCTION(CmdPipelineBarrier);
	FUNCTION(EndCommandBuffer);
	FUNCTION(QueueSubmit);
	FUNCTION(QueueWaitIdle);
#undef FUNCTION
	std::uint32_t count = 1;
	VkPhysicalDevice physical{};
	(void)EnumeratePhysicalDevices(instance, &count, &physical);
	const float priority = 1;
	const VkDeviceQueueCreateInfo queue_info{
		.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
		.pQueuePriorities = &priority};
	const char *const extension = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
	const VkDeviceCreateInfo device_info{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
		.queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
		.enabledExtensionCount = 1, .ppEnabledExtensionNames = &extension};
	VkResult result = physical == nullptr ? VK_ERROR_INITIALIZATION_FAILED :
		CreateDevice(physical, &device_info, nullptr, &device);
	if (result != VK_SUCCESS) {
		tell("borrowed memory: no device that takes any (result %d)", result);
		DestroyInstance(instance, nullptr);
		return false;
	}
	VkPhysicalDeviceMemoryProperties types{};
	GetPhysicalDeviceMemoryProperties(physical, &types);
	std::string kinds;
	for (std::uint32_t type = 0; type < types.memoryTypeCount; ++type) {
		char text[16];
		(void)std::snprintf(text, sizeof(text), " %#x", types.memoryTypes[type].propertyFlags);
		kinds += text;
	}
	VkMemoryHostPointerPropertiesEXT usable{
		.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
	result = GetMemoryHostPointerPropertiesEXT(device, host, memory.data(), &usable);
	/* What programs draw into, which is most of what they need. */
	const VkImageCreateInfo image{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
		.extent = {1280, 720, 1}, .mipLevels = 1, .arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
		.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
	const VkDeviceImageMemoryRequirements question{
		.sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS, .pCreateInfo = &image};
	VkMemoryRequirements2 picture{.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
	GetDeviceImageMemoryRequirements(device, &question, &picture);
	tell("borrowed memory: asked, result %d, types %#x; pictures take %#x; the types are%s", result,
		usable.memoryTypeBits, picture.memoryRequirements.memoryTypeBits, kinds.c_str());

	VkQueue queue{};
	GetDeviceQueue(device, 0, 0, &queue);
	VkCommandPool pool{};
	const VkCommandPoolCreateInfo pool_info{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	(void)CreateCommandPool(device, &pool_info, nullptr, &pool);
	/* First the driver's own memory, to compare the speed, then the borrowed. */
	const auto fill = [&](bool borrowed, std::uint32_t type) {
		constexpr std::uint32_t value = 0x5a17c3e9;
		constexpr unsigned rounds = 16;
		const char *const name = borrowed ? "borrowed memory" : "the driver's memory";
		const VkExternalMemoryBufferCreateInfo outside{
			.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = host};
		const VkBufferCreateInfo buffer_info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
			.pNext = borrowed ? &outside : nullptr, .size = memory.size(),
			.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
		VkBuffer buffer{};
		VkDeviceMemory held{};
		VkResult now = CreateBuffer(device, &buffer_info, nullptr, &buffer);
		if (now != VK_SUCCESS) {
			tell("%s: no buffer (result %d): WRONG", name, now);
			return false;
		}
		VkMemoryRequirements needs{};
		GetBufferMemoryRequirements(device, buffer, &needs);
		const VkImportMemoryHostPointerInfoEXT pages{
			.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
			.handleType = host, .pHostPointer = memory.data()};
		const VkMemoryAllocateInfo wanted{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
			.pNext = borrowed ? &pages : nullptr,
			.allocationSize = borrowed ? memory.size() : needs.size, .memoryTypeIndex = type};
		auto start = ounce_monotonic_ns();
		now = AllocateMemory(device, &wanted, nullptr, &held);
		const double taking = milliseconds(start);
		if (now == VK_SUCCESS)
			now = BindBufferMemory(device, buffer, held, 0);
		VkCommandBuffer commands{};
		const VkCommandBufferAllocateInfo commands_info{
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
			.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
		if (now == VK_SUCCESS)
			now = AllocateCommandBuffers(device, &commands_info, &commands);
		if (now != VK_SUCCESS) {
			tell("%s: not taken (result %d): WRONG", name, now);
			FreeMemory(device, held, nullptr);
			DestroyBuffer(device, buffer, nullptr);
			return false;
		}
		const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
			.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
		(void)BeginCommandBuffer(commands, &begin);
		for (unsigned round = 0; round < rounds; ++round) {
			CmdFillBuffer(commands, buffer, 0, VK_WHOLE_SIZE, value - (rounds - 1 - round));
			const VkMemoryBarrier barrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
				.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
				.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT};
			CmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0,
				nullptr, 0, nullptr);
		}
		(void)EndCommandBuffer(commands);
		const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
			.pCommandBuffers = &commands};
		start = ounce_monotonic_ns();
		now = QueueSubmit(queue, 1, &submit, VK_NULL_HANDLE);
		if (now == VK_SUCCESS)
			now = QueueWaitIdle(queue);
		const double filling = milliseconds(start);
		std::size_t wrong = 0;
		if (borrowed && now == VK_SUCCESS) {
			void *address{};
			(void)MapMemory(device, held, 0, VK_WHOLE_SIZE, 0, &address);
			const VkMappedMemoryRange range{.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
				.memory = held, .size = VK_WHOLE_SIZE};
			(void)InvalidateMappedMemoryRanges(device, 1, &range);
			const auto *const words = reinterpret_cast<const std::uint32_t *>(memory.data());
			for (std::size_t index = 0; index < memory.size() / sizeof(value); ++index)
				wrong += words[index] != value;
		}
		start = ounce_monotonic_ns();
		FreeMemory(device, held, nullptr);
		const double giving = milliseconds(start);
		DestroyBuffer(device, buffer, nullptr);
		const bool good = now == VK_SUCCESS && wrong == 0;
		tell("%s: %zu MiB taken in %.1f ms, filled with %.1f GB/s, given back in %.1f ms; result %d, "
			"%zu words are not what they should be: %s", name, memory.size() >> 20, taking,
			static_cast<double>(memory.size()) * rounds / filling / 1e6, giving, now, wrong,
			good ? "right" : "WRONG");
		return good;
	};
	bool good = fill(false, 0);
	if (usable.memoryTypeBits != 0)
		good = fill(true, static_cast<std::uint32_t>(std::countr_zero(usable.memoryTypeBits))) &&
			good;
	else
		good = false;
	DestroyCommandPool(device, pool, nullptr);
	DestroyDevice(device, nullptr);
	DestroyInstance(instance, nullptr);
	return good;
}

} // namespace ouncarium::venus
