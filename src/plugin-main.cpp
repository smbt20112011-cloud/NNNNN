#include <obs-module.h>
#include <obs.h>
#include <obs-frontend-api.h>
#include <util/platform.h>

#include <QByteArray>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMainWindow>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <QWidget>

#include <initializer_list>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <chrono>
#include <mutex>
#include <thread>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("NNNNN", "en-US")

MODULE_EXPORT const char *obs_module_name(void) { return "PlayLink Server"; }
MODULE_EXPORT const char *obs_module_description(void)
{
	return "Independent SRT input source for OBS Studio";
}

static constexpr const char *SOURCE_ID = "playlink_srt_input";
static constexpr const char *SOURCE_NAME = "PlayLink SRT";
static constexpr const char *INTERNAL_NAME = "PlayLink SRT Internal Receiver";

// If video is arriving but no audio block has been received for this long,
// a warning is written to the OBS log (helps to tell "sender has no audio
// track" apart from "audio is received but not routed").
static constexpr float NO_AUDIO_WARNING_SECONDS = 10.0f;

static QWidget *g_dock = nullptr;

struct PlayLinkConfig {
	QString ip;
	QString port;
	QString key;
	QString ffmpeg_options; // optional, e.g. "analyzeduration=10000000 probesize=10000000"
	int latency = 0; // must come from config.json (latency_ms)
	bool valid = false;
};

struct ReceiverParams {
	QByteArray input;
	QByteArray input_format;
	QByteArray ffmpeg_options;
	int buffering_mb = 2;
	int reconnect_delay_sec = 2;
	bool restart_on_activate = true;
	bool hw_decode = false;
	bool clear_on_media_end = false;
	bool close_when_inactive = false;
	int color_range = 0;
	bool linear_alpha = false;
	bool seekable = false;
	QString signature; // identifies the effective receiver configuration
	bool valid = false;
};

struct PlayLinkSource {
	obs_source_t *source = nullptr;   // the visible PlayLink source (video + audio)
	obs_source_t *receiver = nullptr; // private OBS FFmpeg Media Source
	QString signature;

	// Protects `receiver`: it is read from the graphics / audio threads and
	// swapped from the UI thread.
	std::mutex lock;

	// Diagnostics.
	std::atomic<uint64_t> audio_blocks{0};
	std::atomic<bool> diag_reset{true};
	float seconds_waiting_for_audio = 0.0f; // touched only by the tick thread
	bool warned_no_audio = false;           // touched only by the tick thread

	// Hang diagnostics (trace only, remove once the freeze is understood).
	std::atomic<uint64_t> audio_hb_last_ns{0};
	std::atomic<int> audio_hb_count{0};
	std::atomic<bool> first_render_logged{false};
	float tick_hb_accum = 0.0f; // touched only by the tick thread
	int tick_hb_count = 0;      // touched only by the tick thread
};

static PlayLinkConfig read_config()
{
	PlayLinkConfig config;
	char *path = obs_module_file("config.json");
	if (!path)
		return config;

	QFile file(QString::fromUtf8(path));
	bfree(path);
	if (!file.open(QIODevice::ReadOnly))
		return config;

	QJsonParseError error{};
	const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
	if (error.error != QJsonParseError::NoError || !document.isObject())
		return config;

	const QJsonObject object = document.object();
	config.ip = object.value("ip").toString().trimmed();
	config.port = object.value("port").toString().trimmed();
	config.key = object.value("key").toString().trimmed();
	config.ffmpeg_options = object.value("ffmpeg_options").toString().trimmed();
	config.latency = object.value("latency_ms").toInt(0);

	bool port_ok = false;
	const int port_number = config.port.toInt(&port_ok);
	config.valid = !config.ip.isEmpty() && port_ok && port_number > 0 &&
		       port_number <= 65535 && !config.key.isEmpty() &&
		       config.latency >= 20 && config.latency <= 8000;
	if (config.latency < 20 || config.latency > 8000)
		blog(LOG_ERROR,
		     "[PlayLink] latency_ms in config.json is missing or out of range (%d). It must be between 20 and 8000.",
		     config.latency);
	return config;
}

