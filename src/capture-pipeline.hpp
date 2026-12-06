#pragma once

#include "muxer.hpp"
#include "recorder-state.hpp"
#include "settings.hpp"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <queue>
#include <thread>

extern "C" {
#include <obs-module.h>
}

namespace crr {

class CapturePipeline {
public:
	explicit CapturePipeline(Settings settings);
	~CapturePipeline();

	bool start();
	void stop();
	void enqueue_packet(const encoder_packet &packet);
	bool start_recording();
	bool stop_recording();
	bool resume_recording();
	State state() const;
	std::string status() const;
	bool buffer_enabled() const;
	bool can_start_recording() const;
	double buffered_seconds() const;
	double pre_buffer_seconds() const;
	bool needs_output_stop() const;
	bool set_buffer_enabled(bool enabled);
	bool set_recording_paused(bool paused);
	bool save_pending() const;
	size_t buffered_packets() const;

	void set_output(obs_output_t *output) { output_ = output; }
	bool create_encoders();

private:
	void packet_worker();
	void process_packet(const Packet &packet);
	bool begin_recording();
	void timer_loop();
	void log_status(const char *message) const;
	void set_status(std::string status);

	Settings settings_;
	obs_output_t *output_ = nullptr;
	obs_encoder_t *video_encoder_ = nullptr;
	obs_encoder_t *audio_encoder_ = nullptr;
	RecorderStateMachine state_machine_;
	Muxer muxer_;

	std::mutex queue_mutex_;
	std::mutex packet_processing_mutex_;
	std::queue<Packet> queue_;
	std::condition_variable queue_cv_;
	std::atomic<bool> running_{false};
	std::atomic<bool> stop_requested_{false};
	std::atomic<bool> buffer_enabled_{false};
	std::atomic<bool> save_pending_{false};
	std::atomic<bool> recording_paused_{false};
	std::thread worker_;
	std::thread timer_;
	std::mutex recording_start_mutex_;
	std::atomic<bool> has_error_{false};
	std::string status_;
	mutable std::mutex status_mutex_;
};

} // namespace crr
