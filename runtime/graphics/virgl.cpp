// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/graphics/composer.hpp"
#include "runtime/graphics/planes.hpp"
#include "runtime/venus/borrow.hpp"
#include "runtime/venus/borrow_check.hpp"
#include "runtime/venus/door.hpp"
#include "runtime/venus/receiver.hpp"

#include "uml_ounce_host.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

extern "C" {
/* Zink's (patches/mesa/0004-zink-lend-memory.patch). */
bool zink_resource_lend(pipe_resource *resource, std::uint64_t *memory, unsigned *memory_type,
	std::uint64_t *size);
}

namespace ouncarium::graphics {
namespace {

/* ZINK_RESOURCE_FLAG_LEND and ZINK_BIND_MUTABLE. */
constexpr unsigned lend_flag = PIPE_RESOURCE_FLAG_FRONTEND_PRIV;
constexpr unsigned mutable_bind = 1U << 28;

/* Virgl's 1st word of a resource's use, and Mesa's for the same. What only says
 * how the memory is laid out or shared is nothing to the driver here. */
struct Use final {
	std::uint32_t virgl;
	unsigned pipe;
};
constexpr std::array uses{
	Use{VIRGL_BIND_DEPTH_STENCIL, PIPE_BIND_DEPTH_STENCIL},
	Use{VIRGL_BIND_RENDER_TARGET, PIPE_BIND_RENDER_TARGET},
	Use{VIRGL_BIND_SAMPLER_VIEW, PIPE_BIND_SAMPLER_VIEW},
	Use{VIRGL_BIND_VERTEX_BUFFER, PIPE_BIND_VERTEX_BUFFER},
	Use{VIRGL_BIND_INDEX_BUFFER, PIPE_BIND_INDEX_BUFFER},
	Use{VIRGL_BIND_CONSTANT_BUFFER, PIPE_BIND_CONSTANT_BUFFER},
	Use{VIRGL_BIND_STREAM_OUTPUT, PIPE_BIND_STREAM_OUTPUT},
	Use{VIRGL_BIND_SHADER_BUFFER, PIPE_BIND_SHADER_BUFFER},
	Use{VIRGL_BIND_COMMAND_ARGS, PIPE_BIND_COMMAND_ARGS_BUFFER},
	Use{VIRGL_BIND_SCANOUT, PIPE_BIND_SAMPLER_VIEW},
	Use{VIRGL_BIND_CURSOR, PIPE_BIND_SAMPLER_VIEW},
};
constexpr std::uint32_t guest_only = VIRGL_BIND_CUSTOM | VIRGL_BIND_STAGING |
	VIRGL_BIND_QUERY_BUFFER;

/* A program's connection to the card. Each of its OpenGL contexts is one of the
 * numbered ones in here. */
struct Client final {
	std::unordered_map<std::uint32_t, std::unique_ptr<Context>> contexts;
	std::uint32_t current{};
	/* Described, and not a resource yet. */
	std::unordered_map<std::uint64_t, Shape> blobs;
};

class Submitted final : public Work {
public:
	explicit Submitted(pipe_screen &screen) : screen{screen} {}
	~Submitted() override
	{
		for (auto *fence : fences)
			screen.fence_reference(&screen, &fence, nullptr);
	}

	pipe_screen &screen;
	std::vector<pipe_fence_handle *> fences;
	std::vector<std::weak_ptr<Context::Query>> asked;
};

constexpr unsigned largest_screen = 8192;

class Virgl final : public Renderer {
public:
	Virgl(pipe_screen &screen, ShowPicture show)
		: screen_{&screen, destroy_screen},
		  capabilities_{describe(screen)},
		  own_{std::make_unique<Context>(screen, resources_)},
		  composer_{own_->pipe()},
		  window_{create_window(screen, std::move(show))},
		  next_{std::make_unique<Submitted>(screen)}
	{
		if (void *const driver = vulkan_driver(); driver != nullptr)
			vulkan_ = venus::make_receiver(driver,
				[this](std::uint32_t resource) { return lend(resource); });
	}
	~Virgl() override
	{
		if (vulkan_ != nullptr)
			vulkan_->reset();
		reset();
		vulkan_.reset();
		/* Nothing of the window's may be in use when it ends. */
		auto &pipe = own_->pipe();
		pipe_fence_handle *fence{};
		pipe.flush(&pipe, &fence, 0);
		if (fence != nullptr) {
			(void)screen_->fence_finish(screen_.get(), nullptr, fence, OS_TIMEOUT_INFINITE);
			screen_->fence_reference(screen_.get(), &fence, nullptr);
		}
	}

