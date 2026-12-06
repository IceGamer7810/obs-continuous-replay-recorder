#include "capture-pipeline.hpp"

#include <obs-module.h>
#include <obs-frontend-api.h>

#include <mutex>

using crr::CapturePipeline;

struct CrrOutput {
	obs_output_t *output = nullptr;
	CapturePipeline *pipeline = nullptr;
	obs_hotkey_id hotkey = OBS_INVALID_HOTKEY_ID;
};

static CrrOutput *g_output = nullptr;

static const char *crr_output_name(void *)
{
	return "Continuous Replay Recorder";
}

static void *crr_output_create(obs_data_t *settings, obs_output_t *output)
{
	crr::Settings crr_settings = crr::SettingsManager::load(settings);
	auto *data = new CrrOutput;
	data->output = output;
	data->pipeline = new CapturePipeline(crr_settings);
	data->pipeline->set_output(output);
	if (g_output)
		delete g_output;
	g_output = data;
	return data;
}

static void crr_output_destroy(void *data)
{
	auto *context = static_cast<CrrOutput *>(data);
	if (!context)
		return;
	if (g_output == context)
		g_output = nullptr;
	if (context->pipeline)
	{
		context->pipeline->stop();
		delete context->pipeline;
	}
	delete context;
}

static bool crr_output_start(void *data)
{
	auto *context = static_cast<CrrOutput *>(data);
	if (!context || !context->pipeline)
		return false;
	return context->pipeline->start();
}

static void crr_output_stop(void *data, uint64_t)
{
	auto *context = static_cast<CrrOutput *>(data);
	if (context && context->pipeline)
		context->pipeline->stop();
}

static void crr_output_encoded_packet(void *data, encoder_packet *packet)
{
	auto *context = static_cast<CrrOutput *>(data);
	if (context && context->pipeline)
		context->pipeline->enqueue_packet(*packet);
}

static void crr_output_get_defaults(obs_data_t *settings)
{
	obs_data_set_default_double(settings, "pre_buffer_seconds", 10.0);
	obs_data_set_default_double(settings, "grace_seconds", 3.0);
	obs_data_set_default_string(settings, "output_directory", ".");
	obs_data_set_default_string(
		settings, "filename_format", "CRR_%yyyy-%MM-%dd_%HH-%mm-%ss");
	obs_data_set_default_int(settings, "video_bitrate", 6000);
	obs_data_set_default_int(settings, "audio_bitrate", 160);
	obs_data_set_default_int(settings, "keyframe_interval", 2);
}

static obs_properties_t *crr_output_get_properties(void *)
{
	obs_properties_t *properties = obs_properties_create();
	obs_properties_add_float(
		properties, "pre_buffer_seconds",
		"Pre-buffer duration (seconds)", 1.0, 300.0, 0.5);
	obs_properties_add_float(
		properties, "grace_seconds",
		"Resume grace period (seconds)", 0.1, 60.0, 0.1);
	obs_properties_add_path(
		properties, "output_directory",
		"Recording output directory", OBS_PATH_DIRECTORY, nullptr, nullptr);
	obs_properties_add_text(
		properties, "filename_format",
		"Filename format", OBS_TEXT_DEFAULT);
	obs_properties_add_int(
		properties, "video_bitrate",
		"Video bitrate (kbps)", 500, 100000, 500);
	obs_properties_add_int(
		properties, "audio_bitrate",
		"AAC bitrate (kbps)", 32, 512, 16);
	obs_properties_add_int(
		properties, "keyframe_interval",
		"Keyframe interval (seconds)", 1, 10, 1);
	return properties;
}

static void crr_output_update(void *data, obs_data_t *settings)
{
	auto *context = static_cast<CrrOutput *>(data);
	if (!context || !context->pipeline)
		return;
	crr::Settings crr_settings = crr::SettingsManager::load(settings);
	if (context->pipeline->state() != crr::State::Buffering)
		blog(LOG_WARNING,
		     "[CRR] Settings changed while active; restart CRR for encoder changes");
	if (context->pipeline->state() == crr::State::Buffering)
	{
		context->pipeline->stop();
		delete context->pipeline;
		context->pipeline = new CapturePipeline(crr_settings);
		context->pipeline->set_output(context->output);
		if (!context->pipeline->start())
			blog(LOG_ERROR, "[CRR] Failed to restart pipeline after settings update");
	}
}

static void crr_hotkey(void *, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	if (!pressed || !g_output || !g_output->pipeline)
		return;

	crr::CapturePipeline *pipeline = g_output->pipeline;
	switch (pipeline->state())
	{
	case crr::State::Buffering:
		pipeline->start_recording();
		break;
	case crr::State::Recording:
		pipeline->stop_recording();
		break;
	case crr::State::Grace:
		pipeline->resume_recording();
		break;
	case crr::State::Finalizing:
	case crr::State::Error:
		blog(LOG_WARNING, "[CRR] Hotkey ignored while state is %s",
		     pipeline->status().c_str());
		break;
	}
}

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-continuous-replay-recorder", "en-US")

bool obs_module_load(void)
{
	obs_output_info info = {};
	info.id = "crr_output";
	info.flags = OBS_OUTPUT_ENCODED;
	info.get_name = crr_output_name;
	info.create = crr_output_create;
	info.destroy = crr_output_destroy;
	info.start = crr_output_start;
	info.stop = crr_output_stop;
	info.encoded_packet = crr_output_encoded_packet;
	info.get_defaults = crr_output_get_defaults;
	info.get_properties = crr_output_get_properties;
	info.update = crr_output_update;
	info.encoded_video_codecs = "h264";
	info.encoded_audio_codecs = "aac";
	obs_register_output(&info);

	obs_hotkey_id hotkey = obs_hotkey_register_frontend(
		"crr.toggle_recording",
		"CRR: Start/Stop/Resume recording",
		crr_hotkey,
		nullptr);

	obs_data_t *settings = obs_data_create();
	crr_output_get_defaults(settings);
	g_output = nullptr;
	obs_output_t *output = obs_output_create(
		"crr_output", "CRR internal output", settings, nullptr);
	obs_data_release(settings);
	if (!output)
	{
		blog(LOG_ERROR, "[CRR] Failed to create internal output");
		return false;
	}
	if (!obs_output_start(output))
	{
		blog(LOG_ERROR, "[CRR] Failed to start continuous encoding pipeline");
		obs_output_release(output);
		return false;
	}

	if (g_output)
		g_output->hotkey = hotkey;
	blog(LOG_INFO,
	     "[CRR] Continuous Replay Recorder loaded (hotkey 0x%llx)",
	     static_cast<unsigned long long>(hotkey));
	return true;
}

void obs_module_unload(void)
{
	if (g_output)
	{
		if (g_output->hotkey != OBS_INVALID_HOTKEY_ID)
			obs_hotkey_unregister(g_output->hotkey);
		obs_output_release(g_output->output);
	}
}
