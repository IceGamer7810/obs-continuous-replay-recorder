#include "recorder-state.hpp"

#include <algorithm>
#include <limits>

namespace crr {

namespace {
int64_t packet_timestamp_ns(const Packet &packet)
{
	if (packet.timebase_den <= 0)
		return packet.dts;
	const int64_t numerator = packet.timebase_num > 0 ? packet.timebase_num : 1;
	return packet.dts * 1000000000LL * numerator / packet.timebase_den;
}
}

PacketBuffer::PacketBuffer(size_t max_packets, size_t max_bytes)
	: max_packets_(max_packets), max_bytes_(max_bytes)
{
	packets_.reserve(std::min<size_t>(max_packets, 1024));
}

void PacketBuffer::set_duration(double seconds)
{
	std::lock_guard<std::mutex> lock(mutex_);
	duration_seconds_ = seconds > 0.0 ? seconds : 0.1;
	evict();
}

void PacketBuffer::add(Packet packet)
{
	std::lock_guard<std::mutex> lock(mutex_);
	bytes_ += packet.data.size();
	packets_.push_back(std::move(packet));
	if (!packets_.empty())
		newest_timestamp_ns_ = packet_timestamp_ns(packets_.back());
	evict();
}

void PacketBuffer::clear()
{
	std::lock_guard<std::mutex> lock(mutex_);
	packets_.clear();
	bytes_ = 0;
	newest_timestamp_ns_ = 0;
}

std::vector<Packet> PacketBuffer::snapshot() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return packets_;
}

double PacketBuffer::buffered_seconds() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (packets_.size() < 2)
		return 0.0;
	int64_t oldest = packet_timestamp_ns(packets_.front());
	int64_t newest = oldest;
	for (const Packet &packet : packets_)
	{
		const int64_t timestamp = packet_timestamp_ns(packet);
		oldest = std::min(oldest, timestamp);
		newest = std::max(newest, timestamp);
	}
	return newest > oldest
		? static_cast<double>(newest - oldest) / 1000000000.0
		: 0.0;
}

bool PacketBuffer::has_video_keyframe() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return std::any_of(packets_.begin(), packets_.end(), [](const Packet &packet) {
		return packet.type == Packet::Type::Video && packet.keyframe;
	});
}

size_t PacketBuffer::packet_count() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return packets_.size();
}

size_t PacketBuffer::byte_count() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return bytes_;
}

void PacketBuffer::evict()
{
	while (packets_.size() > max_packets_)
	{
		bytes_ -= packets_.front().data.size();
		packets_.erase(packets_.begin());
	}

	while (bytes_ > max_bytes_)
	{
		bytes_ -= packets_.front().data.size();
		packets_.erase(packets_.begin());
	}

	const int64_t duration_ns =
		static_cast<int64_t>(duration_seconds_ * 1000000000.0);
	while (packets_.size() > 1)
	{
		const int64_t oldest = packet_timestamp_ns(packets_.front());
		if (newest_timestamp_ns_ - oldest <= duration_ns)
			break;
		bytes_ -= packets_.front().data.size();
		packets_.erase(packets_.begin());
	}

	// For video pre-buffering, retain the segment from the latest keyframe.
	auto last_keyframe = packets_.end();
	for (auto it = packets_.begin(); it != packets_.end(); ++it)
	{
		if (it->type == Packet::Type::Video && it->keyframe)
			last_keyframe = it;
	}
	if (last_keyframe != packets_.end() && last_keyframe != packets_.begin())
	{
		for (auto it = packets_.begin(); it != last_keyframe; ++it)
			bytes_ -= it->data.size();
		packets_.erase(packets_.begin(), last_keyframe);
	}
}

RecorderStateMachine::RecorderStateMachine(double grace_seconds)
	: grace_seconds_(grace_seconds > 0.0 ? grace_seconds : 0.1)
{
	state_ = State::Stopped;
	pre_buffer_.set_duration(10.0);
	grace_buffer_.set_duration(grace_seconds_);
}

State RecorderStateMachine::state() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return state_;
}

bool RecorderStateMachine::start_buffering()
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ != State::Stopped)
		return false;
	pre_buffer_.clear();
	grace_buffer_.clear();
	state_ = State::Buffering;
	return true;
}

bool RecorderStateMachine::stop_buffering()
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ != State::Buffering)
		return false;
	pre_buffer_.clear();
	state_ = State::Stopped;
	return true;
}

bool RecorderStateMachine::start_recording(int64_t now_ns)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ != State::Buffering)
		return false;
	stop_timestamp_ns_ = 0;
	grace_buffer_.clear();
	state_ = State::Recording;
	return true;
}

bool RecorderStateMachine::stop_recording(int64_t now_ns)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ != State::Recording)
		return false;
	stop_timestamp_ns_ = now_ns;
	grace_buffer_.clear();
	state_ = State::Grace;
	return true;
}

bool RecorderStateMachine::resume_recording(int64_t now_ns)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ != State::Grace)
		return false;
	if (now_ns - stop_timestamp_ns_ > static_cast<int64_t>(grace_seconds_ * 1000000000.0))
		return false;
	state_ = State::Recording;
	return true;
}

bool RecorderStateMachine::grace_expired(int64_t now_ns)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ != State::Grace)
		return false;
	return now_ns - stop_timestamp_ns_ >=
	       static_cast<int64_t>(grace_seconds_ * 1000000000.0);
}

bool RecorderStateMachine::enter_finalizing()
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ != State::Grace)
		return false;
	state_ = State::Finalizing;
	grace_buffer_.clear();
	return true;
}

bool RecorderStateMachine::complete_finalization(bool keep_buffering)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (state_ != State::Finalizing)
		return false;
	pre_buffer_.clear();
	grace_buffer_.clear();
	state_ = keep_buffering ? State::Buffering : State::Stopped;
	return true;
}

void RecorderStateMachine::set_error()
{
	std::lock_guard<std::mutex> lock(mutex_);
	state_ = State::Error;
	grace_buffer_.clear();
}

void RecorderStateMachine::shutdown()
{
	std::lock_guard<std::mutex> lock(mutex_);
	state_ = State::Stopped;
	pre_buffer_.clear();
	grace_buffer_.clear();
}

std::vector<Packet> RecorderStateMachine::take_grace_packets()
{
	std::lock_guard<std::mutex> lock(mutex_);
	auto packets = grace_buffer_.snapshot();
	grace_buffer_.clear();
	return packets;
}

} // namespace crr