static QString make_srt_url(const PlayLinkConfig &config)
{
	if (!config.valid)
		return QString();

	QUrl url;
	url.setScheme("srt");
	url.setHost(config.ip);
	url.setPort(config.port.toInt());

	QUrlQuery query;
	query.addQueryItem("mode", "caller");
	// FFmpeg's libsrt expects the latency option in microseconds.
	query.addQueryItem("latency", QString::number(config.latency * 1000));
	query.addQueryItem("streamid", config.key);
	url.setQuery(query);
	return url.toString(QUrl::FullyEncoded);
}

static const char *playlink_get_name(void *)
{
	return SOURCE_NAME;
}

static void playlink_get_defaults(obs_data_t *settings)
{
	// Display-only text shown (disabled) in place of the server link. The
	// real SRT URL comes from config.json and is never stored in the scene.
	obs_data_set_string(settings, "input", "PlayLink Server");
	obs_data_set_bool(settings, "is_local_file", false);
	obs_data_set_string(settings, "input_format", "mpegts");
	obs_data_set_int(settings, "buffering_mb", 2);
	obs_data_set_int(settings, "reconnect_delay_sec", 2);
	obs_data_set_bool(settings, "restart_on_activate", true);
	obs_data_set_bool(settings, "hw_decode", false);
	obs_data_set_bool(settings, "clear_on_media_end", false);
	obs_data_set_bool(settings, "close_when_inactive", false);
	obs_data_set_int(settings, "color_range", 0);
	obs_data_set_bool(settings, "linear_alpha", false);
	obs_data_set_bool(settings, "seekable", false);
	obs_data_set_string(settings, "ffmpeg_options", "");
}

static obs_properties_t *playlink_get_properties(void *)
{
	blog(LOG_INFO, "[PlayLink][trace] get_properties: begin");
	// Reuse the properties page of OBS's own Media Source so that it looks
	// and behaves exactly like the original one (same labels, language,
	// sliders and tooltips).
	obs_properties_t *properties = obs_get_source_properties("ffmpeg_source");
	if (!properties)
		return obs_properties_create();

	// Local-file options make no sense for a server stream.
	for (const char *name : {"is_local_file", "local_file", "looping", "speed_percent"}) {
		if (obs_property_t *prop = obs_properties_get(properties, name))
			obs_property_set_visible(prop, false);
	}

	// The server link stays in the same place but is locked: it only shows
	// "PlayLink Server" and the real address is read from config.json.
	if (obs_property_t *input = obs_properties_get(properties, "input"))
		obs_property_set_enabled(input, false);

	blog(LOG_INFO, "[PlayLink][trace] get_properties: end");
	return properties;
}

