#include "capture-pipeline.hpp"

#include <chrono>
#include <cstring>
#include <utility>

namespace crr {

CapturePipeline::CapturePipeline(Settings settings)
	: settings_(settings),
	  state_machine_(settings.grace_seconds)
{
	state_machine_.buffer().set_duration(settings.pre_buffer_seconds);
	state_machine_.grace_buffer().set_duration(settings.grace_seconds);
}

CapturePipeline::~CapturePipeline()
{
	stop();
}

void CapturePipeline::log_status(const char *message) const
{
	blog(LOG_INFO, "[CRR] %s", message);
}

void CapturePipeline::set_status(std::string status)
{
	std::lock_guard<std::mutex> lock(status_mutex_);
	status_ = std::move(status);
}

bool CapturePipeline::create_encoders()
{
	if (!output_)
		return false;

	obs_data_t *video_settings = obs_data_create();
	obs_data_set_int(video_settings, "bitrate", settings_.video_bitrate);
	obs_data_set_string(video_settings, "rate_control", "CBR");
	obs_data_set_int(video_settings, "keyint_sec", settings_.keyframe_interval);
	obs_data_set_bool(video_settings, "bframes", true);

	video_encoder_ = obs_video_encoder_create(
		"obs_x264", "CRR video encoder", video_settings, nullptr);
	obs_data_release(video_settings);
	if (!video_encoder_)
	{
		set_status("Encoder initialization failed");
		has_error_.store(true);
		blog(LOG_ERROR, "[CRR] Could not create obs_x264 encoder");
		return false;
	}

	obs_encoder_set_video(video_encoder_, obs_get_video());

	obs_data_t *audio_settings = obs_data_create();
	obs_data_set_int(audio_settings, "bitrate", settings_.audio_bitrate);
	audio_encoder_ = obs_audio_encoder_create(
		"ffmpeg_aac", "CRR audio encoder", audio_settings, 0, nullptr);
	obs_data_release(audio_settings);
	if (!audio_encoder_)
	{
		set_status("Encoder initialization failed");
		has_error_.store(true);
		blog(LOG_ERROR, "[CRR] Could not create ffmpeg_aac encoder");
		obs_encoder_release(video_encoder_);
		video_encoder_ = nullptr;
		return false;
	}
	obs_encoder_set_audio(audio_encoder_, obs_get_audio());

	obs_output_set_video_encoder(output_, video_encoder_);
	obs_output_set_audio_encoder(output_, audio_encoder_, 0);
	obs_output_set_mixers(output_, 1);
	obs_output_set_media(output_, obs_get_video(), obs_get_audio());
	return true;
}

bool CapturePipeline::start()
{
	if (running_.load())
		return true;
	if (!output_)
		return false;
	if (!state_machine_.start_buffering())
		return false;
	if (!create_encoders())
	{
		state_machine_.stop_buffering();
		return false;
	}

	running_.store(true);
	buffer_enabled_.store(true);
	stop_requested_.store(false);
	worker_ = std::thread(&CapturePipeline::packet_worker, this);
	timer_ = std::thread(&CapturePipeline::timer_loop, this);

	if (!obs_output_begin_data_capture(output_, 0))
	{
		set_status("Could not begin encoded capture");
		has_error_.store(true);
		running_.store(false);
		stop_requested_.store(true);
		queue_cv_.notify_all();
		if (worker_.joinable())
			worker_.join();
		if (timer_.joinable())
			timer_.join();
		buffer_enabled_.store(false);
		state_machine_.stop_buffering();
		return false;
	}
	set_status("BUFFERING");
	log_status("BUFFERING");
	return true;
}

void CapturePipeline::stop()
{
	if (!running_.load() && !worker_.joinable() && !timer_.joinable())
		return;
	stop_requested_.store(true);
	running_.store(false);
	queue_cv_.notify_all();
	if (worker_.joinable())
		worker_.join();
	if (timer_.joinable())
		timer_.join();
	if (output_)
		obs_output_end_data_capture(output_);
	if (muxer_.is_open())
		muxer_.finalize();
	if (video_encoder_)
	{
		obs_encoder_release(video_encoder_);
		video_encoder_ = nullptr;
	}
	if (audio_encoder_)
	{
		obs_encoder_release(audio_encoder_);
		audio_encoder_ = nullptr;
	}
	buffer_enabled_.store(false);
	state_machine_.shutdown();
	set_status("Stopped");
}

void CapturePipeline::enqueue_packet(const encoder_packet &packet)
{
	if (!running_.load() || packet.size == 0 || !packet.data)
		return;
	Packet copy;
	copy.type = packet.type == OBS_ENCODER_VIDEO
		? Packet::Type::Video : Packet::Type::Audio;
	copy.data.assign(packet.data, packet.data + packet.size);
	copy.pts = packet.pts;
	copy.dts = packet.dts;
	copy.timebase_num = packet.timebase_num;
	copy.timebase_den = packet.timebase_den;
	copy.keyframe = packet.keyframe;

	std::lock_guard<std::mutex> lock(queue_mutex_);
	queue_.push(std::move(copy));
	queue_cv_.notify_one();
}

void CapturePipeline::process_packet(const Packet &packet)
{
	State state = state_machine_.state();
	if (state == State::Buffering)
	{
		if (buffer_enabled_.load())
			state_machine_.buffer().add(packet);
	}
	else if (state == State::Recording)
	{
		if (!muxer_.write(packet))
		{
			state_machine_.set_error();
			const std::string error = "ERROR: " + muxer_.last_error();
			set_status(error);
			blog(LOG_ERROR, "[CRR] %s", error.c_str());
			has_error_.store(true);
		}
		if (buffer_enabled_.load())
			state_machine_.buffer().add(packet);
	}
	else if (state == State::Grace)
		state_machine_.grace_buffer().add(packet);
}

void CapturePipeline::packet_worker()
{
	while (true)
	{
		std::unique_lock<std::mutex> lock(queue_mutex_);
		queue_cv_.wait(lock, [this] {
			return !queue_.empty() || stop_requested_.load();
		});
		if (stop_requested_.load() && queue_.empty())
			break;
		if (queue_.empty())
			continue;
		Packet packet = std::move(queue_.front());
		queue_.pop();
		lock.unlock();
		process_packet(packet);
	}
}

void CapturePipeline::timer_loop()
{
	while (running_.load())
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		if (state_machine_.grace_expired(
			    std::chrono::duration_cast<std::chrono::nanoseconds>(
				    std::chrono::steady_clock::now().time_since_epoch())
				    .count()))
		{
			set_status("FINALIZING");
			blog(LOG_INFO, "[CRR] Finalizing expired grace period");
			state_machine_.enter_finalizing();
			if (!muxer_.finalize())
			{
				state_machine_.set_error();
				const std::string error = "ERROR: " + muxer_.last_error();
				set_status(error);
				blog(LOG_ERROR, "[CRR] %s", error.c_str());
				has_error_.store(true);
				continue;
			}
			state_machine_.complete_finalization(buffer_enabled_.load());
			set_status(buffer_enabled_.load() ? "BUFFERING" : "Stopped");
			blog(LOG_INFO, "[CRR] Recording finalized");
		}
	}
}

