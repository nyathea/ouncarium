// SPDX-License-Identifier: GPL-2.0-or-later
/* A decoder on a thread of its own. The calls return at once, and are for one other
 * thread. */
#pragma once

#include "runtime/video/decoder.hpp"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace ouncarium::video {

class Worker final {
public:
	/* `changed` runs on the decoder's thread, when there is something to look at. */
	Worker(Codec codec, MakeDecoder make, std::function<void()> changed);
	~Worker();
	Worker(const Worker &) = delete;
	Worker &operator=(const Worker &) = delete;

	void decode(Packet &&packet);
	/* The pictures of everything so far are wanted; done() says when they are there. */
	void end();
	/* Neither packets nor pictures of before are wanted. */
	void forget();

	/* Packets that the decoder has not taken. */
	[[nodiscard]] std::size_t waiting() const;
	[[nodiscard]] std::size_t pictures() const;
	[[nodiscard]] bool done() const;
	/* There is no decoder for this, or none any more. */
	[[nodiscard]] bool failed() const noexcept { return failed_; }
	/* The next picture, or null. It stays there until drop(). */
	[[nodiscard]] const Picture *front() const;
	void drop();

private:
	enum class Kind { packet, end, forget };
	struct Job final {
		Kind kind{};
		Packet packet;
	};

	void run(const MakeDecoder &make);
	void show(std::unique_ptr<Picture> picture);

	const Codec codec_;
	const std::function<void()> changed_;
	mutable std::mutex mutex_;
	std::condition_variable wake_;
	std::deque<Job> jobs_;
	std::deque<std::unique_ptr<Picture>> pictures_;
	bool busy_{};
	bool stopping_{};
	std::atomic<bool> interrupted_{false};
	std::atomic<bool> failed_{false};
	std::thread thread_;
};

} // namespace ouncarium::video