static ReceiverParams read_receiver_params(obs_data_t *settings)
{
	ReceiverParams params;

	const PlayLinkConfig config = read_config();
	const QString srt_url = make_srt_url(config);
	if (srt_url.isEmpty()) {
		blog(LOG_ERROR, "[PlayLink] PlayLink Server configuration is missing or invalid.");
		return params;
	}

	const char *input_format = obs_data_get_string(settings, "input_format");
	const int reconnect_delay = (int)obs_data_get_int(settings, "reconnect_delay_sec");
	const int buffering = (int)obs_data_get_int(settings, "buffering_mb");

	// FFmpeg options: the hidden ones from config.json first, then the ones
	// the user typed in the properties page.
	QByteArray options = config.ffmpeg_options.toUtf8();
	const QByteArray user_options =
		QByteArray(obs_data_get_string(settings, "ffmpeg_options")).trimmed();
	if (!user_options.isEmpty()) {
		if (!options.isEmpty())
			options += ' ';
		options += user_options;
	}

	params.input = srt_url.toUtf8();
	params.input_format = (input_format && *input_format) ? input_format : "mpegts";
	params.ffmpeg_options = options;
	params.buffering_mb = buffering > 0 ? buffering : 2;
	params.reconnect_delay_sec = reconnect_delay > 0 ? reconnect_delay : 2;
	params.restart_on_activate = obs_data_get_bool(settings, "restart_on_activate");
	params.hw_decode = obs_data_get_bool(settings, "hw_decode");
	params.clear_on_media_end = obs_data_get_bool(settings, "clear_on_media_end");
	params.close_when_inactive = obs_data_get_bool(settings, "close_when_inactive");
	params.color_range = (int)obs_data_get_int(settings, "color_range");
	params.linear_alpha = obs_data_get_bool(settings, "linear_alpha");
	params.seekable = obs_data_get_bool(settings, "seekable");

	params.signature = QString::fromUtf8(params.input) + QLatin1Char('\n') +
			   QString::fromUtf8(params.input_format) + QLatin1Char('\n') +
			   QString::fromUtf8(params.ffmpeg_options) + QLatin1Char('\n') +
			   QString::number(params.buffering_mb) + QLatin1Char('\n') +
			   QString::number(params.reconnect_delay_sec) + QLatin1Char('\n') +
			   QString::number((int)params.restart_on_activate) + QLatin1Char('\n') +
			   QString::number((int)params.hw_decode) + QLatin1Char('\n') +
			   QString::number((int)params.clear_on_media_end) + QLatin1Char('\n') +
			   QString::number((int)params.close_when_inactive) + QLatin1Char('\n') +
			   QString::number(params.color_range) + QLatin1Char('\n') +
			   QString::number((int)params.linear_alpha) + QLatin1Char('\n') +
			   QString::number((int)params.seekable);
	params.valid = true;
	blog(LOG_INFO, "[PlayLink] Effective settings: latency=%d ms, buffering=%d MB.",
	     config.latency, params.buffering_mb);
	return params;
}

static obs_source_t *create_internal_receiver(const ReceiverParams &params)
{
	if (!obs_source_get_display_name("ffmpeg_source")) {
		blog(LOG_ERROR, "[PlayLink] OBS FFmpeg Media Source is unavailable.");
		return nullptr;
	}

	obs_data_t *child_settings = obs_data_create();
	obs_data_set_string(child_settings, "input", params.input.constData());
	obs_data_set_string(child_settings, "input_format", params.input_format.constData());
	if (!params.ffmpeg_options.isEmpty())
		obs_data_set_string(child_settings, "ffmpeg_options", params.ffmpeg_options.constData());
	obs_data_set_bool(child_settings, "is_local_file", false);
	obs_data_set_bool(child_settings, "restart_on_activate", params.restart_on_activate);
	obs_data_set_bool(child_settings, "hw_decode", params.hw_decode);
	obs_data_set_bool(child_settings, "clear_on_media_end", params.clear_on_media_end);
	obs_data_set_bool(child_settings, "close_when_inactive", params.close_when_inactive);
	obs_data_set_int(child_settings, "color_range", params.color_range);
	obs_data_set_bool(child_settings, "linear_alpha", params.linear_alpha);
	obs_data_set_bool(child_settings, "seekable", params.seekable);
	obs_data_set_int(child_settings, "speed_percent", 100);
	obs_data_set_int(child_settings, "reconnect_delay_sec", params.reconnect_delay_sec);
	obs_data_set_int(child_settings, "buffering_mb", params.buffering_mb);

	obs_source_t *receiver =
		obs_source_create_private("ffmpeg_source", INTERNAL_NAME, child_settings);
	obs_data_release(child_settings);
	return receiver;
}

