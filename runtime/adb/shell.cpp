// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/adb/shell.hpp"

#include <array>
#include <cstring>
#include <numeric>
#include <utility>

namespace ouncarium::adb {
namespace {

constexpr std::uint32_t word(const char (&name)[5])
{
	return static_cast<std::uint32_t>(name[0]) | static_cast<std::uint32_t>(name[1]) << 8U |
		static_cast<std::uint32_t>(name[2]) << 16U | static_cast<std::uint32_t>(name[3]) << 24U;
}
constexpr std::uint32_t connect = word("CNXN"), prove = word("AUTH"), open = word("OPEN"),
	okay = word("OKAY"), write = word("WRTE"), close = word("CLSE");
/* The version whose messages have a sum of their bytes, which every adbd takes. */
constexpr std::uint32_t version = 0x01000000, largest = 4096;
constexpr std::uint32_t token = 1, signature = 2;
constexpr std::uint32_t own_stream = 1;
/* No command of ours says more. */
constexpr std::size_t most_output = 1U << 16U;

struct Message final {
	std::uint32_t command, first, second;
	std::string data;
};

bool send(Line &line, std::uint32_t command, std::uint32_t first, std::uint32_t second,
	std::string_view data = {})
{
	const auto sum = std::accumulate(data.begin(), data.end(), std::uint32_t{0},
		[](std::uint32_t all, char c) { return all + static_cast<unsigned char>(c); });
	const std::array<std::uint32_t, 6> header{command, first, second,
		static_cast<std::uint32_t>(data.size()), sum, ~command};
	std::string bytes{reinterpret_cast<const char *>(header.data()), sizeof(header)};
	bytes += data;
	return line.send(bytes);
}

std::optional<Message> receive(Line &line)
{
	std::array<std::uint32_t, 6> header;
	const auto bytes = line.receive(sizeof(header));
	if (!bytes)
		return std::nullopt;
	std::memcpy(header.data(), bytes->data(), sizeof(header));
	if (header[5] != ~header[0] || header[3] > largest)
		return std::nullopt;
	Message message{header[0], header[1], header[2], {}};
	if (header[3] != 0) {
		auto data = line.receive(header[3]);
		if (!data)
			return std::nullopt;
		message.data = std::move(*data);
	}
	return message;
}

} // namespace

std::optional<std::string> run(Line &line, const Key &key, std::string_view command)
{
	using namespace std::literals;
	if (!send(line, connect, version, largest, "host::\0"sv))
		return std::nullopt;
	bool proved = false;
	for (;;) {
		const auto message = receive(line);
		if (!message)
			return std::nullopt;
		if (message->command == connect)
			break;
		/* A second question means that it does not take the key. */
		if (message->command != prove || message->first != token ||
		    message->data.size() != 20 || std::exchange(proved, true))
			return std::nullopt;
		const auto bytes = std::as_bytes(std::span{message->data});
		if (!send(line, prove, signature, 0, key.sign(bytes.first<20>())))
			return std::nullopt;
	}
	std::string service = "exec:" + std::string{command};
	service += '\0';
	if (service.size() > largest || !send(line, open, own_stream, 0, service))
		return std::nullopt;
	std::string output;
	for (;;) {
		auto message = receive(line);
		if (!message)
			return std::nullopt;
		/* Such as a word of a stream that was never ours. */
		if (message->second != own_stream)
			continue;
		if (message->command == write) {
			output += message->data;
			if (output.size() > most_output ||
			    !send(line, okay, own_stream, message->first))
				return std::nullopt;
		} else if (message->command == close) {
			(void)send(line, close, own_stream, message->first);
			return output;
		}
	}
}

} // namespace ouncarium::adb
