#include "capture-pipeline.hpp"

#include <obs-module.h>
#include <obs-frontend-api.h>

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDockWidget>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <filesystem>
#include <mutex>

using crr::CapturePipeline;

struct CrrOutput {
	obs_output_t *output = nullptr;
	CapturePipeline *pipeline = nullptr;
	obs_hotkey_id save_hotkey = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id buffer_hotkey = OBS_INVALID_HOTKEY_ID;
	QDockWidget *dock = nullptr;
	QPushButton *buffer_button = nullptr;
	QPushButton *save_button = nullptr;
	QLabel *status_label = nullptr;
	QTimer *refresh_timer = nullptr;
};

static CrrOutput *g_output = nullptr;

static void set_obs_settings(obs_data_t *data, const crr::Settings &settings)
{
	obs_data_set_double(data, "pre_buffer_seconds", settings.pre_buffer_seconds);
	obs_data_set_double(data, "grace_seconds", settings.grace_seconds);
	obs_data_set_string(data, "output_directory", settings.output_directory.c_str());
	obs_data_set_string(data, "filename_format", settings.filename_format.c_str());
	obs_data_set_string(data, "container_format", settings.container_format.c_str());
	obs_data_set_int(data, "video_bitrate", settings.video_bitrate);
	obs_data_set_int(data, "audio_bitrate", settings.audio_bitrate);
	obs_data_set_int(data, "keyframe_interval", settings.keyframe_interval);
}

static bool restart_pipeline(CrrOutput *context, const crr::Settings &settings)
{
	if (!context || !context->output || !context->pipeline)
		return false;
	const crr::State current = context->pipeline->state();
	if (current == crr::State::Recording || current == crr::State::Grace ||
	    current == crr::State::Finalizing || current == crr::State::Error)
		return false;

	const bool resume_buffering = current != crr::State::Stopped;
	context->pipeline->stop();
	delete context->pipeline;
	context->pipeline = new CapturePipeline(settings);
	context->pipeline->set_output(context->output);
	return !resume_buffering || context->pipeline->start();
}

static void crr_update_controls(CrrOutput *context)
{
	if (!context || !context->pipeline || !context->buffer_button ||
	    !context->save_button || !context->status_label)
		return;

	CapturePipeline *pipeline = context->pipeline;
	const crr::State state = pipeline->state();
	const bool buffering = pipeline->buffer_enabled();
	const bool saving = state == crr::State::Recording;
	const bool grace = state == crr::State::Grace;

	if (state == crr::State::Stopped && pipeline->needs_output_stop() &&
	    context->output && obs_output_active(context->output))
	{
		obs_output_stop(context->output);
	}

	context->buffer_button->setText(buffering
		? "Stop CRR Buffering"
		: "Start CRR Buffering");
	context->buffer_button->setEnabled(
		state != crr::State::Finalizing && state != crr::State::Error);
	context->buffer_button->setStyleSheet(buffering
		? "QPushButton { background-color: #2878c8; color: white; "
		  "font-weight: bold; padding: 8px; }"
		: "QPushButton { background-color: #555b63; color: white; padding: 8px; }");

	if (saving)
	{
		context->save_button->setText("Stop CRR Buffer");
		context->save_button->setStyleSheet(
			"QPushButton { background-color: #2878c8; color: white; "
			"font-weight: bold; padding: 8px; }");
	}
	else if (grace)
	{
		context->save_button->setText("Resume CRR Buffer");
		context->save_button->setStyleSheet(
			"QPushButton { background-color: #d29a00; color: black; "
			"font-weight: bold; padding: 8px; }");
	}
	else
	{
		context->save_button->setText("Start CRR Buffer");
		context->save_button->setStyleSheet(
			"QPushButton { background-color: #555b63; color: white; padding: 8px; }");
	}

	const bool save_action_available = saving || grace ||
		(buffering && pipeline->can_start_recording());
	context->save_button->setEnabled(save_action_available);

	if (!buffering && !saving && !grace)
	{
		context->status_label->setText("CRR buffer is off");
	}
	else if (grace)
	{
		context->status_label->setText(
			"Save is paused. Resume before the grace period expires.");
	}
	else if (saving)
	{
		context->status_label->setText(buffering
			? "Saving to file; RAM pre-buffer remains on."
			: "Saving to file; RAM pre-buffer is off.");
	}
	else
	{
		const double elapsed = std::min(
			pipeline->buffered_seconds(), pipeline->pre_buffer_seconds());
		const QString progress = QString("RAM pre-buffer: %1 / %2 seconds")
			.arg(elapsed, 0, 'f', 1)
			.arg(pipeline->pre_buffer_seconds(), 0, 'f', 1);
		context->status_label->setText(pipeline->can_start_recording()
			? progress + "\nReady to save (current partial buffer is included)."
			: progress + "\nWaiting for the first video keyframe.");
	}
}