/*
 * Audio path.
 *
 * The previous implementation exposed PlayLink as a video-only "composite"
 * source and mixed the child's audio by hand in audio_render(). Such a source
 * has no OBS_SOURCE_AUDIO flag, so OBS does not treat it as an audio source at
 * all: it never appears in the Audio Mixer, has no volume/mute/track/sync
 * offset/monitoring controls, and its audio cannot be heard or checked in OBS.
 *
 * Now PlayLink is a regular audio+video source. The private FFmpeg receiver
 * decodes the SRT/MPEG-TS stream; every audio block it produces is forwarded
 * here, with its ORIGINAL timestamp, to obs_source_output_audio() of the
 * PlayLink source. The video of the same stream is rendered from the same
 * receiver, so both use the same clock and stay in sync. OBS then handles
 * resampling, buffering, tracks, monitoring and the sync offset as for any
 * other source.
 *
 * This callback runs on the FFmpeg decode thread.
 */
static void playlink_receiver_audio(void *param, obs_source_t *, const struct audio_data *audio,
				    bool)
{
	auto *context = static_cast<PlayLinkSource *>(param);
	if (!context || !context->source || !audio || audio->frames == 0 || !audio->data[0])
		return;

	struct obs_audio_info oai {};
	if (!obs_get_audio_info(&oai))
		return;

	const size_t channels = get_audio_channels(oai.speakers);

	struct obs_source_audio out {};
	for (size_t i = 0; i < channels && i < MAX_AV_PLANES; ++i)
		out.data[i] = audio->data[i];
	out.frames = audio->frames;
	out.speakers = oai.speakers;
	out.format = AUDIO_FORMAT_FLOAT_PLANAR;
	out.samples_per_sec = oai.samples_per_sec;
	out.timestamp = audio->timestamp;

	obs_source_output_audio(context->source, &out);

	{
		const uint64_t now = os_gettime_ns();
		const uint64_t last = context->audio_hb_last_ns.load();
		if (now - last > 3000000000ULL && context->audio_hb_count.load() < 200) {
			context->audio_hb_last_ns.store(now);
			context->audio_hb_count.fetch_add(1);
			blog(LOG_INFO,
			     "[PlayLink][trace] audio callback alive: blocks=%llu, frames=%u",
			     (unsigned long long)context->audio_blocks.load(),
			     (unsigned)audio->frames);
		}
	}

	if (context->audio_blocks.fetch_add(1) == 0) {
		blog(LOG_INFO,
		     "[PlayLink] Audio is arriving from the SRT stream (%u frames/block, %u Hz, %u channels).",
		     (unsigned)audio->frames, (unsigned)oai.samples_per_sec, (unsigned)channels);
	}
}

static void playlink_detach_receiver(PlayLinkSource *context)
{
	obs_source_t *old = nullptr;
	{
		std::lock_guard<std::mutex> guard(context->lock);
		old = context->receiver;
		context->receiver = nullptr;
		context->signature.clear();
	}
	if (!old)
		return;
	blog(LOG_INFO, "[PlayLink][trace] detach: begin");

	// Removing the callback waits for a callback that is currently running,
	// so after this call nothing can touch `context->source` anymore.
	obs_source_remove_audio_capture_callback(old, playlink_receiver_audio, context);
	blog(LOG_INFO, "[PlayLink][trace] detach: audio callback removed");
	obs_source_remove_active_child(context->source, old);
	blog(LOG_INFO, "[PlayLink][trace] detach: active child removed");

	// Destroying an FFmpeg source joins its decode thread, which can block
	// for a long time while an SRT connection attempt is still in progress.
	// Never do that on the UI / graphics thread (it freezes OBS), so the
	// final release happens on a worker thread after a short grace period
	// that lets other threads finish with the pointer.
	std::thread([old]() {
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		obs_source_release(old);
	}).detach();
}

