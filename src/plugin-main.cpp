#include "capture-pipeline.hpp"

#include <obs-module.h>
#include <obs-frontend-api.h>

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDockWidget>
#include <QFormLayout>
#include <QFrame>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>

using crr::CapturePipeline;

struct CrrOutput {
	obs_output_t *output = nullptr;
	CapturePipeline *pipeline = nullptr;
	obs_hotkey_id save_hotkey = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id buffer_hotkey = OBS_INVALID_HOTKEY_ID;
	QDockWidget *dock = nullptr;
	QWidget *control_panel = nullptr;
	QWidget *dock_placeholder = nullptr;
	QPushButton *buffer_button = nullptr;
	QPushButton *save_button = nullptr;
	QTimer *refresh_timer = nullptr;
	QFrame *obs_controls_frame = nullptr;
	QVBoxLayout *obs_controls_layout = nullptr;
	QPushButton *obs_replay_buffer_button = nullptr;
	QPushButton *obs_save_replay_button = nullptr;
	bool controls_in_obs_dock = false;
	bool native_controls_captured = false;
	bool native_replay_buffer_available = false;
	bool native_controls_hidden = false;
	bool hide_obs_replay_buffer_controls = false;
	std::string buffer_start_error;
	std::string save_action_error;
};

static CrrOutput *g_output = nullptr;

static bool crr_resolve_obs_controls(CrrOutput *context)
{
	if (!context)
		return false;
	auto *window = static_cast<QWidget *>(obs_frontend_get_main_window());
	if (!window)
		return false;

	context->obs_controls_frame =
		window->findChild<QFrame *>("controlsFrame");
	if (!context->obs_controls_frame)
		return false;
	context->obs_controls_layout =
		context->obs_controls_frame->findChild<QVBoxLayout *>("buttonsVLayout");
	context->obs_replay_buffer_button =
		context->obs_controls_frame->findChild<QPushButton *>("replayBufferButton");
	context->obs_save_replay_button =
		context->obs_controls_frame->findChild<QPushButton *>("saveReplayButton");
	return context->obs_controls_layout &&
	       context->obs_replay_buffer_button &&
	       context->obs_save_replay_button;
}

static bool crr_apply_display_preferences(
	CrrOutput *context, const crr::Settings &settings)
{
	if (!crr_resolve_obs_controls(context))
	{
		blog(LOG_WARNING,
		     "[CRR] Could not locate OBS Controls widgets; display preferences were not applied");
		return false;
	}

	if (!context->native_controls_captured)
	{
		context->native_replay_buffer_available =
			!context->obs_replay_buffer_button->isHidden();
		context->native_controls_captured = true;
	}

	if (settings.controls_in_obs_dock != context->controls_in_obs_dock)
	{
		if (settings.controls_in_obs_dock)
		{
			if (context->dock->widget() == context->control_panel)
				context->dock->setWidget(context->dock_placeholder);
			context->control_panel->setParent(context->obs_controls_frame);
			const int before_stretch = std::max(
				0, context->obs_controls_layout->count() - 1);
			context->obs_controls_layout->insertWidget(
				before_stretch, context->control_panel);
			context->control_panel->show();
			context->dock->toggleViewAction()->setEnabled(false);
			context->dock->hide();
		}
		else
		{
			context->obs_controls_layout->removeWidget(context->control_panel);
			context->control_panel->hide();
			context->control_panel->setParent(nullptr);
			context->dock->setWidget(context->control_panel);
			context->dock->toggleViewAction()->setEnabled(true);
			context->dock->show();
		}
		context->controls_in_obs_dock = settings.controls_in_obs_dock;
	}

	if (settings.hide_obs_replay_buffer_controls)
	{
		context->obs_replay_buffer_button->hide();
		context->obs_save_replay_button->hide();
		context->native_controls_hidden = true;
	}
	else if (context->native_controls_hidden)
	{
		context->obs_replay_buffer_button->setVisible(
			context->native_replay_buffer_available);
		context->obs_save_replay_button->setVisible(
			context->native_replay_buffer_available &&
			obs_frontend_replay_buffer_active());
		context->native_controls_hidden = false;
	}
	context->hide_obs_replay_buffer_controls =
		settings.hide_obs_replay_buffer_controls;
	return true;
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
	if (!resume_buffering || context->pipeline->start())
		return true;
	if (obs_output_active(context->output))
		obs_output_stop(context->output);
	return false;
}

