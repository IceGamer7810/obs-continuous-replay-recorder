#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace crr {

enum class State { Stopped, Buffering, Recording, Grace, Finalizing, Error };

struct Packet {
	enum class Type { Video, Audio };
	Type type = Type::Video;
	std::vector<uint8_t> data;
	int64_t pts = 0;
	int64_t dts = 0;
	int32_t timebase_num = 1;
	int32_t timebase_den = 1;
	bool keyframe = false;
	int64_t sequence = 0;
};

class PacketBuffer {
public:
	explicit PacketBuffer(size_t max_packets = 4096, size_t max_bytes = 256 * 1024 * 1024);

	void set_duration(double seconds);
	void add(Packet packet);
	void clear();
	std::vector<Packet> snapshot() const;
	double buffered_seconds() const;
	bool has_video_keyframe() const;
	size_t packet_count() const;
	size_t byte_count() const;

private:
	void evict();
	mutable std::mutex mutex_;
	std::vector<Packet> packets_;
	size_t max_packets_;
	size_t max_bytes_;
	size_t bytes_ = 0;
	double duration_seconds_ = 10.0;
	int64_t newest_timestamp_ns_ = 0;
};

class RecorderStateMachine {
public:
	explicit RecorderStateMachine(double grace_seconds = 3.0);

	State state() const;
	bool start_buffering();
	bool stop_buffering();
	bool start_recording(int64_t now_ns);
	bool stop_recording(int64_t now_ns);
	bool resume_recording(int64_t now_ns);
	bool grace_expired(int64_t now_ns);
	bool enter_finalizing();
	bool complete_finalization(bool keep_buffering);
	void set_error();
	void shutdown();
	std::vector<Packet> take_grace_packets();

	PacketBuffer &buffer() { return pre_buffer_; }
	const PacketBuffer &buffer() const { return pre_buffer_; }
	PacketBuffer &grace_buffer() { return grace_buffer_; }
	double grace_seconds() const { return grace_seconds_; }

private:
	mutable std::mutex mutex_;
	State state_ = State::Stopped;
	double grace_seconds_;
	int64_t stop_timestamp_ns_ = 0;
	PacketBuffer pre_buffer_;
	PacketBuffer grace_buffer_;
};

} // namespace crr