static void crr_toggle_buffer(CrrOutput *context)
{
	if (!context || !context->pipeline || !context->output)
		return;

	CapturePipeline *pipeline = context->pipeline;
	if (pipeline->state() == crr::State::Stopped)
	{
		if (!obs_output_start(context->output))
			blog(LOG_ERROR, "[CRR] Could not start the RAM pre-buffer");
	}
	else if (pipeline->buffer_enabled())
	{
		if (pipeline->state() == crr::State::Buffering)
			obs_output_stop(context->output);
		else if (!pipeline->set_buffer_enabled(false))
			blog(LOG_WARNING, "[CRR] Could not stop RAM pre-buffer in the current state");
		else
			blog(LOG_INFO, "[CRR] RAM pre-buffer stopped; active saving continues");
	}
	else if (!pipeline->set_buffer_enabled(true))
	{
		blog(LOG_WARNING, "[CRR] Could not start RAM pre-buffer in the current state");
	}
	crr_update_controls(context);
}

static void crr_toggle_saving(CrrOutput *context)
{
	if (!context || !context->pipeline)
		return;

	CapturePipeline *pipeline = context->pipeline;
	switch (pipeline->state())
	{
	case crr::State::Buffering:
		if (!pipeline->start_recording())
			blog(LOG_WARNING,
			     "[CRR] Saving is not ready; start the pre-buffer and wait for a video keyframe");
		break;
	case crr::State::Recording:
		pipeline->stop_recording();
		break;
	case crr::State::Grace:
		pipeline->resume_recording();
		break;
	case crr::State::Stopped:
		blog(LOG_WARNING, "[CRR] Start the RAM pre-buffer before starting a save");
		break;
	case crr::State::Finalizing:
	case crr::State::Error:
		blog(LOG_WARNING, "[CRR] Saving control ignored in state %s",
		     pipeline->status().c_str());
		break;
	}
	crr_update_controls(context);
}

static bool crr_create_dock(CrrOutput *context)
{
	auto *window = static_cast<QWidget *>(obs_frontend_get_main_window());
	auto *dock = new QDockWidget("CRR Controls", window);
	dock->setObjectName("crr-controls");
	dock->setMinimumWidth(220);
	auto *panel = new QWidget(dock);
	auto *layout = new QVBoxLayout(panel);
	layout->setContentsMargins(8, 8, 8, 8);
	layout->setSpacing(6);

	context->buffer_button = new QPushButton(panel);
	context->save_button = new QPushButton(panel);
	context->status_label = new QLabel(panel);
	context->status_label->setWordWrap(true);
	context->buffer_button->setMinimumHeight(36);
	context->save_button->setMinimumHeight(36);
	layout->addWidget(context->buffer_button);
	layout->addWidget(context->save_button);
	layout->addWidget(context->status_label);
	layout->addStretch(1);
	dock->setWidget(panel);

	QObject::connect(context->buffer_button, &QPushButton::clicked,
			 dock, [context] { crr_toggle_buffer(context); });
	QObject::connect(context->save_button, &QPushButton::clicked,
			 dock, [context] { crr_toggle_saving(context); });
	context->refresh_timer = new QTimer(dock);
	context->refresh_timer->setInterval(100);
	QObject::connect(context->refresh_timer, &QTimer::timeout,
			 dock, [context] { crr_update_controls(context); });
	context->refresh_timer->start();

	if (!obs_frontend_add_custom_qdock("crr-controls", dock))
	{
		context->dock = nullptr;
		delete dock;
		return false;
	}
	context->dock = dock;
	dock->show();
	crr_update_controls(context);
	return true;
}

static const char *crr_output_name(void *)
{
	return "Continuous Replay Recorder";
}

