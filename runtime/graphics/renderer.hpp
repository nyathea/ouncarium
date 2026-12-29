// SPDX-License-Identifier: GPL-2.0-or-later
/* Draws what the guest's graphics card is told to (runtime/devices/gpu.cpp).
 *
 * The guest's OpenGL driver, Mesa's Virgl, writes the calls of Mesa's own driver
 * interface (Gallium) into a buffer. This makes the same calls again on a driver
 * of the host's: Zink on OunceVK for the console, and Mesa's software drivers for
 * the tests. Nothing of Mesa's is visible here.
 *
 * All of a renderer is used on one thread, except for what says otherwise. It ends on
 * the thread that made it: OunceVK opens and closes the GPU on one. */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ouncarium::graphics {

/* The numbers are Virgl's (virgl_hw.h). */
struct Shape final {
	std::uint32_t target{};
	std::uint32_t format{};
	std::uint32_t bind{};
	std::uint32_t width{};
	std::uint32_t height{};
	std::uint32_t depth{};
	std::uint32_t layers{};
	std::uint32_t last_level{};
	std::uint32_t samples{};
	std::uint32_t flags{};
};

struct Box final {
	std::uint32_t x{};
	std::uint32_t y{};
	std::uint32_t z{};
	std::uint32_t width{};
	std::uint32_t height{};
	std::uint32_t depth{};
};

/* A copy between a resource and the guest's memory behind it. A stride of 0
 * stands for rows without a gap. */
struct Transfer final {
	std::uint32_t resource{};
	std::uint32_t level{};
	Box box;
	std::uint64_t offset{};
	std::uint32_t stride{};
	std::uint32_t layer_stride{};
	bool to_host{};
};

/* A resource, or a part of one, somewhere on the screen. The places may lie partly
 * outside of it. */
struct Layer final {
	struct Place final {
		float x{};
		float y{};
		float width{};
		float height{};
	};
	enum class Blend : std::uint32_t {
		/* The pixels' own alpha does not count. */
		none,
		/* The colours are multiplied with it already. */
		premultiplied,
		coverage,
	};
	std::uint32_t resource{};
	Blend blend{Blend::none};
	Place from;
	Place to;
	/* Of the whole layer. */
	float alpha{1};
};

/* The guest's memory behind a resource, in pieces. */
using Backing = std::vector<std::span<std::byte>>;

/* Everything that was asked for up to a moment. */
class Work {
public:
	virtual ~Work() = default;
};

/* A finished picture. The rows go from top to bottom, with 4 bytes for a pixel:
 * red, green, blue and one unused. */
struct Picture final {
	unsigned width{};
	unsigned height{};
	std::size_t stride{};
	const std::byte *pixels{};
};
using ShowPicture = std::function<void(const Picture &)>;

/* The guest's programs that use Vulkan. Their calls go to the host's driver without a
 * translation. Not thread-safe, except for what is said. */
class VulkanPrograms {
public:
	virtual ~VulkanPrograms() = default;

	/* How much of their memory the guest can see at once (runtime/kernel/window.hpp). */
	static constexpr std::uint64_t window = std::uint64_t{4} << 30;

	/* Venus' capability set. */
	[[nodiscard]] virtual std::span<const std::byte> capabilities() const noexcept = 0;
	/* Who hears that all work of a program's queue is done, up to the fence of that number.
	 * On any thread, and from fence() too. */
	using Retire = std::function<void(std::uint32_t context, std::uint32_t ring,
		std::uint64_t fence)>;
	virtual void set_retire(Retire retire) = 0;

	virtual bool create_context(std::uint32_t context, std::string_view name) = 0;
	[[nodiscard]] virtual bool has_context(std::uint32_t context) const noexcept = 0;
	virtual bool destroy_context(std::uint32_t context) = 0;
	virtual bool submit(std::uint32_t context, std::span<std::uint32_t> words) = 0;
	/* False when there will be no answer. */
	virtual bool fence(std::uint32_t context, std::uint32_t ring, std::uint64_t fence) = 0;

	/* Memory of the program's own, which others can get. */
	virtual bool create_resource(std::uint32_t context, std::uint32_t resource,
		std::uint64_t blob, std::uint64_t size, std::uint32_t flags) = 0;
	/* A program gets a resource of another's or of the renderer's. */
	virtual bool attach(std::uint32_t context, std::uint32_t resource) = 0;
	virtual void detach(std::uint32_t context, std::uint32_t resource) = 0;
	virtual bool destroy_resource(std::uint32_t resource) = 0;
	struct Mapping final {
		/* The memory stays as long as somebody has this. */
		std::shared_ptr<void> hold;
		std::span<std::byte> memory;
		std::uint32_t caching{};
	};
	[[nodiscard]] virtual Mapping map(std::uint32_t resource) = 0;

	virtual void reset() = 0;
	/* For the log; empty when nobody used it. */
	[[nodiscard]] virtual std::string describe_use() const = 0;
};

class Renderer {
public:
	virtual ~Renderer() = default;

	/* Virgl's capability set 1 or 2; empty for others. */
	[[nodiscard]] virtual std::span<const std::byte> capabilities(
		std::uint32_t set) const noexcept = 0;

	/* These return whether the guest asked for something that exists. */
	virtual bool create_context(std::uint32_t context) = 0;
	virtual bool destroy_context(std::uint32_t context) = 0;
	virtual bool create_resource(std::uint32_t resource, const Shape &shape) = 0;
	virtual bool destroy_resource(std::uint32_t resource) = 0;
	virtual bool set_backing(std::uint32_t resource, Backing backing) = 0;
	virtual bool submit(std::uint32_t context, std::span<const std::uint32_t> words) = 0;
	virtual bool transfer(std::uint32_t context, const Transfer &transfer) = 0;
	/* A picture of that size from layers, the lowest first, on black. */
	virtual bool show(std::span<const Layer> layers, unsigned width, unsigned height) = 0;
	bool show(std::uint32_t resource, unsigned width, unsigned height)
	{
		const Layer::Place all{0, 0, static_cast<float>(width), static_cast<float>(height)};
		const Layer layer{.resource = resource, .from = all, .to = all};
		return show({&layer, 1}, width, height);
	}

	/* A resource that a program described before with a number of its own. */
	virtual bool create_blob(std::uint32_t, std::uint32_t, std::uint64_t) { return false; }
	/* Null when the driver has no Vulkan. */
	[[nodiscard]] virtual VulkanPrograms *vulkan() noexcept { return nullptr; }
	/* runtime/venus/borrow_check.hpp */
	[[nodiscard]] virtual bool check_borrowing(std::span<std::byte>,
		const std::function<void(const std::string &)> &)
	{
		return false;
	}

	/* Starts what was asked for so far. */
	virtual std::unique_ptr<Work> start() = 0;
	/* Waits until it is done. On any thread. */
	virtual void wait(Work &work) = 0;
	/* Gives the guest the results of its queries. After wait(). */
	virtual void finish(Work &work) = 0;

	/* Forgets everything of the guest's. */
	virtual void reset() = 0;

	/* Puts a picture of the program's own on the screen, over the guest's, until
	 * uncover(). False when there is no screen, or when the driver is busy for long:
	 * the program should still hear its user then, and can try again. On any
	 * thread. */
	virtual bool cover(const Picture &picture) = 0;
	virtual bool uncover() = 0;
	/* A small one that stays in the upper left corner of each picture of the guest's, blended by
	 * its alpha, which the colours are not multiplied with. `size` is how large it is on the
	 * screen. Null takes it away. The guest's next picture brings the change along, and when
	 * none comes, update_overlay() does, which wants to be called often. Neither waits for the
	 * driver. On any thread. */
	virtual void set_overlay(const Picture *picture, float size) = 0;
	virtual void update_overlay() = 0;
	/* How many pictures the guest has finished. On any thread. */
	[[nodiscard]] virtual std::uint64_t pictures() const noexcept = 0;
};

/* `driver` names one of the host's; empty for the usual one. `show` gets the
 * pictures where the renderer does not put them on a screen itself. Null, with a
 * message on stderr, when there is no such driver. */
[[nodiscard]] std::unique_ptr<Renderer> make_renderer(std::string_view driver, ShowPicture show);

/* On the test host: who gets the pictures of a renderer that was made without
 * anyone. The console's go on its screen. */
void set_picture_output(ShowPicture show);

/* Where the messages of the driver go, instead of stderr. For the console. */
void set_message_output(void (*output)(std::string_view));

/* One that draws nothing and needs nothing. */
[[nodiscard]] std::unique_ptr<Renderer> make_blank_renderer();

} // namespace ouncarium::graphics