static bool playlink_attach_receiver(PlayLinkSource *context, const ReceiverParams &params)
{
	blog(LOG_INFO, "[PlayLink][trace] attach: creating receiver");
	obs_source_t *receiver = create_internal_receiver(params);
	if (!receiver)
		return false;
	blog(LOG_INFO, "[PlayLink][trace] attach: receiver created");

	// The receiver's own audio must not reach the mix a second time; its
	// audio is delivered through the PlayLink source instead.
	obs_source_set_audio_mixers(receiver, 0);
	obs_source_add_audio_capture_callback(receiver, playlink_receiver_audio, context);

	if (!obs_source_add_active_child(context->source, receiver)) {
		obs_source_remove_audio_capture_callback(receiver, playlink_receiver_audio, context);
		obs_source_release(receiver);
		blog(LOG_ERROR, "[PlayLink] Could not activate the internal FFmpeg receiver.");
		return false;
	}

	{
		std::lock_guard<std::mutex> guard(context->lock);
		context->receiver = receiver;
		context->signature = params.signature;
	}
	context->audio_blocks.store(0);
	context->diag_reset.store(true);
	blog(LOG_INFO, "[PlayLink][trace] attach: done");
	return true;
}

static void *playlink_create(obs_data_t *settings, obs_source_t *source)
{
	auto *context = new PlayLinkSource;
	context->source = source;

	const ReceiverParams params = read_receiver_params(settings);
	if (!params.valid || !playlink_attach_receiver(context, params)) {
		delete context;
		return nullptr;
	}

	blog(LOG_INFO, "[PlayLink] Independent PlayLink SRT input created.");
	return context;
}

static void playlink_update(void *data, obs_data_t *settings)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context)
		return;

	blog(LOG_INFO, "[PlayLink][trace] update: begin");
	const ReceiverParams params = read_receiver_params(settings);
	if (!params.valid)
		return;

	{
		// OBS calls update() right after create() and on every property
		// change. Re-creating the receiver each time drops the SRT
		// session and restarts audio/video timing, so keep it when the
		// effective configuration did not change.
		std::lock_guard<std::mutex> guard(context->lock);
		if (context->receiver && context->signature == params.signature)
			return;
	}

	// Release the old receiver BEFORE creating the new one so that two SRT
	// sessions with the same stream id are never open at the same time.
	playlink_detach_receiver(context);
	if (playlink_attach_receiver(context, params))
		blog(LOG_INFO, "[PlayLink] SRT receiver settings updated.");
}

static void playlink_destroy(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context)
		return;
	playlink_detach_receiver(context);
	delete context;
	blog(LOG_INFO, "[PlayLink] Independent SRT input destroyed.");
}

static uint32_t playlink_width(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context)
		return 0;
	std::lock_guard<std::mutex> guard(context->lock);
	return context->receiver ? obs_source_get_width(context->receiver) : 0;
}

static uint32_t playlink_height(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context)
		return 0;
	std::lock_guard<std::mutex> guard(context->lock);
	return context->receiver ? obs_source_get_height(context->receiver) : 0;
}

static void playlink_video_render(void *data, gs_effect_t *)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context)
		return;
	const bool first = !context->first_render_logged.exchange(true);
	if (first)
		blog(LOG_INFO, "[PlayLink][trace] first video_render: begin");
	std::lock_guard<std::mutex> guard(context->lock);
	if (context->receiver)
		obs_source_video_render(context->receiver);
	if (first)
		blog(LOG_INFO, "[PlayLink][trace] first video_render: done");
}

static void playlink_enum_active_sources(void *data, obs_source_enum_proc_t callback, void *param)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context)
		return;
	// No lock here: the callback re-enters OBS and must not run under our
	// mutex. The receiver is released only after a grace period (see detach).
	obs_source_t *receiver = nullptr;
	{
		std::lock_guard<std::mutex> guard(context->lock);
		receiver = context->receiver;
	}
	if (receiver)
		callback(context->source, receiver, param);
}

