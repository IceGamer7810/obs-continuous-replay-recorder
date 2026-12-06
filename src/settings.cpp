#include "settings.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <sstream>

#include <obs-frontend-api.h>
#include <util/config-file.h>

namespace crr {

Settings SettingsManager::load(obs_data_t *settings)
{
	Settings result;
	if (!settings)
		return result;
	result.pre_buffer_seconds = obs_data_get_double(settings, "pre_buffer_seconds");
	result.grace_seconds = obs_data_get_double(settings, "grace_seconds");
	const char *directory = obs_data_get_string(settings, "output_directory");
	const char *filename = obs_data_get_string(settings, "filename_format");
	const char *container = obs_data_get_string(settings, "container_format");
	if (directory)
		result.output_directory = directory;
	if (filename)
		result.filename_format = filename;
	if (container)
		result.container_format = container;
	result.video_bitrate = static_cast<int>(
		obs_data_get_int(settings, "video_bitrate"));
	result.audio_bitrate = static_cast<int>(
		obs_data_get_int(settings, "audio_bitrate"));
	result.keyframe_interval = static_cast<int>(
		obs_data_get_int(settings, "keyframe_interval"));
	validate(result);
	return result;
}

Settings SettingsManager::load_profile()
{
	Settings result;
	config_t *profile = obs_frontend_get_profile_config();
	if (!profile)
	{
		validate(result);
		return result;
	}

	config_set_default_double(profile, "CRR", "PreBufferSeconds", 10.0);
	config_set_default_double(profile, "CRR", "GraceSeconds", 3.0);
	config_set_default_string(profile, "CRR", "OutputDirectory", ".");
	config_set_default_string(profile, "CRR", "FilenameFormat",
				  "CRR_%yyyy-%MM-%dd_%HH-%mm-%ss");
	config_set_default_string(profile, "CRR", "ContainerFormat", "mkv");
	config_set_default_int(profile, "CRR", "VideoBitrate", 6000);
	config_set_default_int(profile, "CRR", "AudioBitrate", 160);
	config_set_default_int(profile, "CRR", "KeyframeInterval", 2);
	config_set_default_bool(profile, "CRR", "ControlsInObsDock", false);
	config_set_default_bool(profile, "CRR", "HideObsReplayBufferControls", false);

	result.pre_buffer_seconds = config_get_double(profile, "CRR", "PreBufferSeconds");
	result.grace_seconds = config_get_double(profile, "CRR", "GraceSeconds");
	if (const char *value = config_get_string(profile, "CRR", "OutputDirectory"))
		result.output_directory = value;
	if (const char *value = config_get_string(profile, "CRR", "FilenameFormat"))
		result.filename_format = value;
	if (const char *value = config_get_string(profile, "CRR", "ContainerFormat"))
		result.container_format = value;
	result.video_bitrate = static_cast<int>(config_get_int(profile, "CRR", "VideoBitrate"));
	result.audio_bitrate = static_cast<int>(config_get_int(profile, "CRR", "AudioBitrate"));
	result.keyframe_interval = static_cast<int>(
		config_get_int(profile, "CRR", "KeyframeInterval"));
	result.controls_in_obs_dock =
		config_get_bool(profile, "CRR", "ControlsInObsDock");
	result.hide_obs_replay_buffer_controls =
		config_get_bool(profile, "CRR", "HideObsReplayBufferControls");
	validate(result);
	return result;
}

bool SettingsManager::save_profile(Settings settings)
{
	validate(settings);
	config_t *profile = obs_frontend_get_profile_config();
	if (!profile)
		return false;

	config_set_double(profile, "CRR", "PreBufferSeconds", settings.pre_buffer_seconds);
	config_set_double(profile, "CRR", "GraceSeconds", settings.grace_seconds);
	config_set_string(profile, "CRR", "OutputDirectory", settings.output_directory.c_str());
	config_set_string(profile, "CRR", "FilenameFormat", settings.filename_format.c_str());
	config_set_string(profile, "CRR", "ContainerFormat", settings.container_format.c_str());
	config_set_int(profile, "CRR", "VideoBitrate", settings.video_bitrate);
	config_set_int(profile, "CRR", "AudioBitrate", settings.audio_bitrate);
	config_set_int(profile, "CRR", "KeyframeInterval", settings.keyframe_interval);
	config_set_bool(profile, "CRR", "ControlsInObsDock", settings.controls_in_obs_dock);
	config_set_bool(profile, "CRR", "HideObsReplayBufferControls",
			 settings.hide_obs_replay_buffer_controls);
	return config_save(profile) == CONFIG_SUCCESS;
}

void SettingsManager::validate(Settings &settings)
{
	settings.pre_buffer_seconds = std::clamp(settings.pre_buffer_seconds, 1.0, 300.0);
	settings.grace_seconds = std::clamp(settings.grace_seconds, 0.1, 60.0);
	settings.video_bitrate = std::clamp(settings.video_bitrate, 500, 100000);
	settings.audio_bitrate = std::clamp(settings.audio_bitrate, 32, 512);
	settings.keyframe_interval = std::clamp(settings.keyframe_interval, 1, 10);
	if (settings.output_directory.empty())
	{
		const char *home = getenv("HOME");
		settings.output_directory = home ? home : ".";
	}
	if (settings.filename_format.empty())
		settings.filename_format = "CRR_%yyyy-%MM-%dd_%HH-%mm-%ss";
	if (settings.filename_format.find_first_of("/\\") != std::string::npos)
		settings.filename_format = "CRR_%yyyy-%MM-%dd_%HH-%mm-%ss";
	if (settings.container_format != "mkv" && settings.container_format != "mp4")
		settings.container_format = "mkv";
}

std::string SettingsManager::make_filename(const Settings &settings)
{
	auto now = std::chrono::system_clock::now();
	std::time_t time = std::chrono::system_clock::to_time_t(now);
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &time);
#else
	localtime_r(&time, &tm);
#endif

	std::ostringstream year, month, day, hour, minute, second, millis;
	year << std::setw(4) << std::setfill('0') << tm.tm_year + 1900;
	month << std::setw(2) << std::setfill('0') << tm.tm_mon + 1;
	day << std::setw(2) << std::setfill('0') << tm.tm_mday;
	hour << std::setw(2) << std::setfill('0') << tm.tm_hour;
	minute << std::setw(2) << std::setfill('0') << tm.tm_min;
	second << std::setw(2) << std::setfill('0') << tm.tm_sec;

	std::string name = settings.filename_format;
	auto replace = [&name](const std::string &from, const std::string &to) {
		size_t pos = 0;
		while ((pos = name.find(from, pos)) != std::string::npos)
		{
			name.replace(pos, from.size(), to);
			pos += to.size();
		}
	};
	replace("%yyyy", year.str());
	replace("%MM", month.str());
	replace("%dd", day.str());
	replace("%HH", hour.str());
	replace("%mm", minute.str());
	replace("%ss", second.str());
	std::filesystem::path filename(name);
	filename.replace_extension("." + settings.container_format);

	std::filesystem::path directory(settings.output_directory);
	std::filesystem::create_directories(directory);
	return (directory / filename).string();
}

} // namespace crr