	std::span<const std::byte> capabilities(std::uint32_t set) const noexcept override
	{
		const auto bytes = std::as_bytes(std::span{&capabilities_, 1});
		if (set == 1)
			return bytes.first(sizeof(virgl_caps_v1));
		return set == 2 ? bytes : std::span<const std::byte>{};
	}

	bool create_context(std::uint32_t context) override
	{
		const std::lock_guard lock{mutex_};
		return clients_.try_emplace(context).second;
	}
	bool destroy_context(std::uint32_t context) override;
	bool create_resource(std::uint32_t resource, const Shape &shape) override;
	bool create_blob(
		std::uint32_t context, std::uint32_t resource, std::uint64_t blob) override;
	VulkanPrograms *vulkan() noexcept override { return vulkan_.get(); }
	bool check_borrowing(std::span<std::byte> memory,
		const std::function<void(const std::string &)> &say) override
	{
		void *const driver = vulkan_driver();
		return driver != nullptr && venus::check_borrowing(driver, memory, say);
	}
	bool destroy_resource(std::uint32_t resource) override
	{
		const std::lock_guard lock{mutex_};
		return resources_.erase(resource) != 0;
	}
	bool set_backing(std::uint32_t resource, Backing backing) override;
	bool submit(std::uint32_t context, std::span<const std::uint32_t> words) override;
	bool transfer(std::uint32_t context, const Transfer &transfer) override;
	bool show(std::span<const Layer> layers, unsigned width, unsigned height) override;

	std::unique_ptr<Work> start() override;
	void wait(Work &work) override;
	void finish(Work &work) override;
	void reset() override;
	bool cover(const Picture &picture) override;
	bool uncover() override;
	void set_overlay(const Picture *picture, float size) override;
	void update_overlay() override;
	std::uint64_t pictures() const noexcept override
	{
		return pictures_.load(std::memory_order_relaxed);
	}

private:
	bool put_on_screen();
	/* A texture for the program's own pictures, with this one in it. */
	bool upload(Texture &texture, const Picture &picture);
	void take_overlay();
	/* On the thread of the guest's requests. */
	venus::Block *lend(std::uint32_t resource);
	[[nodiscard]] bool can_lend() const;
	/* Memory of its own, and every use that a Vulkan program may have for it. */
	void prepare_to_lend(pipe_resource &wanted) const;
	/* What Vulkan programs drew may be in the caches of the GPU as it was before. */
	void see_others(pipe_context &pipe);
	std::unique_lock<std::mutex> lock_soon();
	/* What one context drew is seen by another only when it was handed over. */
	Context &use(Context &context);
	void hand_over();
	/* Null when there is none with the current number. */
	Context *current(Client &client);

