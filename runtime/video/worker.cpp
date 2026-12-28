// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/video/worker.hpp"

#include <cstdio>
#include <utility>

namespace ouncarium::video {

Worker::Worker(Codec codec, MakeDecoder make, std::function<void()> changed)
	: codec_{codec}, changed_{std::move(changed)},
	  thread_{[this, make = std::move(make)] { run(make); }}
{
}

Worker::~Worker()
{
	forget();
	{
		const std::lock_guard lock{mutex_};
		stopping_ = true;
	}
	wake_.notify_one();
	thread_.join();
}

void Worker::decode(Packet &&packet)
{
	{
		const std::lock_guard lock{mutex_};
		jobs_.push_back({Kind::packet, std::move(packet)});
	}
	wake_.notify_one();
}

void Worker::end()
{
	{
		const std::lock_guard lock{mutex_};
		jobs_.push_back({.kind = Kind::end, .packet = {}});
	}
	wake_.notify_one();
}

void Worker::forget()
{
	/* A decoder may wait for its pictures to come back. They end without the lock. */
	std::deque<std::unique_ptr<Picture>> old;
	{
		const std::lock_guard lock{mutex_};
		interrupted_ = true;
		jobs_.clear();
		jobs_.push_back({.kind = Kind::forget, .packet = {}});
		old.swap(pictures_);
	}
	wake_.notify_one();
}

std::size_t Worker::waiting() const
{
	const std::lock_guard lock{mutex_};
	return jobs_.size();
}

std::size_t Worker::pictures() const
{
	const std::lock_guard lock{mutex_};
	return pictures_.size();
}

bool Worker::done() const
{
	const std::lock_guard lock{mutex_};
	return jobs_.empty() && !busy_;
}

const Picture *Worker::front() const
{
	const std::lock_guard lock{mutex_};
	return pictures_.empty() ? nullptr : pictures_.front().get();
}

void Worker::drop()
{
	std::unique_ptr<Picture> old;
	const std::lock_guard lock{mutex_};
	if (pictures_.empty())
		return;
	old = std::move(pictures_.front());
	pictures_.pop_front();
}

void Worker::show(std::unique_ptr<Picture> picture)
{
	{
		const std::lock_guard lock{mutex_};
		if (interrupted_)
			return;
		pictures_.push_back(std::move(picture));
	}
	changed_();
}

void Worker::run(const MakeDecoder &make)
{
	const auto decoder = make({.codec = codec_,
		.show = [this](std::unique_ptr<Picture> picture) { show(std::move(picture)); },
		.interrupted = interrupted_});
	bool good = decoder != nullptr;
	failed_ = !good;
	std::unique_lock lock{mutex_};
	for (;;) {
		if (jobs_.empty()) {
			if (stopping_)
				return;
			lock.unlock();
			const bool more = good && decoder->poll();
			lock.lock();
			if (!more)
				wake_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
			continue;
		}
		const auto job = std::move(jobs_.front());
		jobs_.pop_front();
		busy_ = true;
		if (job.kind == Kind::forget)
			interrupted_ = false;
		lock.unlock();
		if (good && job.kind == Kind::forget) {
			decoder->forget();
		} else if (good && !(job.kind == Kind::end ? decoder->end() : decoder->decode(job.packet))) {
			good = false;
			failed_ = true;
			(void)std::fprintf(stderr, "video: %s cannot go on\n", name_of(codec_));
		}
		lock.lock();
		busy_ = false;
		lock.unlock();
		changed_();
		lock.lock();
	}
}

} // namespace ouncarium::video
