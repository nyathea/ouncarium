// SPDX-License-Identifier: GPL-2.0-or-later
/* A video decoder for the guest, as Kernarium's Linux driver wants it
 * (drivers/media/virtio, a V4L2 device). Its service for Android puts coded pictures in
 * and gets decoded ones back, in buffers of its own. What answers what, and when, is
 * after Kernarium's darwin/device/video/virtio_video_device.cpp. */
#pragma once

#include "runtime/devices/video_protocol.hpp"
#include "runtime/devices/virtio.hpp"
#include "runtime/video/decoder.hpp"

#include <deque>
#include <map>

namespace ouncarium::video {
class Headers;
class Worker;
}

namespace ouncarium::devices {

class Video final : public Device {
public:
	explicit Video(video::MakeDecoder make);
	~Video() override;

private:
	/* Memory of the guest's in pieces. */
	using Pieces = std::vector<std::span<std::byte>>;
	struct Buffer final {
		std::vector<Pieces> parts;
		bool queued{};
	};
	/* A coded picture that the decoder has no room for yet, in the guest's memory. */
	struct Coded final {
		Request request;
		std::uint32_t buffer{};
		std::uint64_t timestamp{};
		std::uint32_t bytes{};
	};
	struct Empty final {
		Request request;
		std::uint32_t buffer{};
	};
	/* A coded picture that changed the size of all that follow. It goes back only when
	 * the guest has buffers for them: a guest that waits for all of them to come back
	 * must not miss the change. */
	struct Change final {
		Request request;
		std::uint32_t buffer{};
		virtio_video_resource_queue_resp answer{};
	};
	struct Stream final {
		std::uint32_t coded{};
		virtio_video_params input{};
		virtio_video_params output{};
		std::map<std::uint32_t, Buffer> inputs;
		std::map<std::uint32_t, Buffer> outputs;
		std::deque<Coded> waiting;
		std::deque<Empty> empty;
		std::deque<Change> changes;
		/* Whether the guest said what it wants, and what it was told. */
		bool settled{};
		bool told{};
		unsigned told_width{};
		unsigned told_height{};
		/* It was told of another size, and has not set its buffers up yet. */
		bool changing{};
		/* The size in the last coded picture. */
		unsigned width{};
		unsigned height{};
		/* All that is there is wanted, the decoder was told, and the guest too. */
		bool draining{};
		bool told_end{};
		bool ended{};
		bool failed{};
		std::uint64_t taken{};
		std::uint64_t shown{};
		std::unique_ptr<video::Headers> headers;
		std::unique_ptr<video::Worker> worker;
	};
	using Bytes = std::vector<std::byte>;

	void handle(Request &&request) override;
	void run() override;
	void reset() override;
	void read_config(std::size_t offset, std::span<std::byte> bytes) override;

	/* Empty when the request stays with the device. */
	Bytes answer(Request &request, std::span<const std::byte> command);
	Bytes create(std::uint32_t id, std::span<const std::byte> command);
	Bytes set_params(std::uint32_t id, Stream &stream, std::span<const std::byte> command);
	Bytes attach(std::uint32_t id, Stream &stream, std::span<const std::byte> command);
	Bytes queue(Request &request, std::uint32_t id, Stream &stream,
		std::span<const std::byte> command);
	Bytes clear(std::uint32_t id, Stream &stream, std::span<const std::byte> command);
	void open(Stream &stream, std::uint32_t coded);

	/* Moves everything on that can. */
	void drive(std::uint32_t id, Stream &stream);
	bool give_picture(std::uint32_t id, Stream &stream);
	void tell_size(std::uint32_t id, Stream &stream, unsigned width, unsigned height);
	void release_changes(Stream &stream);
	void cancel_inputs(std::uint32_t id, Stream &stream);
	void cancel_outputs(std::uint32_t id, Stream &stream);
	void event(std::uint32_t id, std::uint32_t type);
	void send_events();
	void finish(const Request &request, const virtio_video_resource_queue_resp &answer);

	const video::MakeDecoder make_;
	std::map<std::uint32_t, Stream> streams_;
	std::deque<virtio_video_event> events_;
};

} // namespace ouncarium::devices