	/* The program's own picture may come on another thread. */
	std::mutex mutex_;
	std::unique_ptr<pipe_screen, void (*)(pipe_screen *)> screen_;
	const virgl_caps_v2 capabilities_;
	Resources resources_;
	/* Those that changed, in the memory of the program only. */
	std::vector<std::shared_ptr<Planes>> fresh_;
	/* For what belongs to no program. */
	std::unique_ptr<Context> own_;
	Composer composer_;
	std::unique_ptr<Window> window_;
	std::unordered_map<std::uint32_t, Client> clients_;
	Context *running_{};
	std::unique_ptr<Submitted> next_;
	std::unique_ptr<VulkanPrograms> vulkan_;
	bool lent_{};
	unsigned lent_ever_{};
	/* What the guest showed last. */
	struct {
		std::vector<Layer> layers;
		unsigned width{};
		unsigned height{};
	} shown_;
	std::atomic<std::uint64_t> pictures_{0};
	Texture cover_;
	bool covered_{};
	Overlay overlay_;
	/* The next one, until a picture takes it along. Its own mutex is never held for long. */
	struct {
		std::mutex mutex;
		std::vector<std::byte> pixels;
		Picture picture;
		float size{};
	} next_overlay_;
	std::atomic<bool> has_next_overlay_{false};
	/* When a picture of the guest's went on the screen last. */
	std::atomic<unsigned long long> shown_at_{0};
	bool told_{};
};

void Virgl::hand_over()
{
	if (running_ == nullptr)
		return;
	auto &pipe = running_->pipe();
	pipe_fence_handle *fence{};
	pipe.flush(&pipe, &fence, 0);
	if (fence != nullptr)
		next_->fences.push_back(fence);
	std::ranges::move(running_->take_asked(), std::back_inserter(next_->asked));
	running_ = nullptr;
}

Context &Virgl::use(Context &context)
{
	if (running_ != &context)
		hand_over();
	running_ = &context;
	return context;
}

Context *Virgl::current(Client &client)
{
	auto &context = client.contexts[client.current];
	/* The first of each program is there without being asked for. */
	if (context == nullptr && client.current == 0)
		context = std::make_unique<Context>(*screen_, resources_);
	return context.get();
}

bool Virgl::destroy_context(std::uint32_t context)
{
	const std::lock_guard lock{mutex_};
	const auto client = clients_.find(context);
	if (client == clients_.end())
		return false;
	hand_over();
	clients_.erase(client);
	return true;
}

/* About what the driver will ask for, so that it is there. */
std::size_t bytes_of(const Shape &shape)
{
	if (shape.target == PIPE_BUFFER)
		return shape.width;
	std::size_t bytes = std::size_t{std::min(shape.width, 16384U)} * std::clamp(shape.height, 1U, 16384U) *
		util_format_get_blocksize(format_of(shape.format)) /
		(util_format_get_blockwidth(format_of(shape.format)) *
			util_format_get_blockheight(format_of(shape.format)));
	bytes *= std::clamp(std::max(shape.depth, shape.layers), 1U, 2048U);
	bytes *= std::clamp(shape.samples, 1U, 8U);
	return shape.last_level == 0 ? bytes : bytes + bytes / 3;
}

bool Virgl::create_resource(std::uint32_t resource, const Shape &shape)
{
	venus::find_room(bytes_of(shape));
	const std::lock_guard lock{mutex_};
	const auto [place, added] = resources_.try_emplace(resource);
	if (!added)
		return false;
	place->second.memory = std::make_shared<GuestMemory>(Backing{});
	/* One without any use is for the GPU as well: the guest's program filled it before it
	 * said what it is for (GL_COPY_WRITE_BUFFER), and may draw with it. */
	if (shape.target == PIPE_BUFFER && shape.bind != 0 && (shape.bind & ~guest_only) == 0)
		return true;
	if (Planes::asked_for(shape)) {
		place->second.planes = Planes::make(shape);
		if (place->second.planes != nullptr)
			return true;
		complain("no film's picture of %ux%u, flags %#x", shape.width, shape.height, shape.flags);
		resources_.erase(place);
		return false;
	}

	pipe_resource wanted{};
	wanted.target = static_cast<pipe_texture_target>(shape.target);
	wanted.format = shape.target == PIPE_BUFFER ? PIPE_FORMAT_R8_UNORM :
		format_of(shape.format);
	wanted.width0 = shape.width;
	wanted.height0 = std::max(shape.height, 1U);
	wanted.depth0 = static_cast<std::uint16_t>(std::max(shape.depth, 1U));
	wanted.array_size = static_cast<std::uint16_t>(std::max(shape.layers, 1U));
	wanted.last_level = static_cast<std::uint8_t>(shape.last_level);
	wanted.nr_samples = wanted.nr_storage_samples =
		static_cast<std::uint8_t>(shape.samples > 1 ? shape.samples : 0);
	wanted.usage = PIPE_USAGE_DEFAULT;
	const auto supported = [&](unsigned use) {
		return shape.target == PIPE_BUFFER || screen_->is_format_supported(screen_.get(),
			wanted.format, wanted.target, wanted.nr_samples, wanted.nr_samples, use);
	};
	for (const auto &use : uses)
		if ((shape.bind & use.virgl) != 0 && supported(use.pipe))
			wanted.bind |= use.pipe;
	constexpr unsigned largest = 16384;
	const bool valid = shape.target < PIPE_MAX_TEXTURE_TYPES && shape.width != 0 &&
		shape.last_level < 16 && shape.samples <= 32 && shape.depth <= largest &&
		shape.layers <= largest && (shape.target == PIPE_BUFFER ||
			(wanted.format != PIPE_FORMAT_NONE && shape.width <= largest &&
			 shape.height <= largest && supported(wanted.bind)));
	/* A window's picture. A Vulkan program takes it most of the time, see lend(). */
	if (valid && (shape.bind & (VIRGL_BIND_SCANOUT | VIRGL_BIND_SHARED)) != 0 &&
	    shape.target == PIPE_TEXTURE_2D && shape.samples <= 1 && shape.last_level == 0 &&
	    bytes_of(shape) >= std::size_t{256} << 10 && can_lend())
		prepare_to_lend(wanted);
	auto *const made = valid ? screen_->resource_create(screen_.get(), &wanted) : nullptr;
	if (made == nullptr) {
		complain("no resource of target %u, %s, %ux%ux%u, %u layers, %u levels, %u samples, "
			"use %#x", shape.target, util_format_name(wanted.format), shape.width,
			shape.height, shape.depth, shape.layers, shape.last_level + 1, shape.samples,
			shape.bind);
		resources_.erase(place);
		return false;
	}
	place->second.texture = {made, [](pipe_resource *old) {
		pipe_resource_reference(&old, nullptr);
	}};
	return true;
}

bool Virgl::create_blob(std::uint32_t context, std::uint32_t resource, std::uint64_t blob)
{
	Shape shape;
	{
		const std::lock_guard lock{mutex_};
		const auto client = clients_.find(context);
		if (client == clients_.end())
			return false;
		const auto found = client->second.blobs.find(blob);
		if (found == client->second.blobs.end())
			return false;
		shape = found->second;
		client->second.blobs.erase(found);
	}
	return create_resource(resource, shape);
}

bool Virgl::can_lend() const
{
	return std::string_view{screen_->get_name(screen_.get())}.find("zink") == 0;
}

void Virgl::prepare_to_lend(pipe_resource &wanted) const
{
	wanted.flags |= lend_flag;
	wanted.bind |= PIPE_BIND_SAMPLER_VIEW | mutable_bind;
	for (const unsigned use : {PIPE_BIND_RENDER_TARGET, PIPE_BIND_SHADER_IMAGE})
		if (screen_->is_format_supported(screen_.get(), wanted.format, wanted.target, 0, 0, use))
			wanted.bind |= use;
}

/* A picture's memory can be compressed, or part of a larger piece. For others it gets memory
 * of its own that is neither. */
venus::Block *Virgl::lend(std::uint32_t resource)
{
	/* A window's, most of the time. */
	venus::find_room(std::size_t{8} << 20);
	const std::lock_guard lock{mutex_};
	const auto found = resources_.find(resource);
	if (found == resources_.end())
		return nullptr;
	if (const auto &planes = found->second.planes; planes != nullptr)
		return planes->lend();
	auto &texture = found->second.texture;
	if (texture == nullptr || texture->target == PIPE_BUFFER || !can_lend()) {
		complain("resource %u is nothing for Vulkan", resource);
		return nullptr;
	}
	std::uint64_t memory{}, size{};
	unsigned type{};
	/* Made for it from the start. */
	if (zink_resource_lend(texture.get(), &memory, &type, &size)) {
		hand_over();
		lent_ = true;
		return venus::lend(memory, type, size, [keep = texture]() mutable { keep.reset(); });
	}
	pipe_resource wanted{};
	wanted.target = texture->target;
	wanted.format = texture->format;
	wanted.width0 = texture->width0;
	wanted.height0 = texture->height0;
	wanted.depth0 = texture->depth0;
	wanted.array_size = texture->array_size;
	wanted.last_level = texture->last_level;
	wanted.usage = PIPE_USAGE_DEFAULT;
	wanted.bind = texture->bind;
	prepare_to_lend(wanted);
	auto *const made = screen_->resource_create(screen_.get(), &wanted);
	if (made == nullptr || !zink_resource_lend(made, &memory, &type, &size)) {
		complain("no picture for Vulkan: %s, %ux%u", util_format_name(wanted.format),
			wanted.width0, wanted.height0);
		if (made != nullptr) {
			auto *gone = made;
			pipe_resource_reference(&gone, nullptr);
		}
		return nullptr;
	}
	const Texture shared{made, [](pipe_resource *old) { pipe_resource_reference(&old, nullptr); }};
	auto &pipe = use(*own_).pipe();
	for (unsigned level = 0; level <= wanted.last_level; ++level) {
		pipe_box box{};
		u_box_3d(0, 0, 0, static_cast<int>(u_minify(wanted.width0, level)),
			static_cast<int>(u_minify(wanted.height0, level)),
			static_cast<int>(wanted.target == PIPE_TEXTURE_3D ?
				u_minify(wanted.depth0, level) : wanted.array_size), &box);
		pipe.resource_copy_region(&pipe, made, level, 0, 0, 0, texture.get(), level, &box);
	}
	hand_over();
	/* A view of the old one would not see what comes. */
	const long users = texture.use_count() - 1;
	if (lent_ever_++ < 8 || users > 0)
		complain("picture %u for Vulkan: %s, %ux%u, %llu KiB, %ld use the old one", resource,
			util_format_name(wanted.format), wanted.width0, wanted.height0,
			static_cast<unsigned long long>(size >> 10), users);
	texture = shared;
	lent_ = true;
	return venus::lend(memory, type, size, [keep = shared]() mutable { keep.reset(); });
}

void Virgl::see_others(pipe_context &pipe)
{
	if (lent_)
		pipe.texture_barrier(&pipe, PIPE_TEXTURE_BARRIER_SAMPLER);
}

bool Virgl::set_backing(std::uint32_t resource, Backing backing)
{
	const std::lock_guard lock{mutex_};
	const auto found = resources_.find(resource);
	if (found == resources_.end())
		return false;
	/* In place: queries refer to it. */
	*found->second.memory = GuestMemory{backing};
	return true;
}

bool Virgl::submit(std::uint32_t context, std::span<const std::uint32_t> words)
{
	/* The driver takes memory for its own needs too. */
	venus::find_room(0);
	const std::lock_guard lock{mutex_};
	const auto found = clients_.find(context);
	if (found == clients_.end())
		return false;
	auto &client = found->second;
	/* New pictures of films. They wait for something that may show them, so that they
	 * go to the GPU with it. */
	if (!fresh_.empty()) {
		auto *const chosen = current(client);
		auto &pipe = use(chosen == nullptr ? *own_ : *chosen).pipe();
		for (const auto &planes : fresh_)
			planes->upload(pipe);
		fresh_.clear();
	}
	if (lent_)
		if (auto *const chosen = current(client); chosen != nullptr)
			see_others(use(*chosen).pipe());
	while (!words.empty()) {
		const std::size_t length = words[0] >> 16U;
		const auto command = words[0] & 0xffU;
		if (length >= words.size())
			return false;
		const auto whole = words.first(length + 1);
		words = words.subspan(length + 1);
		const auto number = length > 0 ? whole[1] : 0;
		switch (command) {
		case VIRGL_CCMD_CREATE_SUB_CTX: {
			auto &made = client.contexts[number];
			if (made == nullptr)
				made = std::make_unique<Context>(*screen_, resources_);
			break;
		}
		case VIRGL_CCMD_SET_SUB_CTX:
			client.current = number;
			break;
		case VIRGL_CCMD_DESTROY_SUB_CTX:
			hand_over();
			client.contexts.erase(number);
			if (client.current == number)
				client.current = 0;
			break;
		case VIRGL_CCMD_PIPE_RESOURCE_CREATE:
			if (length < VIRGL_PIPE_RES_CREATE_SIZE)
				return false;
			client.blobs[whole[VIRGL_PIPE_RES_CREATE_BLOB_ID]] = {
				.target = whole[VIRGL_PIPE_RES_CREATE_TARGET],
				.format = whole[VIRGL_PIPE_RES_CREATE_FORMAT],
				.bind = whole[VIRGL_PIPE_RES_CREATE_BIND],
				.width = whole[VIRGL_PIPE_RES_CREATE_WIDTH],
				.height = whole[VIRGL_PIPE_RES_CREATE_HEIGHT],
				.depth = whole[VIRGL_PIPE_RES_CREATE_DEPTH],
				.layers = whole[VIRGL_PIPE_RES_CREATE_ARRAY_SIZE],
				.last_level = whole[VIRGL_PIPE_RES_CREATE_LAST_LEVEL],
				.samples = whole[VIRGL_PIPE_RES_CREATE_NR_SAMPLES],
				.flags = whole[VIRGL_PIPE_RES_CREATE_FLAGS]};
			break;
		default:
			if (auto *const chosen = current(client); chosen != nullptr)
				use(*chosen).run(whole);
			break;
		}
	}
	return true;
}

bool Virgl::transfer(std::uint32_t context, const Transfer &transfer)
{
	/* What passes through a copy of its own needs that much twice. */
	venus::find_room(std::size_t{4} * std::min(transfer.box.width, 16384U) *
		std::min(transfer.box.height, 16384U) * std::min(transfer.box.depth, 2048U));
	const std::lock_guard lock{mutex_};
	const auto resource = resources_.find(transfer.resource);
	if (resource == resources_.end())
		return false;
	if (const auto &planes = resource->second.planes; planes != nullptr) {
		if (transfer.to_host && std::ranges::find(fresh_, planes) == fresh_.end())
			fresh_.push_back(planes);
		return planes->transfer(transfer, *resource->second.memory);
	}
	const auto client = clients_.find(context);
	auto *const chosen = client == clients_.end() ? own_.get() : current(client->second);
	return use(chosen == nullptr ? *own_ : *chosen)
		.transfer(resource->second, transfer, *resource->second.memory);
}

bool Virgl::put_on_screen()
{
	shown_at_.store(ounce_monotonic_ns(), std::memory_order_relaxed);
	take_overlay();
	std::vector<Composer::Piece> pieces;
	for (const auto &layer : shown_.layers)
		/* It may be gone by now, when this is not the first time. */
		if (const auto found = resources_.find(layer.resource);
		    found != resources_.end() && found->second.texture != nullptr)
			pieces.push_back({layer, found->second.texture});
	auto &pipe = use(*own_).pipe();
	see_others(pipe);
	/* Nothing to put together when one is all there is. */
	if (pieces.size() == 1) {
		const auto &[layer, texture] = pieces.front();
		const auto fills = [this](const Layer::Place &place) {
			return place.x == 0 && place.y == 0 &&
				place.width == static_cast<float>(shown_.width) &&
				place.height == static_cast<float>(shown_.height);
		};
		if (fills(layer.from) && fills(layer.to) && layer.alpha == 1 &&
		    layer.blend != Layer::Blend::coverage)
			return window_->show(pipe, *texture,
				std::min<unsigned>(shown_.width, texture->width0),
				std::min<unsigned>(shown_.height, texture->height0), overlay_);
	}
	auto *const picture = composer_.draw(pieces, shown_.width, shown_.height);
	return picture != nullptr && window_->show(pipe, *picture, shown_.width, shown_.height, overlay_);
}

bool Virgl::show(std::span<const Layer> layers, unsigned width, unsigned height)
{
	const std::lock_guard lock{mutex_};
	const auto is_there = [this](const Layer &layer) {
		const auto found = resources_.find(layer.resource);
		return found != resources_.end() && found->second.texture != nullptr &&
			found->second.texture->target == PIPE_TEXTURE_2D;
	};
	if (width > largest_screen || height > largest_screen || !std::ranges::all_of(layers, is_there))
		return false;
	shown_ = {{layers.begin(), layers.end()}, width, height};
	pictures_.fetch_add(1, std::memory_order_relaxed);
	if (!covered_ && !put_on_screen() && !std::exchange(told_, true))
		(void)std::fprintf(stderr, "graphics: a picture does not get on the screen\n");
	return true;
}

/* std::timed_mutex is not to be had on the console. */
std::unique_lock<std::mutex> Virgl::lock_soon()
{
	std::unique_lock lock{mutex_, std::try_to_lock};
	for (int tries = 0; !lock.owns_lock() && tries < 50; ++tries) {
		std::this_thread::sleep_for(std::chrono::milliseconds{2});
		(void)lock.try_lock();
	}
	return lock;
}

bool Virgl::upload(Texture &texture, const Picture &picture)
{
	if (texture == nullptr || texture->width0 != picture.width ||
	    texture->height0 != picture.height) {
		pipe_resource wanted{};
		wanted.target = PIPE_TEXTURE_2D;
		wanted.format = PIPE_FORMAT_R8G8B8A8_UNORM;
		wanted.width0 = picture.width;
		wanted.height0 = static_cast<std::uint16_t>(picture.height);
		wanted.depth0 = wanted.array_size = 1;
		wanted.usage = PIPE_USAGE_DEFAULT;
		wanted.bind = PIPE_BIND_SAMPLER_VIEW;
		texture = {screen_->resource_create(screen_.get(), &wanted), [](pipe_resource *old) {
			pipe_resource_reference(&old, nullptr);
		}};
		if (texture == nullptr)
			return false;
	}
	auto &pipe = use(*own_).pipe();
	pipe_box box{};
	u_box_2d(0, 0, static_cast<int>(picture.width), static_cast<int>(picture.height), &box);
	pipe.texture_subdata(&pipe, texture.get(), 0, PIPE_MAP_WRITE, &box, picture.pixels,
		static_cast<unsigned>(picture.stride), 0);
	return true;
}

bool Virgl::cover(const Picture &picture)
{
	const auto lock = lock_soon();
	if (!lock.owns_lock() || !upload(cover_, picture))
		return false;
	covered_ = true;
	return window_->show(use(*own_).pipe(), *cover_, picture.width, picture.height, {});
}

bool Virgl::uncover()
{
	const auto lock = lock_soon();
	if (!lock.owns_lock())
		return false;
	if (std::exchange(covered_, false))
		(void)put_on_screen();
	return true;
}

void Virgl::set_overlay(const Picture *picture, float size)
{
	const std::lock_guard lock{next_overlay_.mutex};
	next_overlay_.pixels.clear();
	next_overlay_.picture = {};
	if (picture != nullptr) {
		next_overlay_.pixels.assign(picture->pixels, picture->pixels + picture->stride * picture->height);
		next_overlay_.picture = *picture;
		next_overlay_.size = size;
	}
	has_next_overlay_.store(true, std::memory_order_release);
}

void Virgl::take_overlay()
{
	if (!has_next_overlay_.load(std::memory_order_acquire))
		return;
	const std::lock_guard lock{next_overlay_.mutex};
	has_next_overlay_.store(false, std::memory_order_relaxed);
	auto &next = next_overlay_.picture;
	next.pixels = next_overlay_.pixels.data();
	if (next.height == 0 || !upload(overlay_.texture, next))
		overlay_ = {};
	else
		overlay_.size = next_overlay_.size;
	next_overlay_.pixels = {};
}

void Virgl::update_overlay()
{
	/* So long the guest's own next picture may take. */
	constexpr unsigned long long soon = 100'000'000;
	if (!has_next_overlay_.load(std::memory_order_acquire) ||
	    ounce_monotonic_ns() - shown_at_.load(std::memory_order_relaxed) < soon)
		return;
	if (const std::unique_lock lock{mutex_, std::try_to_lock};
	    lock.owns_lock() && !covered_ && !shown_.layers.empty())
		(void)put_on_screen();
}

std::unique_ptr<Work> Virgl::start()
{
	const std::lock_guard lock{mutex_};
	hand_over();
	return std::exchange(next_, std::make_unique<Submitted>(*screen_));
}

void Virgl::wait(Work &work)
{
	auto &submitted = static_cast<Submitted &>(work);
	for (auto *const fence : submitted.fences)
		(void)screen_->fence_finish(screen_.get(), nullptr, fence, OS_TIMEOUT_INFINITE);
}

void Virgl::finish(Work &work)
{
	const std::lock_guard lock{mutex_};
	for (const auto &asked : static_cast<Submitted &>(work).asked)
		if (const auto query = asked.lock(); query != nullptr)
			query->answer();
}

void Virgl::reset()
{
	const std::lock_guard lock{mutex_};
	shown_ = {};
	hand_over();
	clients_.clear();
	resources_.clear();
	next_ = std::make_unique<Submitted>(*screen_);
}

} // namespace

pipe_format format_of(std::uint32_t virgl_format) noexcept
{
	static constexpr auto formats = [] {
		std::array<pipe_format, VIRGL_FORMAT_MAX> table{};
#define FORMAT(name) table[VIRGL_FORMAT_##name] = PIPE_FORMAT_##name;
#include "virgl_formats.inc"
#undef FORMAT
		return table;
	}();
	return virgl_format < formats.size() ? formats[virgl_format] : PIPE_FORMAT_NONE;
}

std::unique_ptr<Renderer> make_renderer(std::string_view driver, ShowPicture show)
{
	auto *const screen = create_screen(driver);
	if (screen == nullptr)
		return nullptr;
	return std::make_unique<Virgl>(*screen, std::move(show));
}

} // namespace ouncarium::graphics