bool CapturePipeline::start_recording()
{
	if (!buffer_enabled_.load() || !can_start_recording())
		return false;
	const std::string path = SettingsManager::make_filename(settings_);
	if (!muxer_.open(path, settings_.container_format))
	{
		state_machine_.set_error();
		const std::string error = "ERROR: " + muxer_.last_error();
		set_status(error);
		blog(LOG_ERROR, "[CRR] %s", error.c_str());
		has_error_.store(true);
		return false;
	}

	uint8_t *video_extra = nullptr;
	uint8_t *audio_extra = nullptr;
	size_t video_extra_size = 0;
	size_t audio_extra_size = 0;
	if (video_encoder_)
		obs_encoder_get_extra_data(video_encoder_, &video_extra, &video_extra_size);
	if (audio_encoder_)
		obs_encoder_get_extra_data(audio_encoder_, &audio_extra, &audio_extra_size);
	if (video_extra)
		muxer_.set_video_extra(video_extra, video_extra_size);
	if (audio_extra)
		muxer_.set_audio_extra(audio_extra, audio_extra_size);

	auto buffered = state_machine_.buffer().snapshot();
	video_t *video = obs_output_video(output_);
	audio_t *audio = obs_output_audio(output_);
	uint32_t width = video ? video_output_get_width(video) : 1920;
	uint32_t height = video ? video_output_get_height(video) : 1080;
	const video_output_info *video_info =
		video ? video_output_get_info(video) : nullptr;
	uint32_t fps = video_info ? video_info->fps_num : 30;
	uint32_t audio_channels = audio ? audio_output_get_channels(audio) : 2;
	uint32_t sample_rate = audio ? audio_output_get_sample_rate(audio) : 48000;
	if (!muxer_.initialize_streams(buffered,
				       static_cast<int>(width),
				       static_cast<int>(height),
				       static_cast<int>(fps),
				       static_cast<int>(audio_channels),
				       static_cast<int>(sample_rate)))
	{
		state_machine_.set_error();
		const std::string error = "ERROR: " + muxer_.last_error();
		set_status(error);
		blog(LOG_ERROR, "[CRR] %s", error.c_str());
		has_error_.store(true);
		muxer_.close();
		return false;
	}
	if (!muxer_.write_all(buffered))
	{
		state_machine_.set_error();
		const std::string error = "ERROR: " + muxer_.last_error();
		set_status(error);
		blog(LOG_ERROR, "[CRR] %s", error.c_str());
		has_error_.store(true);
		muxer_.close();
		return false;
	}
	if (!state_machine_.start_recording(
		    std::chrono::duration_cast<std::chrono::nanoseconds>(
			    std::chrono::steady_clock::now().time_since_epoch())
			    .count()))
		return false;
	set_status("RECORDING");
	blog(LOG_INFO, "[CRR] Recording started: %s", path.c_str());
	return true;
}

