#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" {
#include <obs-module.h>
}

namespace crr {

struct Settings {
	double pre_buffer_seconds = 10.0;
	double grace_seconds = 3.0;
	std::string output_directory;
	std::string filename_format = "CRR_%yyyy-%MM-%dd_%HH-%mm-%ss";
	std::string container_format = "mkv";
	std::string video_encoder_id;
	std::string video_encoder_settings = "{}";
	std::string video_codec;
	std::string audio_encoder_id;
	std::string audio_encoder_settings = "{}";
	std::string audio_codec;
	std::string encoder_config_error;
	std::string recording_output_error;
	std::string file_extension = "mkv";
	uint32_t video_scale_width = 0;
	uint32_t video_scale_height = 0;
	int video_scale_type = 0;
	size_t audio_mixer_index = 0;
	bool filename_no_space = false;
	bool controls_in_obs_dock = false;
	bool hide_obs_replay_buffer_controls = false;
};

class SettingsManager {
public:
	static Settings load_profile();
	static bool save_profile(Settings settings);
	static void validate(Settings &settings);
	static std::string make_filename(const Settings &settings);
};

} // namespace crr
