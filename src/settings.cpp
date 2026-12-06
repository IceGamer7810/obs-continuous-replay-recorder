#include "settings.hpp"

#include <obs-frontend-api.h>
#include <obs-data.h>
#include <util/bmem.h>
#include <util/config-file.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <sstream>

namespace crr {
namespace {

const char *get_string(config_t *config, const char *section,
		       const char *key, const char *fallback = "")
{
	const char *value = config_get_string(config, section, key);
	return value && *value ? value : fallback;
}

std::string json_for_encoder(const std::filesystem::path &directory,
			     const std::string &filename)
{
	const std::filesystem::path path = directory / filename;
	obs_data_t *data = obs_data_create_from_json_file_safe(
		path.string().c_str(), "bak");
	if (!data)
		return "{}";
	const char *json = obs_data_get_json(data);
	const std::string result = json ? json : "{}";
	obs_data_release(data);
	return result;
}

bool valid_encoder(const std::string &id, obs_encoder_type type)
{
	return !id.empty() && obs_get_encoder_type(id.c_str()) == type;
}

std::string audio_encoder_for_codec(const char *codec)
{
	if (!codec || !*codec)
		return {};
	if (valid_encoder(codec, OBS_ENCODER_AUDIO))
		return codec;
	for (size_t index = 0;; ++index)
	{
		const char *id = nullptr;
		if (!obs_enum_encoder_types(index, &id))
			break;
		if (obs_get_encoder_type(id) != OBS_ENCODER_AUDIO)
			continue;
		const char *candidate = obs_get_encoder_codec(id);
		if (candidate && std::string(candidate) == codec)
			return id;
	}
	return {};
}

void set_error(Settings &settings, const std::string &message)
{
	if (settings.encoder_config_error.empty())
		settings.encoder_config_error = message;
}

size_t first_audio_track(uint64_t tracks)
{
	for (size_t index = 0; index < 6; ++index)
		if ((tracks & (uint64_t{1} << index)) != 0)
			return index;
	return 0;
}

void set_audio_settings(Settings &settings, config_t *profile,
			const char *section, bool simple, bool use_stream,
			const char *configured_encoder, uint64_t track_mask)
{
	const char *encoder = configured_encoder;
	if (!encoder || !*encoder || std::string(encoder) == "none")
		encoder = "aac";

	settings.audio_encoder_id = audio_encoder_for_codec(encoder);
	if (settings.audio_encoder_id.empty())
	{
		set_error(settings, std::string("OBS has no audio encoder for codec '") +
					    encoder + "'");
		return;
	}
	const char *codec = obs_get_encoder_codec(settings.audio_encoder_id.c_str());
	settings.audio_codec = codec ? codec : "";
	settings.audio_mixer_index = simple ? (use_stream ? 0 : first_audio_track(track_mask))
					    : first_audio_track(track_mask);

	uint64_t bitrate = 160;
	if (simple)
		bitrate = config_get_uint(profile, section, "ABitrate");
	else
	{
		const std::string bitrate_key =
			"Track" + std::to_string(settings.audio_mixer_index + 1) +
			"Bitrate";
		bitrate = config_get_uint(profile, section, bitrate_key.c_str());
	}
	if (bitrate == 0)
		bitrate = 160;

	obs_data_t *encoder_settings =
		obs_encoder_defaults(settings.audio_encoder_id.c_str());
	if (!encoder_settings)
		encoder_settings = obs_data_create();
	obs_data_set_int(encoder_settings, "bitrate",
			 static_cast<int64_t>(bitrate));
	const char *json = obs_data_get_json(encoder_settings);
	settings.audio_encoder_settings = json ? json : "{}";
	obs_data_release(encoder_settings);
}

void set_video_settings(Settings &settings, config_t *profile,
			const std::filesystem::path &directory,
			const std::string &encoder_id, bool simple,
			bool use_stream)
{
	settings.video_encoder_id = encoder_id;
	if (!valid_encoder(encoder_id, OBS_ENCODER_VIDEO))
	{
		set_error(settings, "The selected OBS recording video encoder is unavailable.");
		return;
	}
	const char *codec = obs_get_encoder_codec(encoder_id.c_str());
	settings.video_codec = codec ? codec : "";

	if (!simple)
	{
		const char *json_file = use_stream ? "streamEncoder.json"
						   : "recordEncoder.json";
		settings.video_encoder_settings =
			json_for_encoder(directory, json_file);
		return;
	}

	obs_data_t *encoder_settings = obs_encoder_defaults(encoder_id.c_str());
	if (!encoder_settings)
		encoder_settings = obs_data_create();
	const char *quality = get_string(profile, "SimpleOutput", "RecQuality", "HQ");
	obs_properties_t *properties = obs_get_encoder_properties(encoder_id.c_str());
	obs_property_t *rate_control =
		properties ? obs_properties_get(properties, "rate_control") : nullptr;
	std::string selected_rate_control;
	if (rate_control && obs_property_get_type(rate_control) == OBS_PROPERTY_LIST)
	{
		const size_t item_count = obs_property_list_item_count(rate_control);
		const char *preferred_modes[] = {
			use_stream ? "CBR" : (encoder_id == "obs_x264" ? "CRF" : "CQP"),
			"ICQ",
		};
		for (const char *preferred : preferred_modes)
		{
			for (size_t index = 0; index < item_count; ++index)
			{
				const char *mode =
					obs_property_list_item_string(rate_control, index);
				if (mode && std::string(mode) == preferred)
				{
					selected_rate_control = mode;
					break;
				}
			}
			if (!selected_rate_control.empty())
				break;
		}
	}
	if (selected_rate_control.empty())
		set_error(settings,
			  "The selected OBS recording encoder does not expose the quality mode required by its profile.");
	else
		obs_data_set_string(encoder_settings, "rate_control",
				    selected_rate_control.c_str());

	if (use_stream)
		obs_data_set_int(encoder_settings, "bitrate",
				 static_cast<int64_t>(config_get_uint(
					 profile, "SimpleOutput", "VBitrate")));
	else
	{
		const int quality_value =
			std::string(quality) == "Indistinguishable" ? 16 : 23;
		const char *quality_keys[] = {
			encoder_id == "obs_x264" ? "crf" : "cqp",
			"cq",
			"icq_quality",
			"qp_i",
		};
		bool quality_set = false;
		for (const char *key : quality_keys)
		{
			if (properties && obs_properties_get(properties, key))
			{
				obs_data_set_int(encoder_settings, key, quality_value);
				quality_set = true;
				break;
			}
		}
		if (!quality_set)
			set_error(settings,
				  "The selected OBS recording encoder has no supported constant-quality setting.");
	}
	const uint64_t keyframe_interval =
		config_get_uint(profile, "Video", "KeyframeIntervalSec");
	if (keyframe_interval > 0)
		obs_data_set_int(encoder_settings, "keyint_sec",
				 static_cast<int64_t>(keyframe_interval));
	const char *json = obs_data_get_json(encoder_settings);
	settings.video_encoder_settings = json ? json : "{}";
	if (properties)
		obs_properties_destroy(properties);
	obs_data_release(encoder_settings);
}

void apply_stream_service_settings(Settings &settings)
{
	obs_service_t *service = obs_frontend_get_streaming_service();
	if (!service)
		return;

	obs_data_t *video =
		obs_data_create_from_json(settings.video_encoder_settings.c_str());
	obs_data_t *audio =
		obs_data_create_from_json(settings.audio_encoder_settings.c_str());
	if (!video || !audio)
	{
		if (video)
			obs_data_release(video);
		if (audio)
			obs_data_release(audio);
		set_error(settings, "Could not load OBS's stream encoder settings.");
		return;
	}
	obs_service_apply_encoder_settings(service, video, audio);
	const char *video_json = obs_data_get_json(video);
	const char *audio_json = obs_data_get_json(audio);
	settings.video_encoder_settings = video_json ? video_json : "{}";
	settings.audio_encoder_settings = audio_json ? audio_json : "{}";
	obs_data_release(video);
	obs_data_release(audio);
}

} // namespace

Settings SettingsManager::load_profile()
{
	Settings settings;
	config_t *profile = obs_frontend_get_profile_config();
	if (profile)
	{
		const double pre_buffer =
			config_get_double(profile, "CRR", "PreBufferSeconds");
		const double grace =
			config_get_double(profile, "CRR", "GraceSeconds");
		if (pre_buffer > 0.0)
			settings.pre_buffer_seconds = pre_buffer;
		if (grace > 0.0)
			settings.grace_seconds = grace;
		settings.controls_in_obs_dock =
			config_get_bool(profile, "CRR", "ControlsInObsDock");
		settings.hide_obs_replay_buffer_controls =
			config_get_bool(profile, "CRR", "HideObsReplayBufferControls");
		validate(settings);
	}
	if (!profile)
	{
		settings.encoder_config_error =
			"OBS's active recording profile is unavailable.";
		return settings;
	}

	const std::string mode = get_string(profile, "Output", "Mode", "Simple");
	const bool advanced = mode == "Advanced";
	const char *section = advanced ? "AdvOut" : "SimpleOutput";
	const char *filename_format =
		get_string(profile, "Output", "FilenameFormatting");
	settings.filename_format = filename_format && *filename_format
					  ? filename_format
					  : "CRR_%yyyy-%MM-%dd_%HH-%mm-%ss";
	settings.filename_no_space =
		config_get_bool(profile, "Output", "NoSpace");

	const char *container = config_get_string(profile, section, "RecFormat2");
	if (!container || !*container)
		container = "mkv";
	settings.container_format = container;
	settings.file_extension = container;
	if (settings.file_extension.size() > 0 &&
	    settings.file_extension.front() == '.')
		settings.file_extension.erase(0, 1);
	if (settings.file_extension == "hybrid_mp4" ||
	    settings.file_extension == "fragmented_mp4")
		settings.file_extension = "mp4";

	const char *output_directory = nullptr;
	if (!advanced)
		output_directory = config_get_string(profile, "SimpleOutput", "FilePath");
	else if (std::string(get_string(profile, "AdvOut", "RecType", "Standard")) ==
		 "FFmpeg")
	{
		if (!config_get_bool(profile, "AdvOut", "FFOutputToFile"))
			set_error(settings,
				  "CRR cannot use OBS's Advanced FFmpeg output when it is configured for a custom output.");
		output_directory = config_get_string(profile, "AdvOut", "FFFilePath");
		const char *extension =
			config_get_string(profile, "AdvOut", "FFExtension");
		if (extension && *extension)
		{
			settings.file_extension = extension;
			settings.container_format = extension;
			if (settings.file_extension.front() == '.')
				settings.file_extension.erase(0, 1);
		}
		set_error(settings,
			  "CRR does not support OBS's Advanced FFmpeg recording mode; select Standard output.");
	}
	else
		output_directory = config_get_string(profile, "AdvOut", "RecFilePath");

	if (output_directory && *output_directory)
		settings.output_directory = output_directory;
	else
		settings.recording_output_error =
			"OBS's recording output directory is not configured.";

	char *profile_path = obs_frontend_get_current_profile_path();
	const std::filesystem::path profile_directory(
		profile_path ? profile_path : "");
	bfree(profile_path);

	if (!advanced)
	{
		const char *quality = get_string(profile, "SimpleOutput", "RecQuality", "HQ");
		if (std::string(quality) == "Lossless")
		{
			set_error(settings,
				  "OBS's Simple Lossless recording mode is not supported by CRR; choose a standard quality setting.");
			return settings;
		}

		const bool use_stream = std::string(quality) == "Stream";
		const char *video_encoder = get_string(
			profile, "SimpleOutput",
			use_stream ? "StreamEncoder" : "RecEncoder", "obs_x264");
		set_video_settings(settings, profile, profile_directory,
				   video_encoder, true, use_stream);

		const char *audio_encoder = get_string(
			profile, "SimpleOutput",
			use_stream ? "StreamAudioEncoder" : "RecAudioEncoder", "aac");
		set_audio_settings(settings, profile, "SimpleOutput", true,
				   use_stream, audio_encoder,
				   config_get_uint(profile, "SimpleOutput", "RecTracks"));
		if (use_stream)
			apply_stream_service_settings(settings);
	}
	else
	{
		const char *video_encoder =
			get_string(profile, "AdvOut", "RecEncoder", "obs_x264");
		const bool use_stream = std::string(video_encoder) == "none";
		if (use_stream)
			video_encoder = get_string(profile, "AdvOut", "Encoder", "obs_x264");
		set_video_settings(settings, profile, profile_directory,
				   video_encoder, false, use_stream);

		const char *audio_encoder =
			get_string(profile, "AdvOut", "RecAudioEncoder", "aac");
		const bool use_stream_audio = std::string(audio_encoder) == "none";
		if (use_stream_audio)
			audio_encoder = get_string(profile, "AdvOut", "AudioEncoder",
						   "ffmpeg_aac");
		set_audio_settings(settings, profile, "AdvOut", false,
				   use_stream_audio, audio_encoder,
				   config_get_uint(profile, "AdvOut", "RecTracks"));

		const char *rescale =
			config_get_bool(profile, "AdvOut", "RecRescale")
				? get_string(profile, "AdvOut", "RecRescaleRes", "")
				: "";
		if (*rescale)
		{
			unsigned width = 0;
			unsigned height = 0;
			if (sscanf(rescale, "%ux%u", &width, &height) == 2)
			{
				settings.video_scale_width = width;
				settings.video_scale_height = height;
			}
		}
		settings.video_scale_type =
			static_cast<int>(config_get_uint(profile, "AdvOut", "RecRescaleFilter"));
	}

	if (settings.video_codec.empty() || settings.audio_codec.empty())
		set_error(settings, "OBS's configured recording encoders could not be resolved.");
	return settings;
}

bool SettingsManager::save_profile(Settings settings)
{
	config_t *profile = obs_frontend_get_profile_config();
	if (!profile)
		return false;

	config_set_double(profile, "CRR", "PreBufferSeconds",
			  settings.pre_buffer_seconds);
	config_set_double(profile, "CRR", "GraceSeconds",
			  settings.grace_seconds);
	config_set_bool(profile, "CRR", "ControlsInObsDock",
			settings.controls_in_obs_dock);
	config_set_bool(profile, "CRR", "HideObsReplayBufferControls",
			settings.hide_obs_replay_buffer_controls);
	config_remove_value(profile, "CRR", "OutputDirectory");
	config_remove_value(profile, "CRR", "FilenameFormat");
	config_remove_value(profile, "CRR", "ContainerFormat");
	config_remove_value(profile, "CRR", "VideoBitrate");
	config_remove_value(profile, "CRR", "AudioBitrate");
	config_remove_value(profile, "CRR", "KeyframeInterval");
	return config_save(profile) == CONFIG_SUCCESS;
}

void SettingsManager::validate(Settings &settings)
{
	settings.pre_buffer_seconds =
		std::clamp(settings.pre_buffer_seconds, 1.0, 300.0);
	settings.grace_seconds =
		std::clamp(settings.grace_seconds, 0.1, 60.0);
}

std::string SettingsManager::make_filename(const Settings &settings)
{
	if (!settings.recording_output_error.empty() ||
	    settings.output_directory.empty() || settings.filename_format.empty())
		return {};

	const std::time_t now = std::time(nullptr);
	std::tm local_time{};
#ifdef _WIN32
	localtime_s(&local_time, &now);
#else
	localtime_r(&now, &local_time);
#endif
	std::ostringstream year;
	year << (local_time.tm_year + 1900);
	std::ostringstream month;
	month.width(2);
	month.fill('0');
	month << (local_time.tm_mon + 1);
	std::ostringstream day;
	day.width(2);
	day.fill('0');
	day << local_time.tm_mday;
	std::ostringstream hour;
	hour.width(2);
	hour.fill('0');
	hour << local_time.tm_hour;
	std::ostringstream minute;
	minute.width(2);
	minute.fill('0');
	minute << local_time.tm_min;
	std::ostringstream second;
	second.width(2);
	second.fill('0');
	second << local_time.tm_sec;

	std::string filename = settings.filename_format;
	auto replace = [&filename](const std::string &token,
				   const std::string &value) {
		size_t position = 0;
		while ((position = filename.find(token, position)) != std::string::npos)
		{
			filename.replace(position, token.length(), value);
			position += value.length();
		}
	};
	replace("%yyyy", year.str());
	replace("%CCYY", year.str());
	replace("%YYYY", year.str());
	replace("%MM", month.str());
	replace("%dd", day.str());
	replace("%DD", day.str());
	replace("%HH", hour.str());
	replace("%hh", hour.str());
	replace("%mm", minute.str());
	replace("%ss", second.str());
	replace("%YY", year.str().substr(2));
	if (settings.filename_no_space)
		filename.erase(std::remove(filename.begin(), filename.end(), ' '),
			       filename.end());
	if (!settings.file_extension.empty())
		filename += "." + settings.file_extension;

	std::filesystem::path path =
		std::filesystem::path(settings.output_directory) / filename;
	for (unsigned suffix = 2; std::filesystem::exists(path); ++suffix)
	{
		const auto parent = path.parent_path();
		const auto stem = std::filesystem::path(filename).stem().string();
		const auto extension = std::filesystem::path(filename).extension().string();
		path = parent / (stem + "_" + std::to_string(suffix) + extension);
	}
	return path.string();
}

} // namespace crr
