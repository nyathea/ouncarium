// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/devices/gpu.hpp"
#include "runtime/devices/gpu_layers.hpp"
#include "runtime/kernel/window.hpp"

#include "device/gpu/protocol.hpp"
#include "uml_ounce_host.h"
#include "virgl_hw.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <utility>

namespace ouncarium::devices {
namespace {

using namespace uml::gpu::protocol;

constexpr unsigned queue_entries = 256;

template<typename Body>
bool read_body(const Request &request, Body &body)
{
	return request.read(0, std::as_writable_bytes(std::span{&body, 1})) == sizeof(body);
}

/* Answers with `body`, whose header takes the fence of the request. */
template<typename Body>
std::size_t answer(const Request &request, const GpuControlHeader &asked,
	std::uint32_t type, Body &body)
{
	auto &header = [&body]() -> GpuControlHeader & {
		if constexpr (std::is_same_v<Body, GpuControlHeader>)
			return body;
		else
			return body.header;
	}();
	header = {.type = type, .flags = asked.flags & (gpuFlagFence | gpuFlagInfoRingIndex),
		.fenceId = asked.fenceId, .contextId = asked.contextId,
		.ringIndex = asked.ringIndex, .padding = {}};
	return request.write(0, std::as_bytes(std::span{&body, 1}));
}

constexpr std::uint32_t code(GpuResponse response)
{
	return static_cast<std::uint32_t>(response);
}

constexpr std::uint32_t code(bool good, GpuResponse otherwise)
{
	return code(good ? GpuResponse::okNoData : otherwise);
}

} // namespace

Gpu::Gpu(ScreenSize screen, std::shared_ptr<graphics::Renderer> renderer)
	: Device{virtioGpuDeviceId, gpuQueueCount, queue_entries,
		  virtioGpuFeatureVirgl | virtioGpuFeatureContextInit | gpu_feature_layers |
			  (renderer->vulkan() != nullptr ? virtioGpuFeatureResourceBlob : 0)},
	  screen_{screen}, renderer_{std::move(renderer)}, vulkan_{renderer_->vulkan()}
{
	static_assert(graphics::VulkanPrograms::window == window_bytes);
	if (vulkan_ != nullptr)
		vulkan_->set_retire([this](std::uint32_t context, std::uint32_t ring,
			std::uint64_t fence) { retire(context, ring, fence); });
}

Gpu::~Gpu()
{
	stop_waiting();
	if (vulkan_ != nullptr) {
		vulkan_->reset();
		vulkan_->set_retire({});
	}
}

void Gpu::reset()
{
	stop_waiting();
	waiting_.clear();
	done_.clear();
	shown_ = 0;
	if (vulkan_ != nullptr) {
		vulkan_->reset();
		const std::lock_guard lock{mutex_};
		vulkan_waiting_.clear();
		vulkan_done_.clear();
	}
	empty_window();
	mapped_.clear();
	renderer_->reset();
}

std::uint64_t Gpu::window() const
{
	return vulkan_ != nullptr ? window_bytes : 0;
}

void Gpu::read_config(std::size_t offset, std::span<std::byte> bytes)
{
	const GpuConfig config{.eventsRead = 0, .eventsClear = 0, .scanoutCount = 1,
		.capsetCount = vulkan_ != nullptr ? 3U : 2U};
	std::ranges::fill(bytes, std::byte{});
	if (offset < sizeof(config))
		std::memcpy(bytes.data(), reinterpret_cast<const std::byte *>(&config) + offset,
			std::min(bytes.size(), sizeof(config) - offset));
}

/* --- what it does all day --------------------------------------------------- */

namespace {

double milliseconds(unsigned long long since)
{
	return static_cast<double>(ounce_monotonic_ns() - since) / 1e6;
}

void add(double &sum, double &longest, double time)
{
	sum += time;
	longest = std::max(longest, time);
}

} // namespace

Gpu::Use Gpu::take_use(Reader reader)
{
	const std::lock_guard lock{use_mutex_};
	return std::exchange(use_[static_cast<unsigned>(reader)], {});
}

std::string Gpu::describe_vulkan()
{
	const std::lock_guard lock{use_mutex_};
	return vulkan_use_;
}

void Gpu::count_picture()
{
	const std::lock_guard lock{use_mutex_};
	const double gap = last_picture_ == 0 ? 0 : milliseconds(last_picture_);
	last_picture_ = ounce_monotonic_ns();
	for (Use &use : use_) {
		++use.pictures;
		if (gap > 1000)
			continue;
		use.longest_gap = std::max(use.longest_gap, gap);
		if (gap > 150)
			++use.over_150;
		else if (gap > 50)
			++use.over_50;
		else if (gap > 25)
			++use.over_25;
	}
}

/* --- fences ---------------------------------------------------------------- */

void Gpu::wait_for_work()
{
	std::unique_lock lock{mutex_};
	for (;;) {
		changed_.wait(lock, [this] { return stopping_ || !waiting_.empty(); });
		if (stopping_)
			return;
		auto &first = waiting_.front();
		lock.unlock();
		renderer_->wait(*first.work);
		{
			const std::lock_guard use{use_mutex_};
			for (Use &use : use_)
				add(use.waiting, use.longest_waiting, milliseconds(first.since));
		}
		lock.lock();
		done_.push_back(std::move(first));
		waiting_.pop_front();
		wake();
	}
}

void Gpu::stop_waiting()
{
	if (waiter_ == 0)
		return;
	{
		const std::lock_guard lock{mutex_};
		stopping_ = true;
	}
	changed_.notify_all();
	(void)ounce_thread_join(waiter_);
	waiter_ = 0;
	stopping_ = false;
}

void Gpu::retire(std::uint32_t context, std::uint32_t ring, std::uint64_t fence)
{
	{
		const std::lock_guard lock{mutex_};
		/* One answer stands for all before it. */
		for (auto entry = vulkan_waiting_.begin(); entry != vulkan_waiting_.end();)
			if (entry->context == context && entry->ring == ring && entry->fence <= fence) {
				vulkan_done_.push_back(std::move(*entry));
				entry = vulkan_waiting_.erase(entry);
			} else {
				++entry;
			}
	}
	wake();
}

void Gpu::run()
{
	for (;;) {
		VulkanFenced first;
		{
			const std::lock_guard lock{mutex_};
			if (vulkan_done_.empty())
				break;
			first = std::move(vulkan_done_.front());
			vulkan_done_.pop_front();
		}
		GpuControlHeader header{}, reply{};
		(void)read_body(first.request, header);
		complete(first.request, answer(first.request, header, first.type, reply));
	}
	for (;;) {
		Fenced first;
		{
			const std::lock_guard lock{mutex_};
			if (done_.empty())
				return;
			first = std::move(done_.front());
			done_.pop_front();
		}
		renderer_->finish(*first.work);
		GpuControlHeader header{}, reply{};
		(void)read_body(first.request, header);
		complete(first.request, answer(first.request, header, first.type, reply));
	}
}

/* --- requests -------------------------------------------------------------- */

std::uint32_t Gpu::attach_backing(const Request &request)
{
	GpuAttachBacking body{};
	if (!read_body(request, body) || body.entryCount > maximumResourceBackingEntries)
		return code(GpuResponse::errorInvalidParameter);
	std::vector<GpuMemoryEntry> entries(body.entryCount);
	const auto bytes = std::as_writable_bytes(std::span{entries});
	if (request.read(sizeof(body), bytes) != bytes.size())
		return code(GpuResponse::errorInvalidParameter);
	graphics::Backing backing;
	backing.reserve(entries.size());
	for (const auto &entry : entries) {
		const auto piece = memory(entry.address, entry.length);
		if (piece.empty() && entry.length != 0)
			return code(GpuResponse::errorInvalidParameter);
		backing.emplace_back(piece);
	}
	return code(renderer_->set_backing(body.resourceId, std::move(backing)),
		GpuResponse::errorInvalidResource);
}

std::uint32_t Gpu::submit(const Request &request)
{
	GpuSubmit3d body{};
	if (!read_body(request, body) || body.size > maximumGpuSubmitSize || body.size % 4 != 0)
		return code(GpuResponse::errorInvalidParameter);
	std::vector<std::uint32_t> words(body.size / 4);
	const auto bytes = std::as_writable_bytes(std::span{words});
	if (request.read(sizeof(body), bytes) != bytes.size())
		return code(GpuResponse::errorInvalidParameter);
	if (vulkan_ != nullptr && vulkan_->has_context(body.header.contextId))
		return code(vulkan_->submit(body.header.contextId, words),
			GpuResponse::errorInvalidParameter);
	return code(renderer_->submit(body.header.contextId, words),
		GpuResponse::errorInvalidParameter);
}

std::uint32_t Gpu::create_blob(const Request &request)
{
	GpuResourceCreateBlob body{};
	if (!read_body(request, body) || body.resourceId == invalidResourceId)
		return code(GpuResponse::errorInvalidResource);
	const auto context = body.header.contextId;
	const bool made = body.memory == blobMemoryHost3d && vulkan_ != nullptr &&
		(vulkan_->has_context(context) ?
			vulkan_->create_resource(context, body.resourceId, body.blobId, body.size,
				body.flags) :
			renderer_->create_blob(context, body.resourceId, body.blobId));
	if (!made) {
		static unsigned said;
		if (said++ < 20)
			(void)std::fprintf(stderr, "gpu: no blob: context %u, kind %u, flags %#x, "
				"number %llu, %llu KiB\n", context, body.memory, body.flags,
				static_cast<unsigned long long>(body.blobId),
				static_cast<unsigned long long>(body.size >> 10));
	}
	return code(made, GpuResponse::errorOutOfMemory);
}

std::uint32_t Gpu::map_blob(const Request &request, std::uint32_t &caching)
{
	GpuResourceMapBlob body{};
	if (!read_body(request, body) || vulkan_ == nullptr || mapped_.contains(body.resourceId))
		return code(GpuResponse::errorInvalidResource);
	auto mapping = vulkan_->map(body.resourceId);
	if (mapping.hold == nullptr || !put_in_window(body.offset, mapping.memory)) {
		(void)std::fprintf(stderr, "gpu: the guest cannot see resource %u, %zu KiB at %p, for %#llx: %s\n",
			body.resourceId, mapping.memory.size() >> 10,
			static_cast<void *>(mapping.memory.data()),
			static_cast<unsigned long long>(body.offset),
			mapping.hold == nullptr ? "it has no memory" : "that is not in the window");
		return code(GpuResponse::errorInvalidResource);
	}
	caching = mapping.caching;
	mapped_[body.resourceId] = {body.offset, std::move(mapping.hold)};
	return code(GpuResponse::okMapInfo);
}

void Gpu::unmap(std::uint32_t resource)
{
	const auto found = mapped_.find(resource);
	if (found == mapped_.end())
		return;
	take_out_of_window(found->second.distance);
	mapped_.erase(found);
}

std::uint32_t Gpu::show_layers(const Request &request)
{
	GpuSetLayers body{};
	if (!read_body(request, body) || body.count > most_layers)
		return code(GpuResponse::errorInvalidParameter);
	if (body.scanout != 0)
		return code(GpuResponse::errorInvalidScanout);
	std::array<GpuLayer, most_layers> asked{};
	const auto bytes = std::as_writable_bytes(std::span{asked}.first(body.count));
	if (request.read(sizeof(body), bytes) != bytes.size())
		return code(GpuResponse::errorInvalidParameter);
	std::array<graphics::Layer, most_layers> layers;
	for (unsigned index = 0; index < body.count; ++index) {
		const auto &from = asked[index];
		const auto part = [](std::uint32_t fixed) { return static_cast<float>(fixed) / 65536; };
		if (from.blend > static_cast<std::uint32_t>(graphics::Layer::Blend::coverage))
			return code(GpuResponse::errorInvalidParameter);
		layers[index] = {.resource = from.resource,
			.blend = static_cast<graphics::Layer::Blend>(from.blend),
			.from = {part(from.from_x), part(from.from_y), part(from.from_width),
				part(from.from_height)},
			.to = {static_cast<float>(from.to_x), static_cast<float>(from.to_y),
				static_cast<float>(from.to_width), static_cast<float>(from.to_height)},
			.alpha = from.alpha >= 0xffff ? 1 : static_cast<float>(from.alpha) / 0xffff};
	}
	count_picture();
	return code(renderer_->show(std::span{layers}.first(body.count), body.width, body.height),
		GpuResponse::errorInvalidResource);
}

std::uint32_t Gpu::execute(const Request &request, std::uint32_t command, std::uint32_t context)
{
	constexpr auto no_resource = GpuResponse::errorInvalidResource;
	constexpr auto no_context = GpuResponse::errorInvalidContext;
	if (command == gpu_set_layers)
		return show_layers(request);
	switch (static_cast<GpuCommand>(command)) {
	case GpuCommand::resourceCreate2d: {
		GpuResourceCreate2d body{};
		if (!read_body(request, body) || body.resourceId == invalidResourceId)
			return code(no_resource);
		return code(renderer_->create_resource(body.resourceId, {.target = 2,
			.format = body.format,
			.bind = VIRGL_BIND_RENDER_TARGET | VIRGL_BIND_SAMPLER_VIEW | VIRGL_BIND_SCANOUT,
			.width = body.width, .height = body.height, .depth = 1, .layers = 1}),
			no_resource);
	}
	case GpuCommand::resourceCreate3d: {
		GpuResourceCreate3d body{};
		if (!read_body(request, body) || body.resourceId == invalidResourceId)
			return code(no_resource);
		return code(renderer_->create_resource(body.resourceId, {.target = body.target,
			.format = body.format, .bind = body.bind, .width = body.width,
			.height = body.height, .depth = body.depth, .layers = body.arraySize,
			.last_level = body.lastLevel, .samples = body.sampleCount,
			.flags = body.flags}), no_resource);
	}
	case GpuCommand::resourceUnref: {
		GpuResourceReference body{};
		if (!read_body(request, body))
			return code(no_resource);
		unmap(body.resourceId);
		/* One of the renderer's can be in both. */
		const bool shared = vulkan_ != nullptr && vulkan_->destroy_resource(body.resourceId);
		return code(renderer_->destroy_resource(body.resourceId) || shared, no_resource);
	}
	case GpuCommand::resourceAttachBacking:
		return attach_backing(request);
	case GpuCommand::resourceDetachBacking: {
		GpuResourceReference body{};
		return code(read_body(request, body) && renderer_->set_backing(body.resourceId, {}),
			no_resource);
	}
	case GpuCommand::resourceCreateBlob:
		return create_blob(request);
	case GpuCommand::resourceUnmapBlob: {
		GpuResourceUnmapBlob body{};
		if (!read_body(request, body))
			return code(no_resource);
		unmap(body.resourceId);
		return code(GpuResponse::okNoData);
	}
	case GpuCommand::contextCreate:
		if (GpuContextCreate body{}; read_body(request, body) && vulkan_ != nullptr &&
		    (body.contextInit & contextInitCapsetMask) == venusCapsetId)
			return code(context != invalidContextId && vulkan_->create_context(context,
				{body.debugName.data(), std::min<std::size_t>(body.nameLength,
					body.debugName.size())}), no_context);
		return code(context != invalidContextId && renderer_->create_context(context),
			no_context);
	case GpuCommand::contextDestroy:
		if (vulkan_ != nullptr && vulkan_->destroy_context(context)) {
			/* Nobody answers for it any more. */
			for (std::uint32_t ring = 0; ring < venusContextRingCount; ++ring)
				retire(context, ring, ~std::uint64_t{});
			return code(GpuResponse::okNoData);
		}
		return code(renderer_->destroy_context(context), no_context);
	case GpuCommand::submit3d:
		return submit(request);
	case GpuCommand::transferToHost2d: {
		GpuTransferToHost2d body{};
		if (!read_body(request, body))
			return code(no_resource);
		const auto &from = body.rectangle;
		return code(renderer_->transfer(invalidContextId, {.resource = body.resourceId,
			.level = 0, .box = {from.x, from.y, 0, from.width, from.height, 1},
			.offset = body.offset, .stride = 0, .layer_stride = 0, .to_host = true}),
			no_resource);
	}
	case GpuCommand::transferToHost3d:
	case GpuCommand::transferFromHost3d: {
		GpuTransferHost3d body{};
		if (!read_body(request, body))
			return code(no_resource);
		const auto &from = body.box;
		return code(renderer_->transfer(context, {.resource = body.resourceId,
			.level = body.level, .box = {from.x, from.y, from.z, from.width, from.height,
				from.depth},
			.offset = body.offset, .stride = body.stride, .layer_stride = body.layerStride,
			.to_host = command ==
				static_cast<std::uint32_t>(GpuCommand::transferToHost3d)}), no_resource);
	}
	case GpuCommand::setScanout: {
		GpuSetScanout body{};
		if (!read_body(request, body) || body.scanoutId != 0)
			return code(GpuResponse::errorInvalidScanout);
		shown_ = body.resourceId;
		shown_size_ = {body.rectangle.width, body.rectangle.height};
		return code(GpuResponse::okNoData);
	}
	case GpuCommand::resourceFlush: {
		GpuResourceFlush body{};
		if (!read_body(request, body))
			return code(no_resource);
		if (body.resourceId != shown_ || shown_ == invalidResourceId)
			return code(GpuResponse::okNoData);
		count_picture();
		return code(renderer_->show(shown_, shown_size_.width, shown_size_.height),
			no_resource);
	}
	case GpuCommand::contextAttachResource:
	case GpuCommand::contextDetachResource: {
		GpuContextResource body{};
		if (vulkan_ == nullptr || !vulkan_->has_context(context) || !read_body(request, body))
			return code(GpuResponse::okNoData);
		if (static_cast<GpuCommand>(command) == GpuCommand::contextAttachResource)
			return code(vulkan_->attach(context, body.resourceId), no_resource);
		vulkan_->detach(context, body.resourceId);
		return code(GpuResponse::okNoData);
	}
	case GpuCommand::updateCursor:
	case GpuCommand::moveCursor:
		return code(GpuResponse::okNoData);
	default:
		return code(GpuResponse::errorUnspecified);
	}
}

void Gpu::handle(Request &&request)
{
	const auto start = ounce_monotonic_ns();
	answer_request(std::move(request));
	std::string vulkan;
	/* As often as the log can want it. */
	if (vulkan_ != nullptr && start - vulkan_described_ > 1000000000ULL) {
		vulkan_described_ = start;
		vulkan = vulkan_->describe_use();
	}
	const std::lock_guard lock{use_mutex_};
	if (!vulkan.empty())
		vulkan_use_ = std::move(vulkan);
	for (Use &use : use_)
		add(use.drawing, use.longest_drawing, milliseconds(start));
}

void Gpu::answer_request(Request &&request)
{
	GpuControlHeader header{};
	if (!read_body(request, header)) {
		complete(request, 0);
		return;
	}
	GpuControlHeader reply{};
	switch (static_cast<GpuCommand>(header.type)) {
	case GpuCommand::getDisplayInfo: {
		GpuDisplayInfo info{};
		info.modes[0] = {.rectangle = {0, 0, screen_.width, screen_.height},
			.enabled = 1, .flags = 0};
		complete(request, answer(request, header, code(GpuResponse::okDisplayInfo), info));
		return;
	}
	case GpuCommand::getCapsetInfo: {
		GpuGetCapsetInfo asked{};
		if (!read_body(request, asked) || asked.capsetIndex > (vulkan_ != nullptr ? 2U : 1U)) {
			complete(request, answer(request, header,
				code(GpuResponse::errorInvalidParameter), reply));
			return;
		}
		const auto set = asked.capsetIndex == 0 ? virglCapsetId :
			asked.capsetIndex == 1 ? virgl2CapsetId : venusCapsetId;
		GpuCapsetInfo info{.header = {}, .capsetId = set,
			.maximumVersion = set == virgl2CapsetId ? 2U : set == virglCapsetId ? 1U : 0U,
			.maximumSize = static_cast<std::uint32_t>((set == venusCapsetId ?
				vulkan_->capabilities() : renderer_->capabilities(set)).size()),
			.padding = 0};
		complete(request, answer(request, header, code(GpuResponse::okCapsetInfo), info));
		return;
	}
	case GpuCommand::getCapset: {
		GpuGetCapset asked{};
		(void)read_body(request, asked);
		const auto capabilities = asked.capsetId == venusCapsetId && vulkan_ != nullptr ?
			vulkan_->capabilities() : renderer_->capabilities(asked.capsetId);
		const auto type = capabilities.empty() ? GpuResponse::errorInvalidParameter :
			GpuResponse::okCapset;
		(void)answer(request, header, code(type), reply);
		complete(request, sizeof(reply) + request.write(sizeof(reply), capabilities));
		return;
	}
	case GpuCommand::resourceMapBlob: {
		GpuMapInfo info{};
		const auto type = map_blob(request, info.mapInfo);
		complete(request, type == code(GpuResponse::okMapInfo) ?
			answer(request, header, type, info) : answer(request, header, type, reply));
		return;
	}
	default:
		break;
	}
	const auto type = execute(request, header.type, header.contextId);
	if ((header.flags & gpuFlagFence) == 0) {
		complete(request, answer(request, header, type, reply));
		return;
	}
	if ((header.flags & gpuFlagInfoRingIndex) != 0 && vulkan_ != nullptr &&
	    vulkan_->has_context(header.contextId)) {
		const std::uint32_t ring = header.ringIndex;
		{
			const std::lock_guard lock{mutex_};
			vulkan_waiting_.push_back({std::move(request), type, header.contextId, ring,
				header.fenceId});
		}
		if (!vulkan_->fence(header.contextId, ring, header.fenceId))
			retire(header.contextId, ring, header.fenceId);
		return;
	}
	Fenced fenced{.request = std::move(request), .work = renderer_->start(), .type = type,
		.since = ounce_monotonic_ns()};
	{
		const std::lock_guard lock{mutex_};
		waiting_.push_back(std::move(fenced));
	}
	if (waiter_ == 0)
		(void)ounce_thread_create(&waiter_, [](void *gpu) {
			static_cast<Gpu *>(gpu)->wait_for_work();
		}, this, "gpu-wait", -1);
	changed_.notify_all();
}

} // namespace ouncarium::devices