static void crr_update_controls(CrrOutput *context)
{
	if (!context || !context->pipeline || !context->buffer_button ||
	    !context->save_button)
		return;

	CapturePipeline *pipeline = context->pipeline;
	const bool recording_paused = obs_frontend_recording_active() &&
				      obs_frontend_recording_paused();
	pipeline->set_recording_paused(recording_paused);
	if (context->hide_obs_replay_buffer_controls)
	{
		if (context->obs_replay_buffer_button)
		{
			if (!context->obs_replay_buffer_button->isHidden())
				context->native_replay_buffer_available = true;
			context->obs_replay_buffer_button->hide();
		}
		if (context->obs_save_replay_button)
			context->obs_save_replay_button->hide();
	}
	if (context->controls_in_obs_dock && context->dock->isVisible())
		context->dock->hide();
	const crr::State state = pipeline->state();
	const bool buffering = pipeline->buffer_enabled();
	const bool saving = state == crr::State::Recording ||
			    pipeline->save_pending();
	const bool grace = state == crr::State::Grace;

	if (state == crr::State::Stopped && pipeline->needs_output_stop() &&
	    context->output && obs_output_active(context->output))
	{
		obs_output_stop(context->output);
	}

	const bool start_failed = state == crr::State::Stopped &&
				  !context->buffer_start_error.empty();
	context->buffer_button->setText(start_failed
		? "CRR Buffer Failed"
		: (buffering ? "Stop CRR Buffering" : "Start CRR Buffering"));
	context->buffer_button->setEnabled(
		state != crr::State::Finalizing && state != crr::State::Error);
	if (start_failed)
	{
		context->buffer_button->setStyleSheet(
			"QPushButton { background-color: #a83232; color: white; "
			"font-weight: bold; padding: 8px; }");
		context->buffer_button->setToolTip(
			QString::fromStdString(context->buffer_start_error));
	}
	else
	{
		context->buffer_button->setStyleSheet(buffering
			? "QPushButton { background-color: #2878c8; color: white; "
			  "font-weight: bold; padding: 8px; }"
			: "QPushButton { background-color: #555b63; color: white; padding: 8px; }");
		context->buffer_button->setToolTip({});
	}

	const bool save_failed = !context->save_action_error.empty() &&
				 !saving && !grace;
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
	else if (save_failed)
	{
		context->save_button->setText("CRR Save Failed");
		context->save_button->setStyleSheet(
			"QPushButton { background-color: #a83232; color: white; "
			"font-weight: bold; padding: 8px; }");
		context->save_button->setToolTip(
			QString::fromStdString(context->save_action_error));
	}
	else
	{
		context->save_button->setText("Start CRR Buffer");
		context->save_button->setStyleSheet(
			"QPushButton { background-color: #555b63; color: white; padding: 8px; }");
		context->save_button->setToolTip({});
	}

	const bool save_action_available = saving || grace || buffering;
	context->save_button->setEnabled(save_action_available);
}

