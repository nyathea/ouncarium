// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/devices/video.hpp"

#include "runtime/video/headers.hpp"
#include "runtime/video/worker.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <utility>

namespace ouncarium::devices {
namespace {

using video::Codec;

constexpr unsigned device_id = 31;
/* The first queue has the commands. */
constexpr unsigned events = 1;
constexpr std::uint32_t input = VIRTIO_VIDEO_QUEUE_TYPE_INPUT;
constexpr std::uint32_t output = VIRTIO_VIDEO_QUEUE_TYPE_OUTPUT;
constexpr std::uint32_t largest_packet = 8U << 20U;
constexpr std::uint32_t largest_width = 4096, largest_height = 2304, smallest_side = 64;
constexpr unsigned most_streams = 16, most_buffers = 64;
/* Decoded pictures that wait for a buffer, and coded ones for the decoder. */
constexpr std::size_t pictures_ahead = 2, packets_ahead = 2;
/* A guest that does not say what it wants by then never will. */
constexpr std::size_t patience = 32;

struct Known final {
	std::uint32_t format;
	Codec codec;
	std::uint32_t profile;
	/* The levels up to the largest picture, from this on. */
	std::uint32_t first_level;
	std::uint32_t last_level;
};
constexpr std::array known{
	Known{VIRTIO_VIDEO_FORMAT_H264, Codec::h264, VIRTIO_VIDEO_PROFILE_H264_HIGH,
		VIRTIO_VIDEO_LEVEL_H264_1_0, VIRTIO_VIDEO_LEVEL_H264_5_2},
	Known{VIRTIO_VIDEO_FORMAT_HEVC, Codec::hevc, VIRTIO_VIDEO_PROFILE_HEVC_MAIN,
		VIRTIO_VIDEO_LEVEL_HEVC_1, VIRTIO_VIDEO_LEVEL_HEVC_5_1},
	Known{VIRTIO_VIDEO_FORMAT_VP9, Codec::vp9, VIRTIO_VIDEO_PROFILE_VP9_PROFILE0, 1, 0},
};
struct Profile final {
	std::uint32_t format;
	std::uint32_t profile;
};
constexpr std::array profiles{
	Profile{VIRTIO_VIDEO_FORMAT_H264, VIRTIO_VIDEO_PROFILE_H264_BASELINE},
	Profile{VIRTIO_VIDEO_FORMAT_H264, VIRTIO_VIDEO_PROFILE_H264_CONSTRAINED_BASELINE},
	Profile{VIRTIO_VIDEO_FORMAT_H264, VIRTIO_VIDEO_PROFILE_H264_MAIN},
	Profile{VIRTIO_VIDEO_FORMAT_H264, VIRTIO_VIDEO_PROFILE_H264_HIGH},
	Profile{VIRTIO_VIDEO_FORMAT_H264, VIRTIO_VIDEO_PROFILE_H264_CONSTRAINED_HIGH},
	Profile{VIRTIO_VIDEO_FORMAT_HEVC, VIRTIO_VIDEO_PROFILE_HEVC_MAIN},
	Profile{VIRTIO_VIDEO_FORMAT_HEVC, VIRTIO_VIDEO_PROFILE_HEVC_MAIN10},
	Profile{VIRTIO_VIDEO_FORMAT_VP9, VIRTIO_VIDEO_PROFILE_VP9_PROFILE0},
	Profile{VIRTIO_VIDEO_FORMAT_VP9, VIRTIO_VIDEO_PROFILE_VP9_PROFILE2},
};

const Known *find_known(std::uint32_t format) noexcept
{
	const auto found = std::ranges::find(known, format, &Known::format);
	return found == known.end() ? nullptr : &*found;
}

template<typename Value>
void append(std::vector<std::byte> &bytes, const Value &value)
{
	const auto more = std::as_bytes(std::span{&value, 1});
	bytes.insert(bytes.end(), more.begin(), more.end());
}
template<typename Value>
std::vector<std::byte> bytes_of(const Value &value)
{
	std::vector<std::byte> bytes;
	append(bytes, value);
	return bytes;
}
std::vector<std::byte> reply(std::uint32_t id, std::uint32_t type = VIRTIO_VIDEO_RESP_OK_NODATA)
{
	return bytes_of(virtio_video_cmd_hdr{type, id});
}
std::vector<std::byte> refuse(std::uint32_t id)
{
	return reply(id, VIRTIO_VIDEO_RESP_ERR_INVALID_PARAMETER);
}
/* False when it is not all there. */
template<typename Value>
bool load(std::span<const std::byte> bytes, Value &value, std::size_t offset = 0)
{
	if (bytes.size() < offset || bytes.size() - offset < sizeof(value))
		return false;
	std::memcpy(&value, bytes.data() + offset, sizeof(value));
	return true;
}

/* The one format of decoded pictures is NV12, brightness and colours in a buffer each.
 * Android's allocator starts a row every 16 bytes. */
constexpr std::uint32_t raw = VIRTIO_VIDEO_FORMAT_NV12;
constexpr std::uint32_t stride_of(std::uint32_t width) noexcept { return (width + 15) / 16 * 16; }

virtio_video_params describe_output(std::uint32_t width, std::uint32_t height, unsigned reorder)
{
	constexpr std::uint32_t most = 32;
	virtio_video_params params{};
	params.queue_type = output;
	params.format = raw;
	params.frame_width = params.crop.width = width;
	params.frame_height = params.crop.height = height;
	/* A guest that shows a picture only when the next is there has one more than those
	 * that wait for their turn. */
	params.min_buffers = std::min(most, std::max(4U, reorder + 1));
	params.max_buffers = most;
	params.frame_rate = 30;
	params.num_planes = 2;
	const auto stride = stride_of(width);
	params.plane_formats[0] = {stride * height, stride};
	params.plane_formats[1] = {stride * ((height + 1) / 2), stride};
	return params;
}

virtio_video_params describe_input(std::uint32_t format, std::uint32_t width, std::uint32_t height,
	std::uint32_t asked)
{
	const auto pixels = std::uint64_t{width} * height;
	const std::uint32_t enough = pixels <= 1280 * 720 ? 1U << 20U :
		pixels <= 1920 * 1088 ? 2U << 20U : 4U << 20U;
	virtio_video_params params{};
	params.queue_type = input;
	params.format = format;
	params.frame_width = params.crop.width = width;
	params.frame_height = params.crop.height = height;
	params.min_buffers = 1;
	params.max_buffers = 32;
	params.frame_rate = 30;
	params.num_planes = 1;
	params.plane_formats[0].plane_size = std::clamp(asked, enough, largest_packet);
	return params;
}

std::vector<std::byte> describe_formats(std::uint32_t id, std::uint32_t queue_type)
{
	if (queue_type != input && queue_type != output)
		return refuse(id);
	std::vector<std::uint32_t> formats;
	if (queue_type == input)
		for (const auto &one : known)
			formats.push_back(one.format);
	else
		formats.push_back(raw);
	virtio_video_query_capability_resp head{};
	head.hdr = {VIRTIO_VIDEO_RESP_OK_QUERY_CAPABILITY, id};
	head.num_descs = static_cast<std::uint32_t>(formats.size());
	auto answer = bytes_of(head);
	for (const auto format : formats) {
		virtio_video_format_desc one{};
		/* Which of the other queue's formats go with it: all. */
		one.mask = queue_type == input ? 1 : (1U << known.size()) - 1;
		one.format = format;
		one.planes_layout = queue_type == input ? VIRTIO_VIDEO_PLANES_LAYOUT_SINGLE_BUFFER :
			VIRTIO_VIDEO_PLANES_LAYOUT_PER_PLANE;
		one.plane_align = 1;
		one.num_frames = 1;
		append(answer, one);
		virtio_video_format_frame size{};
		size.width = {.min = smallest_side, .max = largest_width, .step = 1, .padding = {}};
		size.height = {.min = smallest_side, .max = largest_height, .step = 1, .padding = {}};
		size.num_rates = 1;
		append(answer, size);
		append(answer, virtio_video_format_range{.min = 1, .max = 60, .step = 1, .padding = {}});
	}
	return answer;
}

std::vector<std::byte> describe_control(std::uint32_t id, std::uint32_t control, std::uint32_t format)
{
	std::vector<std::uint32_t> values;
	if (control == VIRTIO_VIDEO_CONTROL_PROFILE) {
		for (const auto &one : profiles)
			if (one.format == format)
				values.push_back(one.profile);
	} else if (control == VIRTIO_VIDEO_CONTROL_LEVEL) {
		if (const auto *const one = find_known(format); one != nullptr)
			for (auto level = one->first_level; level <= one->last_level; ++level)
				values.push_back(level);
	} else {
		return reply(id, VIRTIO_VIDEO_RESP_ERR_UNSUPPORTED_CONTROL);
	}
	auto answer = reply(id, VIRTIO_VIDEO_RESP_OK_QUERY_CONTROL);
	virtio_video_query_control_resp_profile count{};
	count.num = static_cast<std::uint32_t>(values.size());
	append(answer, count);
	for (const auto value : values)
		append(answer, value);
	return answer;
}

virtio_video_resource_queue_resp queued(std::uint32_t id, std::uint64_t timestamp,
	std::uint32_t flags = 0)
{
	virtio_video_resource_queue_resp answer{};
	answer.hdr = {VIRTIO_VIDEO_RESP_OK_RESOURCE_QUEUE, id};
	answer.flags = flags;
	answer.timestamp = timestamp;
	return answer;
}

/* The rows of a picture, one after the other, into memory in pieces. */
class Rows final {
public:
	explicit Rows(std::span<const std::span<std::byte>> pieces) : pieces_{pieces} {}