static void playlink_video_tick(void *data, float seconds)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context)
		return;

	context->tick_hb_accum += seconds;
	if (context->tick_hb_accum >= 3.0f && context->tick_hb_count < 200) {
		context->tick_hb_accum = 0.0f;
		++context->tick_hb_count;
		uint32_t hb_width = 0;
		{
			std::lock_guard<std::mutex> guard(context->lock);
			hb_width = context->receiver ? obs_source_get_width(context->receiver) : 0;
		}
		blog(LOG_INFO, "[PlayLink][trace] graphics tick alive: width=%u, audio_blocks=%llu",
		     (unsigned)hb_width, (unsigned long long)context->audio_blocks.load());
	}

	if (context->diag_reset.exchange(false)) {
		context->seconds_waiting_for_audio = 0.0f;
		context->warned_no_audio = false;
	}

	if (context->warned_no_audio || context->audio_blocks.load() > 0)
		return;

	obs_source_t *receiver = nullptr;
	uint32_t width = 0;
	{
		std::lock_guard<std::mutex> guard(context->lock);
		receiver = context->receiver;
		width = receiver ? obs_source_get_width(receiver) : 0;
	}

	if (width == 0) {
		// No video yet: still connecting.
		context->seconds_waiting_for_audio = 0.0f;
		return;
	}

	context->seconds_waiting_for_audio += seconds;
	if (context->seconds_waiting_for_audio >= NO_AUDIO_WARNING_SECONDS) {
		context->warned_no_audio = true;
		blog(LOG_WARNING,
		     "[PlayLink] Video is arriving but no audio has been received for %d seconds. "
		     "Check that the sender includes an audio track (AAC / Opus / MP3) in the "
		     "MPEG-TS stream.",
		     (int)NO_AUDIO_WARNING_SECONDS);
	}
}

static void register_playlink_source()
{
	static obs_source_info info = {};
	info.id = SOURCE_ID;
	info.type = OBS_SOURCE_TYPE_INPUT;
	// OBS_SOURCE_AUDIO makes PlayLink a real audio source: it shows up in the
	// Audio Mixer and supports volume, mute, tracks, monitoring and sync
	// offset. The audio itself is fed with obs_source_output_audio().
	// OBS_SOURCE_DO_NOT_DUPLICATE avoids opening a second SRT session with the
	// same stream id when a scene is duplicated.
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE;
	info.get_name = playlink_get_name;
	info.create = playlink_create;
	info.destroy = playlink_destroy;
	info.get_defaults = playlink_get_defaults;
	info.get_properties = playlink_get_properties;
	info.update = playlink_update;
	info.get_width = playlink_width;
	info.get_height = playlink_height;
	info.video_render = playlink_video_render;
	info.video_tick = playlink_video_tick;
	info.enum_active_sources = playlink_enum_active_sources;
	info.icon_type = OBS_ICON_TYPE_MEDIA;
	obs_register_source(&info);
	blog(LOG_INFO, "[PlayLink] PlayLink SRT input source registered in OBS.");
}

static void build_dock()
{
	if (g_dock)
		return;

	auto *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	if (!window)
		return;

	g_dock = new QWidget(window);
	g_dock->setObjectName("PlayLinkServerDock");
	g_dock->setMinimumWidth(230);
	auto *layout = new QVBoxLayout(g_dock);
	auto *title = new QLabel(QStringLiteral("PlayLink Server"), g_dock);
	auto *instruction = new QLabel(
		QStringLiteral("لإضافة مدخل بث مستقل:\nافتح قائمة المصادر (+) واختر PlayLink SRT.\nسيتم تحميل إعدادات الاستقبال تلقائيًا دون عرض عنوان الخادم أو بيانات الاتصال."),
		g_dock);
	instruction->setWordWrap(true);
	layout->addWidget(title);
	layout->addWidget(instruction);
	layout->addStretch();
	obs_frontend_add_dock_by_id("playlink_server_dock", "PlayLink Server", g_dock);
}

bool obs_module_load(void)
{
	register_playlink_source();
	obs_frontend_add_event_callback(
		[](enum obs_frontend_event event, void *) {
			if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING)
				build_dock();
		},
		nullptr);
	build_dock();
	blog(LOG_INFO, "[PlayLink] Independent SRT source and dock loaded.");
	return true;
}

void obs_module_unload(void)
{
	g_dock = nullptr;
	blog(LOG_INFO, "[PlayLink] Module unloaded.");
}
