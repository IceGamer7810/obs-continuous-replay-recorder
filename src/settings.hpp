#pragma once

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
	int video_bitrate = 6000;
	int audio_bitrate = 160;
	int keyframe_interval = 2;
	bool controls_in_obs_dock = false;
	bool hide_obs_replay_buffer_controls = false;
};

class SettingsManager {
public:
	static Settings load(obs_data_t *settings);
	static Settings load_profile();
	static bool save_profile(Settings settings);
	static void validate(Settings &settings);
	static std::string make_filename(const Settings &settings);
};

} // namespace crr
