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
	if (!settings_.recording_config_error.empty())
	{
		set_status(settings_.recording_config_error);
		blog(LOG_ERROR, "[CRR] %s", settings_.recording_config_error.c_str());
		has_error_.store(true);
		return false;
	}

	obs_data_t *video_settings =
		obs_data_create_from_json(settings_.video_encoder_settings.c_str());
	if (!video_settings)
	{
		set_status("Could not read OBS video encoder settings");
		has_error_.store(true);
		blog(LOG_ERROR, "[CRR] Could not parse OBS video encoder settings");
		return false;
	}

	video_encoder_ = obs_video_encoder_create(
		settings_.video_encoder_id.c_str(), "CRR video encoder",
		video_settings, nullptr);
	obs_data_release(video_settings);
	if (!video_encoder_)
	{
		set_status("Encoder initialization failed");
		has_error_.store(true);
		blog(LOG_ERROR, "[CRR] Could not create OBS recording video encoder '%s'",
		     settings_.video_encoder_id.c_str());
		return false;
	}

	obs_encoder_set_video(video_encoder_, obs_get_video());
	if (settings_.video_scale_width && settings_.video_scale_height)
	{
		obs_encoder_set_scaled_size(video_encoder_,
					    settings_.video_scale_width,
					    settings_.video_scale_height);
		if (settings_.video_scale_type >= OBS_SCALE_DISABLE &&
		    settings_.video_scale_type <= OBS_SCALE_AREA)
			obs_encoder_set_gpu_scale_type(
				video_encoder_,
				static_cast<obs_scale_type>(settings_.video_scale_type));
	}

	obs_data_t *audio_settings =
		obs_data_create_from_json(settings_.audio_encoder_settings.c_str());
	if (!audio_settings)
	{
		set_status("Could not read OBS audio encoder settings");
		has_error_.store(true);
		blog(LOG_ERROR, "[CRR] Could not parse OBS audio encoder settings");
		obs_encoder_release(video_encoder_);
		video_encoder_ = nullptr;
		return false;
	}
	audio_encoder_ = obs_audio_encoder_create(
		settings_.audio_encoder_id.c_str(), "CRR audio encoder",
		audio_settings, settings_.audio_mixer_index, nullptr);
	obs_data_release(audio_settings);
	if (!audio_encoder_)
	{
		set_status("Encoder initialization failed");
		has_error_.store(true);
		blog(LOG_ERROR, "[CRR] Could not create OBS recording audio encoder '%s'",
		     settings_.audio_encoder_id.c_str());
		obs_encoder_release(video_encoder_);
		video_encoder_ = nullptr;
		return false;
	}
	obs_encoder_set_audio(audio_encoder_, obs_get_audio());

	obs_output_set_video_encoder(output_, video_encoder_);
	obs_output_set_audio_encoder(
		output_, audio_encoder_, settings_.audio_mixer_index);
	obs_output_set_mixers(
		output_, static_cast<uint32_t>(1U << settings_.audio_mixer_index));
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
	save_pending_.store(false);
	recording_paused_.store(false);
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
		save_pending_.store(false);
		recording_paused_.store(false);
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
	{
		std::lock_guard<std::mutex> lock(packet_processing_mutex_);
		const State state = state_machine_.state();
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
	if (state_machine_.buffer().has_video_keyframe() &&
	    save_pending_.exchange(false))
		begin_recording();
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
	if (!buffer_enabled_.load() ||
	    state_machine_.state() != State::Buffering)
		return false;
	{
		std::lock_guard<std::mutex> lock(packet_processing_mutex_);
		if (save_pending_.exchange(false))
		{
			set_status("BUFFERING");
			return true;
		}
		if (!state_machine_.buffer().has_video_keyframe())
		{
			save_pending_.store(true);
			set_status("Waiting for video keyframe");
			blog(LOG_INFO,
			     "[CRR] Save requested; it will begin when the next video keyframe is buffered");
			return true;
		}
	}
	return begin_recording();
}

bool CapturePipeline::begin_recording()
{
	std::lock_guard<std::mutex> lock(recording_start_mutex_);
	std::lock_guard<std::mutex> packet_lock(packet_processing_mutex_);
	if (!buffer_enabled_.load() ||
	    state_machine_.state() != State::Buffering)
		return false;
	const std::string path = SettingsManager::make_filename(settings_);
	if (path.empty())
	{
		set_status(settings_.recording_config_error.empty()
				   ? "OBS recording output configuration is invalid"
				   : settings_.recording_config_error);
		blog(LOG_ERROR, "[CRR] %s", status().c_str());
		has_error_.store(true);
		return false;
	}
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
	uint32_t width = video_encoder_ ? obs_encoder_get_width(video_encoder_)
					: (video ? video_output_get_width(video) : 1920);
	uint32_t height = video_encoder_ ? obs_encoder_get_height(video_encoder_)
					 : (video ? video_output_get_height(video) : 1080);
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
				       static_cast<int>(sample_rate),
				       settings_.video_codec,
				       settings_.audio_codec))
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
	std::lock_guard<std::mutex> packet_lock(packet_processing_mutex_);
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
	std::lock_guard<std::mutex> packet_lock(packet_processing_mutex_);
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
	std::lock_guard<std::mutex> packet_lock(packet_processing_mutex_);
	buffer_enabled_.store(enabled);
	if (!enabled)
	{
		save_pending_.store(false);
		state_machine_.buffer().clear();
	}
	return true;
}

bool CapturePipeline::set_recording_paused(bool paused)
{
	if (!running_.load() || !output_ || recording_paused_.load() == paused)
		return true;
	if (!obs_output_pause(output_, paused))
	{
		blog(LOG_ERROR, "[CRR] OBS could not %s CRR capture with recording pause",
		     paused ? "pause" : "resume");
		return false;
	}
	recording_paused_.store(paused);
	return true;
}

bool CapturePipeline::save_pending() const
{
	return save_pending_.load();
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