bool CapturePipeline::stop_recording()
{
	if (state_machine_.state() != State::Recording)
		return false;
	const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
	if (!state_machine_.stop_recording(now))
		return false;
	set_status("GRACE PERIOD");
	blog(LOG_INFO, "[CRR] Stop requested; grace period active");
	return true;
}

bool CapturePipeline::resume_recording()
{
	if (state_machine_.state() != State::Grace)
		return false;
	const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
	if (!state_machine_.resume_recording(now))
		return false;
	auto packets = state_machine_.take_grace_packets();
	if (!muxer_.write_all(packets))
	{
		state_machine_.set_error();
		const std::string error = "ERROR: " + muxer_.last_error();
		set_status(error);
		blog(LOG_ERROR, "[CRR] %s", error.c_str());
		has_error_.store(true);
		return false;
	}
	set_status("RECORDING");
	blog(LOG_INFO, "[CRR] Recording resumed in the same output file");
	return true;
}

State CapturePipeline::state() const
{
	return state_machine_.state();
}

bool CapturePipeline::buffer_enabled() const
{
	return buffer_enabled_.load();
}

bool CapturePipeline::can_start_recording() const
{
	return state_machine_.state() == State::Buffering &&
	       buffer_enabled_.load() &&
	       state_machine_.buffer().has_video_keyframe();
}

double CapturePipeline::buffered_seconds() const
{
	return state_machine_.buffer().buffered_seconds();
}

double CapturePipeline::pre_buffer_seconds() const
{
	return settings_.pre_buffer_seconds;
}

bool CapturePipeline::needs_output_stop() const
{
	return running_.load() && state_machine_.state() == State::Stopped;
}

bool CapturePipeline::set_buffer_enabled(bool enabled)
{
	if (!running_.load())
		return false;
	const State current = state_machine_.state();
	if (current == State::Stopped || current == State::Finalizing ||
	    current == State::Error)
		return false;
	buffer_enabled_.store(enabled);
	if (!enabled)
		state_machine_.buffer().clear();
	return true;
}

std::string CapturePipeline::status() const
{
	std::lock_guard<std::mutex> lock(status_mutex_);
	return status_;
}

size_t CapturePipeline::buffered_packets() const
{
	return state_machine_.buffer().packet_count();
}

} // namespace crr