	/* False when the memory ends before. */
	template<typename Read>
	bool put(std::size_t bytes, std::size_t stride, const Read &read)
	{
		if (index_ < pieces_.size() && pieces_[index_].size() - offset_ >= bytes) {
			read(pieces_[index_].subspan(offset_, bytes));
		} else {
			row_.resize(bytes);
			read(std::span{row_});
			auto index = index_;
			auto offset = offset_;
			for (std::span<const std::byte> rest{row_}; !rest.empty(); offset = 0, ++index) {
				if (index >= pieces_.size())
					return false;
				const auto piece = pieces_[index].subspan(offset);
				const auto count = std::min(piece.size(), rest.size());
				std::memcpy(piece.data(), rest.data(), count);
				rest = rest.subspan(count);
			}
		}
		for (offset_ += stride; index_ < pieces_.size() && offset_ >= pieces_[index_].size();)
			offset_ -= pieces_[index_++].size();
		return true;
	}

private:
	std::span<const std::span<std::byte>> pieces_;
	std::size_t index_{};
	std::size_t offset_{};
	std::vector<std::byte> row_;
};

} // namespace

Video::Video(video::MakeDecoder make)
	: Device{device_id, 2, 256, (1U << VIRTIO_VIDEO_F_RESOURCE_GUEST_PAGES) |
		(1U << VIRTIO_VIDEO_F_RESOURCE_NON_CONTIG)}, make_{std::move(make)}
{
	/* The guest's empty buffers for events wait until there is one. */
	set_handled(events, false);
}

Video::~Video() = default;

void Video::read_config(std::size_t offset, std::span<std::byte> bytes)
{
	const virtio_video_config config{UML_VIRTIO_VIDEO_VERSION, 4096, 512};
	const auto all = std::as_bytes(std::span{&config, 1});
	std::ranges::fill(bytes, std::byte{});
	if (offset < all.size())
		std::ranges::copy(all.subspan(offset, std::min(bytes.size(), all.size() - offset)),
			bytes.begin());
}

void Video::reset()
{
	streams_.clear();
	events_.clear();
}

void Video::run()
{
	for (auto &[id, stream] : streams_)
		drive(id, stream);
	send_events();
}

void Video::handle(Request &&request)
{
	Bytes command(request.input_bytes());
	(void)request.read(0, command);
	auto result = answer(request, command);
	if (!result.empty()) {
		if (result.size() > request.output_bytes()) {
			virtio_video_cmd_hdr head{};
			(void)load(command, head);
			result = refuse(head.stream_id);
		}
		complete(request, request.write(0, result));
	}
	send_events();
}

void Video::finish(const Request &request, const virtio_video_resource_queue_resp &answer)
{
	complete(request, request.write(0, std::as_bytes(std::span{&answer, 1})));
}

void Video::event(std::uint32_t id, std::uint32_t type)
{
	events_.push_back({type, id});
}

void Video::send_events()
{
	Request empty;
	while (!events_.empty() && take(events, empty)) {
		complete(empty, empty.write(0, std::as_bytes(std::span{&events_.front(), 1})));
		events_.pop_front();
	}
}

Video::Bytes Video::answer(Request &request, std::span<const std::byte> command)
{
	virtio_video_cmd_hdr head{};
	if (!load(command, head))
		return refuse(0);
	const auto id = head.stream_id;
	if (head.type == VIRTIO_VIDEO_CMD_QUERY_CAPABILITY) {
		virtio_video_query_capability asked{};
		return load(command, asked) ? describe_formats(id, asked.queue_type) : refuse(id);
	}
	if (head.type == VIRTIO_VIDEO_CMD_QUERY_CONTROL) {
		virtio_video_query_control asked{};
		virtio_video_query_control_profile more{};
		return load(command, asked) && load(command, more, sizeof(asked)) ?
			describe_control(id, asked.control, more.format) : refuse(id);
	}
	if (head.type == VIRTIO_VIDEO_CMD_STREAM_CREATE)
		return create(id, command);
	const auto found = streams_.find(id);
	if (found == streams_.end())
		return reply(id, VIRTIO_VIDEO_RESP_ERR_INVALID_STREAM_ID);
	auto &stream = found->second;
	switch (head.type) {
	case VIRTIO_VIDEO_CMD_STREAM_DESTROY:
		cancel_outputs(id, stream);
		cancel_inputs(id, stream);
		if (stream.taken != 0)
			(void)std::fprintf(stderr, "video: stream %u ended, %ux%u, %llu packets, %llu pictures\n",
				id, stream.width, stream.height,
				static_cast<unsigned long long>(stream.taken),
				static_cast<unsigned long long>(stream.shown));
		streams_.erase(found);
		return reply(id);
	case VIRTIO_VIDEO_CMD_STREAM_DRAIN:
		stream.settled = true;
		stream.draining = true;
		stream.told_end = stream.ended = false;
		release_changes(stream);
		/* The decoder is told when it has all packets. */
		drive(id, stream);
		return reply(id);
	case VIRTIO_VIDEO_CMD_GET_PARAMS: {
		virtio_video_get_params asked{};
		if (!load(command, asked) || (asked.queue_type != input && asked.queue_type != output))
			return refuse(id);
		return bytes_of(virtio_video_get_params_resp{{VIRTIO_VIDEO_RESP_OK_GET_PARAMS, id},
			asked.queue_type == input ? stream.input : stream.output});
	}
	case VIRTIO_VIDEO_CMD_SET_PARAMS: return set_params(id, stream, command);
	case VIRTIO_VIDEO_CMD_RESOURCE_ATTACH: return attach(id, stream, command);
	case VIRTIO_VIDEO_CMD_RESOURCE_QUEUE: return queue(request, id, stream, command);
	case VIRTIO_VIDEO_CMD_QUEUE_CLEAR:
	case VIRTIO_VIDEO_CMD_QUEUE_DETACH_RESOURCES: return clear(id, stream, command);
	case VIRTIO_VIDEO_CMD_GET_CONTROL: {
		virtio_video_get_control asked{};
		const auto *const one = find_known(stream.coded);
		if (!load(command, asked))
			return refuse(id);
		virtio_video_control_val_profile value{};
		if (asked.control == VIRTIO_VIDEO_CONTROL_PROFILE)
			value.profile = one->profile;
		else if (asked.control == VIRTIO_VIDEO_CONTROL_LEVEL && one->first_level <= one->last_level)
			value.profile = one->last_level;
		else
			return reply(id, VIRTIO_VIDEO_RESP_ERR_UNSUPPORTED_CONTROL);
		auto result = reply(id, VIRTIO_VIDEO_RESP_OK_GET_CONTROL);
		append(result, value);
		return result;
	}
	default: return reply(id, VIRTIO_VIDEO_RESP_ERR_INVALID_OPERATION);
	}
}

void Video::open(Stream &stream, std::uint32_t coded)
{
	const auto codec = find_known(coded)->codec;
	stream.coded = coded;
	stream.settled = stream.told = false;
	stream.headers = std::make_unique<video::Headers>(codec);
	stream.worker = nullptr;
	stream.failed = false;
	stream.output = describe_output(128, 128, 0);
}

Video::Bytes Video::create(std::uint32_t id, std::span<const std::byte> command)
{
	virtio_video_stream_create asked{};
	if (!load(command, asked) || id == 0 || streams_.contains(id) ||
	    streams_.size() >= most_streams || asked.in_mem_type != 0 || asked.out_mem_type != 0 ||
	    find_known(asked.coded_format) == nullptr)
		return refuse(id);
	auto &stream = streams_[id];
	open(stream, asked.coded_format);
	stream.input = describe_input(asked.coded_format, 128, 128, largest_packet);
	return reply(id);
}

Video::Bytes Video::set_params(std::uint32_t id, Stream &stream, std::span<const std::byte> command)
{
	virtio_video_set_params asked{};
	if (!load(command, asked))
		return refuse(id);
	const auto &params = asked.params;
	const auto width = params.frame_width, height = params.frame_height;
	if (width == 0 || height == 0 || width > largest_width || height > largest_height)
		return refuse(id);
	if (params.queue_type == input) {
		if (find_known(params.format) == nullptr)
			return refuse(id);
		if (params.format != stream.coded) {
			if (!stream.inputs.empty() || !stream.outputs.empty() || stream.told)
				return refuse(id);
			open(stream, params.format);
			stream.output = describe_output(width, height, 0);
		}
		stream.input = describe_input(params.format, width, height,
			params.num_planes == 0 ? 0 : params.plane_formats[0].plane_size);
		return reply(id);
	}
	if (params.queue_type != output || params.format != raw)
		return refuse(id);
	stream.settled = true;
	stream.output = describe_output(width, height, stream.headers->format().reorder);
	if (width == stream.told_width && height == stream.told_height) {
		stream.changing = false;
		release_changes(stream);
	}
	drive(id, stream);
	return reply(id);
}

Video::Bytes Video::attach(std::uint32_t id, Stream &stream, std::span<const std::byte> command)
{
	virtio_video_resource_attach asked{};
	if (!load(command, asked) || (asked.queue_type != input && asked.queue_type != output) ||
	    asked.resource_id == 0)
		return refuse(id);
	auto &buffers = asked.queue_type == input ? stream.inputs : stream.outputs;
	const auto old = buffers.find(asked.resource_id);
	if (old == buffers.end() ? buffers.size() >= most_buffers : old->second.queued)
		return refuse(id);
	Buffer buffer;
	const auto parts = (asked.queue_type == input ? stream.input : stream.output).num_planes;
	auto rest = command.subspan(sizeof(asked));
	for (unsigned part = 0; part < parts; ++part) {
		constexpr std::size_t head = offsetof(virtio_video_resource_sg_list, entries);
		std::uint32_t count{};
		if (!load(rest, count) || rest.size() < head || count == 0 ||
		    count > (rest.size() - head) / sizeof(virtio_video_resource_sg_entry))
			return refuse(id);
		auto &pieces = buffer.parts.emplace_back();
		for (std::uint32_t index = 0; index < count; ++index) {
			virtio_video_resource_sg_entry entry{};
			(void)load(rest, entry, head + index * sizeof(entry));
			const auto piece = memory(entry.addr, entry.length);
			if (piece.empty() || entry.flags != 0)
				return refuse(id);
			/* Pages next to each other are one piece. */
			if (!pieces.empty() && pieces.back().data() + pieces.back().size() == piece.data())
				pieces.back() = {pieces.back().data(), pieces.back().size() + piece.size()};
			else
				pieces.push_back(piece);
		}
		rest = rest.subspan(head + count * sizeof(virtio_video_resource_sg_entry));
	}
	buffers.insert_or_assign(asked.resource_id, std::move(buffer));
	return reply(id);
}

Video::Bytes Video::queue(Request &request, std::uint32_t id, Stream &stream,
	std::span<const std::byte> command)
{
	virtio_video_resource_queue asked{};
	if (!load(command, asked) || (asked.queue_type != input && asked.queue_type != output) ||
	    request.output_bytes() < sizeof(virtio_video_resource_queue_resp))
		return refuse(id);
	auto &buffers = asked.queue_type == input ? stream.inputs : stream.outputs;
	const auto found = buffers.find(asked.resource_id);
	if (found == buffers.end())
		return reply(id, VIRTIO_VIDEO_RESP_ERR_INVALID_RESOURCE_ID);
	auto &buffer = found->second;
	if (buffer.queued)
		return refuse(id);
	if (asked.queue_type == output) {
		/* To start with what it was given is an answer too. */
		stream.settled = true;
		buffer.queued = true;
		stream.empty.push_back({std::move(request), asked.resource_id});
	} else {
		std::size_t there = 0;
		for (const auto piece : buffer.parts[0])
			there += piece.size();
		if (asked.data_sizes[0] == 0 || asked.data_sizes[0] > std::min<std::size_t>(largest_packet, there))
			return refuse(id);
		buffer.queued = true;
		stream.draining = stream.told_end = stream.ended = false;
		stream.waiting.push_back({std::move(request), asked.resource_id, asked.timestamp,
			asked.data_sizes[0]});
		if (stream.waiting.size() >= patience)
			stream.settled = true;
	}
	drive(id, stream);
	return {};
}

Video::Bytes Video::clear(std::uint32_t id, Stream &stream, std::span<const std::byte> command)
{
	virtio_video_queue_clear asked{};
	if (!load(command, asked) || (asked.queue_type != input && asked.queue_type != output))
		return refuse(id);
	const bool detach = asked.hdr.type == VIRTIO_VIDEO_CMD_QUEUE_DETACH_RESOURCES;
	if (asked.queue_type == output) {
		cancel_outputs(id, stream);
		stream.changing = false;
		release_changes(stream);
		if (detach)
			stream.outputs.clear();
	} else {
		/* The guest goes to another place in the video. It does not say again what the
		 * pictures are like. */
		cancel_inputs(id, stream);
		if (stream.worker != nullptr)
			stream.worker->forget();
		stream.draining = stream.told_end = stream.ended = false;
		if (detach)
			stream.inputs.clear();
	}
	return reply(id);
}

void Video::release_changes(Stream &stream)
{
	for (const auto &change : stream.changes) {
		stream.inputs[change.buffer].queued = false;
		finish(change.request, change.answer);
	}
	stream.changes.clear();
}

void Video::cancel_inputs(std::uint32_t id, Stream &stream)
{
	for (const auto &coded : stream.waiting) {
		stream.inputs[coded.buffer].queued = false;
		finish(coded.request, queued(id, coded.timestamp, VIRTIO_VIDEO_DEQUEUE_FLAG_ERR));
	}
	stream.waiting.clear();
	release_changes(stream);
}

void Video::cancel_outputs(std::uint32_t id, Stream &stream)
{
	for (const auto &empty : stream.empty) {
		stream.outputs[empty.buffer].queued = false;
		finish(empty.request, queued(id, 0, VIRTIO_VIDEO_DEQUEUE_FLAG_ERR));
	}
	stream.empty.clear();
}

void Video::tell_size(std::uint32_t id, Stream &stream, unsigned width, unsigned height)
{
	stream.output = describe_output(width, height, stream.headers->format().reorder);
	stream.told = true;
	stream.told_width = width;
	stream.told_height = height;
	event(id, VIRTIO_VIDEO_EVENT_DECODER_RESOLUTION_CHANGED);
}

/* False when there is none, or nowhere to put it. */
bool Video::give_picture(std::uint32_t id, Stream &stream)
{
	if (stream.changing)
		return false;
	const auto *const worker = stream.worker.get();
	const auto *const picture = worker == nullptr ? nullptr : worker->front();
	const bool changes = picture != nullptr && (picture->width != stream.told_width ||
		picture->height != stream.told_height);
	if (changes) {
		/* The last buffer of the old size is empty, and says so. Who drains waits for
		 * the end of everything, and would take that for it. */
		if (!stream.draining) {
			if (stream.empty.empty())
				return false;
			const auto last = std::move(stream.empty.front());
			stream.empty.pop_front();
			stream.outputs[last.buffer].queued = false;
			finish(last.request, queued(id, 0, VIRTIO_VIDEO_DEQUEUE_FLAG_EOS));
		}
		tell_size(id, stream, picture->width, picture->height);
		stream.changing = true;
		return false;
	}
	/* The decoder has to know that it is the end: it may hold pictures back. */
	const bool at_end = picture == nullptr && stream.told_end && !stream.ended &&
		stream.waiting.empty() && (worker == nullptr || (worker->done() && worker->pictures() == 0));
	if (stream.empty.empty() || (picture == nullptr && !at_end))
		return false;
	const auto empty = std::move(stream.empty.front());
	stream.empty.pop_front();
	auto &buffer = stream.outputs[empty.buffer];
	buffer.queued = false;
	if (picture == nullptr) {
		stream.ended = true;
		finish(empty.request, queued(id, 0, VIRTIO_VIDEO_DEQUEUE_FLAG_EOS));
		return true;
	}
	const auto &params = stream.output;
	bool good = buffer.parts.size() == 2 && params.frame_width == picture->width &&
		params.frame_height == picture->height;
	for (unsigned part = 0; good && part < 2; ++part) {
		const auto rows = part == 0 ? picture->height : (picture->height + 1) / 2;
		const std::size_t bytes = part == 0 ? picture->width : (picture->width + 1) / 2 * 2;
		Rows to{buffer.parts[part]};
		for (unsigned row = 0; good && row < rows; ++row)
			good = to.put(bytes, params.plane_formats[part].stride,
				[&](std::span<std::byte> place) { picture->read(part, row, place); });
	}
	auto answer = queued(id, picture->timestamp, good ? 0 : VIRTIO_VIDEO_DEQUEUE_FLAG_ERR);
	if (good)
		for (unsigned part = 0; part < 2; ++part)
			answer.data_sizes[part] = params.plane_formats[part].plane_size;
	finish(empty.request, answer);
	stream.worker->drop();
	++stream.shown;
	return true;
}

void Video::drive(std::uint32_t id, Stream &stream)
{
	/* The size, before the guest chose anything: it waits for that. */
	const auto read = [&stream](const Coded &coded) {
		std::vector<std::uint8_t> bytes(coded.bytes);
		std::size_t done = 0;
		for (const auto piece : stream.inputs[coded.buffer].parts[0]) {
			const auto count = std::min(piece.size(), bytes.size() - done);
			std::memcpy(bytes.data() + done, piece.data(), count);
			if ((done += count) == bytes.size())
				break;
		}
		return bytes;
	};
	const auto look = [&] {
		const auto &format = stream.headers->format();
		if (stream.told || format.width == 0)
			return;
		/* The guest may have made buffers for a size that it guessed. */
		stream.changing = stream.settled && (stream.output.frame_width != format.width ||
			stream.output.frame_height != format.height);
		tell_size(id, stream, format.width, format.height);
	};
	if (!stream.settled && !stream.told && !stream.waiting.empty()) {
		(void)stream.headers->read(read(stream.waiting.back()));
		look();
	}
	if (stream.worker != nullptr && stream.worker->failed() && !std::exchange(stream.failed, true)) {
		cancel_inputs(id, stream);
		cancel_outputs(id, stream);
		event(id, VIRTIO_VIDEO_EVENT_ERROR);
	}
	while (give_picture(id, stream)) {
	}
	while (stream.settled && !stream.waiting.empty()) {
		if (stream.worker == nullptr)
			stream.worker = std::make_unique<video::Worker>(find_known(stream.coded)->codec, make_,
				[this] { wake(); });
		if (stream.worker->pictures() >= pictures_ahead || stream.worker->waiting() >= packets_ahead)
			return;
		const auto coded = std::move(stream.waiting.front());
		stream.waiting.pop_front();
		video::Packet packet{.bytes = read(coded), .timestamp = coded.timestamp, .format = {}};
		packet.format = stream.headers->read(packet.bytes);
		const auto &format = packet.format;
		/* Another size than before, or than the guest guessed. */
		const bool changes = format.width != 0 && (stream.width != 0 ?
			format.width != stream.width || format.height != stream.height :
			!stream.told && (stream.output.frame_width != format.width ||
				stream.output.frame_height != format.height));
		if (format.width != 0) {
			stream.width = format.width;
			stream.height = format.height;
		}
		stream.worker->decode(std::move(packet));
		++stream.taken;
		look();
		auto answer = queued(id, coded.timestamp);
		answer.data_sizes[0] = coded.bytes;
		if (changes) {
			stream.changes.push_back({coded.request, coded.buffer, answer});
		} else {
			stream.inputs[coded.buffer].queued = false;
			finish(coded.request, answer);
		}
	}
	/* All packets are with the decoder: now it can be told of the end, once. */
	if (stream.draining && !stream.ended && stream.waiting.empty()) {
		if (!std::exchange(stream.told_end, true) && stream.worker != nullptr)
			stream.worker->end();
		while (give_picture(id, stream)) {
		}
	}
}

} // namespace ouncarium::devices