static void *crr_output_create(obs_data_t *settings, obs_output_t *output)
{
	crr::Settings crr_settings = crr::SettingsManager::load_profile();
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
	obs_data_set_default_string(settings, "container_format", "mkv");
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
	obs_property_t *container = obs_properties_add_list(
		properties, "container_format", "Recording container",
		OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(container, "Matroska (.mkv)", "mkv");
	obs_property_list_add_string(container, "MPEG-4 (.mp4)", "mp4");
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
	if (context->pipeline->state() == crr::State::Buffering &&
	    !restart_pipeline(context, crr_settings))
		blog(LOG_ERROR, "[CRR] Failed to restart pipeline after settings update");
}

static void crr_open_settings(void *)
{
	crr::Settings settings = crr::SettingsManager::load_profile();
	QWidget *parent = static_cast<QWidget *>(obs_frontend_get_main_window());
	QDialog dialog(parent);
	dialog.setWindowTitle("Continuous Replay Recorder Settings");
	dialog.setModal(true);

	auto *form = new QFormLayout(&dialog);
	auto *pre_buffer = new QDoubleSpinBox(&dialog);
	pre_buffer->setRange(1.0, 300.0);
	pre_buffer->setDecimals(1);
	pre_buffer->setSingleStep(0.5);
	pre_buffer->setSuffix(" seconds");
	pre_buffer->setValue(settings.pre_buffer_seconds);
	form->addRow("Pre-buffer duration:", pre_buffer);

	auto *grace = new QDoubleSpinBox(&dialog);
	grace->setRange(0.1, 60.0);
	grace->setDecimals(1);
	grace->setSingleStep(0.1);
	grace->setSuffix(" seconds");
	grace->setValue(settings.grace_seconds);
	form->addRow("Resume grace period:", grace);

	auto *container = new QComboBox(&dialog);
	container->addItem("Matroska (.mkv)", "mkv");
	container->addItem("MPEG-4 (.mp4)", "mp4");
	container->setCurrentIndex(container->findData(
		QString::fromStdString(settings.container_format)));
	form->addRow("Recording format:", container);

	auto *directory = new QLineEdit(
		QString::fromStdString(settings.output_directory), &dialog);
	auto *browse = new QPushButton("Browse...", &dialog);
	auto *directory_row = new QWidget(&dialog);
	auto *directory_layout = new QHBoxLayout(directory_row);
	directory_layout->setContentsMargins(0, 0, 0, 0);
	directory_layout->addWidget(directory);
	directory_layout->addWidget(browse);
	QObject::connect(browse, &QPushButton::clicked, &dialog, [&] {
		const QString selected = QFileDialog::getExistingDirectory(
			&dialog, "Select recording directory", directory->text());
		if (!selected.isEmpty())
			directory->setText(selected);
	});
	form->addRow("Output directory:", directory_row);

	auto *filename = new QLineEdit(
		QString::fromStdString(settings.filename_format), &dialog);
	filename->setToolTip(
		"Tokens: %yyyy, %MM, %dd, %HH, %mm, %ss. Do not include a path.");
	form->addRow("Filename format:", filename);

	auto *video_bitrate = new QSpinBox(&dialog);
	video_bitrate->setRange(500, 100000);
	video_bitrate->setSuffix(" kbps");
	video_bitrate->setValue(settings.video_bitrate);
	form->addRow("Video bitrate:", video_bitrate);

	auto *audio_bitrate = new QSpinBox(&dialog);
	audio_bitrate->setRange(32, 512);
	audio_bitrate->setSuffix(" kbps");
	audio_bitrate->setValue(settings.audio_bitrate);
	form->addRow("Audio bitrate:", audio_bitrate);

	auto *keyframe_interval = new QSpinBox(&dialog);
	keyframe_interval->setRange(1, 10);
	keyframe_interval->setSuffix(" seconds");
	keyframe_interval->setValue(settings.keyframe_interval);
	form->addRow("Keyframe interval:", keyframe_interval);

	auto *buttons = new QDialogButtonBox(
		QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
	form->addRow(buttons);
	QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	if (dialog.exec() != QDialog::Accepted)
		return;

	if (!g_output || !g_output->pipeline)
	{
		QMessageBox::critical(parent, "CRR Settings",
				      "The CRR recording pipeline is not available.");
		return;
	}
	const crr::State current = g_output->pipeline->state();
	if (current == crr::State::Recording || current == crr::State::Grace ||
	    current == crr::State::Finalizing)
	{
		QMessageBox::warning(
			parent, "CRR Settings",
			"Settings cannot be changed while a save is active or waiting to resume. "
			"Wait for the current save to finalize, then try again.");
		return;
	}

	settings.pre_buffer_seconds = pre_buffer->value();
	settings.grace_seconds = grace->value();
	settings.container_format = container->currentData().toString().toStdString();
	settings.output_directory = directory->text().trimmed().toStdString();
	settings.filename_format = filename->text().trimmed().toStdString();
	settings.video_bitrate = video_bitrate->value();
	settings.audio_bitrate = audio_bitrate->value();
	settings.keyframe_interval = keyframe_interval->value();

	if (settings.output_directory.empty() ||
	    settings.filename_format.empty() ||
	    settings.filename_format.find_first_of("/\\") != std::string::npos)
	{
		QMessageBox::warning(
			parent, "Invalid CRR Settings",
			"Choose an output directory and enter a filename format without path separators.");
		return;
	}
	crr::SettingsManager::validate(settings);
	std::error_code filesystem_error;
	std::filesystem::create_directories(settings.output_directory, filesystem_error);
	if (filesystem_error ||
	    !std::filesystem::is_directory(settings.output_directory, filesystem_error))
	{
		QMessageBox::critical(
			parent, "Invalid output directory",
			"CRR could not create or access the selected output directory.");
		return;
	}
	if (!crr::SettingsManager::save_profile(settings))
	{
		QMessageBox::critical(
			parent, "Could not save settings",
			"OBS could not save CRR settings to the current profile.");
		return;
	}
	if (!restart_pipeline(g_output, settings))
	{
		QMessageBox::critical(
			parent, "Could not apply settings",
			"Settings were saved, but CRR could not restart its encoding pipeline. "
			"Check the OBS log for details.");
		return;
	}
	blog(LOG_INFO, "[CRR] Settings saved and encoding pipeline restarted");
}

static void crr_save_hotkey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	if (!pressed)
		return;
	crr_toggle_saving(static_cast<CrrOutput *>(data));
}

static void crr_buffer_hotkey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	if (pressed)
		crr_toggle_buffer(static_cast<CrrOutput *>(data));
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

	obs_frontend_add_tools_menu_item(
		"CRR Settings...", crr_open_settings, nullptr);

	obs_data_t *settings = obs_data_create();
	crr_output_get_defaults(settings);
	set_obs_settings(settings, crr::SettingsManager::load_profile());
	g_output = nullptr;
	obs_output_t *output = obs_output_create(
		"crr_output", "CRR internal output", settings, nullptr);
	obs_data_release(settings);
	if (!output)
	{
		blog(LOG_ERROR, "[CRR] Failed to create internal output");
		return false;
	}
	if (!g_output || !crr_create_dock(g_output))
	{
		blog(LOG_ERROR, "[CRR] Failed to create the CRR Controls dock");
		obs_output_release(output);
		return false;
	}

	obs_hotkey_id buffer_hotkey = obs_hotkey_register_frontend(
		"crr.toggle_buffer",
		"CRR: Start/Stop RAM pre-buffer",
		crr_buffer_hotkey,
		g_output);
	obs_hotkey_id save_hotkey = obs_hotkey_register_frontend(
		"crr.toggle_recording",
		"CRR: Start/Stop/Resume saving",
		crr_save_hotkey,
		g_output);
	if (buffer_hotkey == OBS_INVALID_HOTKEY_ID ||
	    save_hotkey == OBS_INVALID_HOTKEY_ID)
	{
		blog(LOG_ERROR, "[CRR] Failed to register CRR hotkeys");
		if (buffer_hotkey != OBS_INVALID_HOTKEY_ID)
			obs_hotkey_unregister(buffer_hotkey);
		if (save_hotkey != OBS_INVALID_HOTKEY_ID)
			obs_hotkey_unregister(save_hotkey);
		if (g_output->refresh_timer)
			g_output->refresh_timer->stop();
		obs_frontend_remove_dock("crr-controls");
		obs_output_release(output);
		return false;
	}

	g_output->buffer_hotkey = buffer_hotkey;
	g_output->save_hotkey = save_hotkey;
	blog(LOG_INFO,
	     "[CRR] Continuous Replay Recorder loaded with buffer and save hotkeys "
	     "(buffer 0x%llx, save 0x%llx)",
	     static_cast<unsigned long long>(buffer_hotkey),
	     static_cast<unsigned long long>(save_hotkey));
	return true;
}

void obs_module_unload(void)
{
	if (g_output)
	{
		if (g_output->refresh_timer)
			g_output->refresh_timer->stop();
		if (g_output->buffer_hotkey != OBS_INVALID_HOTKEY_ID)
			obs_hotkey_unregister(g_output->buffer_hotkey);
		if (g_output->save_hotkey != OBS_INVALID_HOTKEY_ID)
			obs_hotkey_unregister(g_output->save_hotkey);
		obs_frontend_remove_dock("crr-controls");
		if (g_output->output && obs_output_active(g_output->output))
			obs_output_stop(g_output->output);
		obs_output_release(g_output->output);
	}
}