static void crr_toggle_buffer(CrrOutput *context)
{
	if (!context || !context->pipeline || !context->output)
		return;

	CapturePipeline *pipeline = context->pipeline;
	if (pipeline->state() == crr::State::Stopped)
	{
		if (obs_output_active(context->output))
			obs_output_stop(context->output);
		pipeline->stop();
		delete pipeline;
		context->pipeline = new CapturePipeline(
			crr::SettingsManager::load_profile());
		context->pipeline->set_output(context->output);
		context->buffer_start_error.clear();
		context->buffer_button->setText("Starting CRR Buffer...");
		context->buffer_button->setStyleSheet(
			"QPushButton { background-color: #2878c8; color: white; "
			"font-weight: bold; padding: 8px; }");
		context->buffer_button->setEnabled(false);
		context->buffer_button->repaint();
		if (!obs_output_start(context->output))
		{
			if (context->buffer_start_error.empty())
				context->buffer_start_error =
					context->pipeline->status() == "Stopped"
						? "OBS refused to start the CRR output. Check the OBS log."
						: context->pipeline->status();
			blog(LOG_ERROR, "[CRR] Could not start the RAM pre-buffer");
		}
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
	bool action_failed = false;
	switch (pipeline->state())
	{
	case crr::State::Buffering:
		if (!pipeline->start_recording())
		{
			action_failed = true;
			blog(LOG_WARNING,
			     "[CRR] Saving could not be started; ensure the CRR pre-buffer is running");
		}
		break;
	case crr::State::Recording:
		action_failed = !pipeline->stop_recording();
		break;
	case crr::State::Grace:
		action_failed = !pipeline->resume_recording();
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
	if (action_failed)
		context->save_action_error = pipeline->status();
	else
		context->save_action_error.clear();
	crr_update_controls(context);
}

static bool crr_create_dock(CrrOutput *context)
{
	auto *window = static_cast<QWidget *>(obs_frontend_get_main_window());
	auto *dock = new QDockWidget("CRR Controls", window);
	dock->setObjectName("crr-controls");
	dock->setMinimumWidth(220);
	auto *panel = new QWidget(dock);
	context->control_panel = panel;
	context->dock_placeholder = new QWidget(dock);
	auto *layout = new QVBoxLayout(panel);
	layout->setContentsMargins(8, 8, 8, 8);
	layout->setSpacing(6);

	context->buffer_button = new QPushButton(panel);
	context->save_button = new QPushButton(panel);
	context->buffer_button->setMinimumHeight(36);
	context->save_button->setMinimumHeight(36);
	layout->addWidget(context->buffer_button);
	layout->addWidget(context->save_button);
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
	if (!context->pipeline->start())
	{
		context->buffer_start_error = context->pipeline->status();
		if (context->buffer_start_error.empty())
			context->buffer_start_error =
				"CRR could not start its encoded capture. Check the OBS log.";
		return false;
	}
	context->buffer_start_error.clear();
	return true;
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

	auto *controls_in_obs_dock = new QCheckBox(
		"Place CRR buttons in the OBS Controls dock instead of a separate dock",
		&dialog);
	controls_in_obs_dock->setChecked(settings.controls_in_obs_dock);
	form->addRow("CRR button location:", controls_in_obs_dock);

	auto *hide_obs_replay_buffer_controls = new QCheckBox(
		"Hide OBS's built-in Replay Buffer and Save Replay buttons",
		&dialog);
	hide_obs_replay_buffer_controls->setChecked(
		settings.hide_obs_replay_buffer_controls);
	form->addRow("OBS Replay Buffer buttons:", hide_obs_replay_buffer_controls);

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
	    current == crr::State::Finalizing ||
	    g_output->pipeline->save_pending())
	{
		QMessageBox::warning(
			parent, "CRR Settings",
			"Settings cannot be changed while a save is queued, active or waiting to resume. "
			"Wait for the current save to finalize, then try again.");
		return;
	}

	settings.pre_buffer_seconds = pre_buffer->value();
	settings.grace_seconds = grace->value();
	settings.controls_in_obs_dock = controls_in_obs_dock->isChecked();
	settings.hide_obs_replay_buffer_controls =
		hide_obs_replay_buffer_controls->isChecked();

	crr::SettingsManager::validate(settings);
	if (!crr_resolve_obs_controls(g_output))
	{
		QMessageBox::critical(
			parent, "CRR Controls unavailable",
			"CRR could not locate OBS's Controls panel. The display settings "
			"were not applied.");
		return;
	}
	if (!crr::SettingsManager::save_profile(settings))
	{
		QMessageBox::critical(
			parent, "Could not save settings",
			"OBS could not save CRR settings to the current profile.");
		return;
	}
	if (!crr_apply_display_preferences(g_output, settings))
	{
		QMessageBox::critical(
			parent, "Could not apply CRR display settings",
			"CRR settings were saved, but OBS's Controls panel could not be updated. "
			"Check the OBS log and restart OBS.");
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

static void crr_frontend_event(enum obs_frontend_event event, void *data)
{
	auto *context = static_cast<CrrOutput *>(data);
	if (!context || !context->pipeline)
		return;
	if (event == OBS_FRONTEND_EVENT_RECORDING_PAUSED)
		context->pipeline->set_recording_paused(true);
	else if (event == OBS_FRONTEND_EVENT_RECORDING_UNPAUSED ||
		 event == OBS_FRONTEND_EVENT_RECORDING_STOPPED)
		context->pipeline->set_recording_paused(false);
}

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-continuous-replay-recorder", "en-US")

bool obs_module_load(void)
{
	obs_output_info info = {};
	info.id = "crr_output";
	info.flags = OBS_OUTPUT_ENCODED | OBS_OUTPUT_CAN_PAUSE;
	info.get_name = crr_output_name;
	info.create = crr_output_create;
	info.destroy = crr_output_destroy;
	info.start = crr_output_start;
	info.stop = crr_output_stop;
	info.encoded_packet = crr_output_encoded_packet;
	info.encoded_video_codecs = "h264;hevc;av1;vp8;vp9;prores;ffv1";
	info.encoded_audio_codecs =
		"aac;opus;flac;vorbis;mp3;pcm_s16le;pcm_s24le;pcm_s32le";
	obs_register_output(&info);

	obs_frontend_add_tools_menu_item(
		"CRR Settings...", crr_open_settings, nullptr);

	obs_data_t *settings = obs_data_create();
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
	obs_frontend_add_event_callback(crr_frontend_event, g_output);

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
		obs_frontend_remove_event_callback(crr_frontend_event, g_output);
		obs_output_release(output);
		return false;
	}

	g_output->buffer_hotkey = buffer_hotkey;
	g_output->save_hotkey = save_hotkey;
	const crr::Settings display_settings =
		crr::SettingsManager::load_profile();
	if (!crr_apply_display_preferences(g_output, display_settings))
		blog(LOG_WARNING,
		     "[CRR] Using the separate dock because display preferences could not be applied");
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
		if (g_output->controls_in_obs_dock && g_output->control_panel)
		{
			g_output->obs_controls_layout->removeWidget(g_output->control_panel);
			delete g_output->control_panel;
			g_output->control_panel = nullptr;
		}
		obs_frontend_remove_dock("crr-controls");
		obs_frontend_remove_event_callback(crr_frontend_event, g_output);
		if (g_output->output && obs_output_active(g_output->output))
			obs_output_stop(g_output->output);
		obs_output_release(g_output->output);
	}
}
