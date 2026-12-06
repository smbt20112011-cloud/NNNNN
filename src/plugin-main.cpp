/*
 * PlayLink SRT - OBS Studio source plugin.
 *
 * The source is a thin wrapper around OBS's own Media Source (ffmpeg_source):
 *
 *  - Its properties page is the original Media Source page. The server link
 *    is shown locked as "PlayLink Server"; every server detail (ip, port,
 *    key, latency) is read from config.json and never stored in the scene.
 *  - Latency comes ONLY from config.json ("latency_ms", 20..8000). There is
 *    no default value in the code: a missing or invalid value is an error.
 *  - Audio of the internal receiver is forwarded to this source so that it
 *    appears in the Audio Mixer (volume, mute, tracks, monitoring, offset).
 *
 * config.json (in the plugin's data folder):
 *   {
 *     "ip": "1.2.3.4",
 *     "port": "4001",
 *     "key": "stream-id",
 *     "latency_ms": 1000,
 *     "ffmpeg_options": ""          (optional)
 *   }
 */

#include <obs-module.h>
#include <obs-frontend-api.h>

#include <QByteArray>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMainWindow>
#include <QString>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <QWidget>

#include <chrono>
#include <initializer_list>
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
static constexpr const char *DOCK_ID = "playlink_server_dock";

static QWidget *g_dock = nullptr;

/* ------------------------------------------------------------------ */
/* Server configuration (config.json)                                  */
/* ------------------------------------------------------------------ */

struct Config {
	QString ip;
	QString port;
	QString key;
	QString ffmpeg_options;
	int latency_ms = 0; // must come from config.json
};

static bool read_config(Config &config)
{
	char *path = obs_module_file("config.json");
	if (!path) {
		blog(LOG_ERROR, "[PlayLink] config.json was not found.");
		return false;
	}

	QFile file(QString::fromUtf8(path));
	bfree(path);
	if (!file.open(QIODevice::ReadOnly)) {
		blog(LOG_ERROR, "[PlayLink] config.json could not be opened.");
		return false;
	}

	QJsonParseError error{};
	const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
	if (error.error != QJsonParseError::NoError || !document.isObject()) {
		blog(LOG_ERROR, "[PlayLink] config.json is not a valid JSON object.");
		return false;
	}

	const QJsonObject object = document.object();
	config.ip = object.value("ip").toString().trimmed();
	config.port = object.value("port").toString().trimmed();
	config.key = object.value("key").toString().trimmed();
	config.ffmpeg_options = object.value("ffmpeg_options").toString().trimmed();
	config.latency_ms = object.value("latency_ms").toInt(0);

	bool port_ok = false;
	const int port = config.port.toInt(&port_ok);

	if (config.ip.isEmpty() || !port_ok || port <= 0 || port > 65535 || config.key.isEmpty()) {
		blog(LOG_ERROR, "[PlayLink] config.json needs valid ip, port and key.");
		return false;
	}
	if (config.latency_ms < 20 || config.latency_ms > 8000) {
		blog(LOG_ERROR,
		     "[PlayLink] latency_ms in config.json is missing or out of range (%d). It must be 20..8000.",
		     config.latency_ms);
		return false;
	}
	return true;
}

static QByteArray make_srt_url(const Config &config)
{
	QUrl url;
	url.setScheme("srt");
	url.setHost(config.ip);
	url.setPort(config.port.toInt());

	QUrlQuery query;
	query.addQueryItem("mode", "caller");
	// FFmpeg's libsrt expects the latency option in microseconds.
	query.addQueryItem("latency", QString::number(config.latency_ms * 1000));
	query.addQueryItem("streamid", config.key);
	url.setQuery(query);
	return url.toString(QUrl::FullyEncoded).toUtf8();
}

/* ------------------------------------------------------------------ */
/* Source                                                              */
/* ------------------------------------------------------------------ */

struct PlayLinkSource {
	obs_source_t *self = nullptr;

	// Guards `receiver` and `signature`. It is only ever held for a pointer
	// copy or swap, never while calling into other OBS sources.
	std::mutex lock;
	obs_source_t *receiver = nullptr; // private OBS Media Source
	QByteArray signature;             // effective receiver settings
};

static obs_source_t *current_receiver(PlayLinkSource *context)
{
	std::lock_guard<std::mutex> guard(context->lock);
	return context->receiver;
}

static void playlink_get_defaults(obs_data_t *settings)
{
	// "input" is display-only text shown (locked) in place of the server
	// link. The real SRT address is built from config.json.
	obs_data_set_default_string(settings, "input", "PlayLink Server");
	obs_data_set_default_string(settings, "input_format", "mpegts");
	obs_data_set_default_int(settings, "buffering_mb", 2);
	obs_data_set_default_int(settings, "reconnect_delay_sec", 2);
	obs_data_set_default_bool(settings, "restart_on_activate", true);
	obs_data_set_default_bool(settings, "hw_decode", false);
	obs_data_set_default_bool(settings, "clear_on_media_end", false);
	obs_data_set_default_bool(settings, "close_when_inactive", false);
	obs_data_set_default_int(settings, "color_range", 0);
	obs_data_set_default_bool(settings, "linear_alpha", false);
	obs_data_set_default_bool(settings, "seekable", false);
	obs_data_set_default_string(settings, "ffmpeg_options", "");
}

static obs_properties_t *playlink_get_properties(void *)
{
	// Same page as OBS's own Media Source (labels, language, tooltips).
	obs_properties_t *properties = obs_get_source_properties("ffmpeg_source");
	if (!properties)
		return obs_properties_create();

	// Local-file options make no sense for a server stream.
	for (const char *name : {"is_local_file", "local_file", "looping", "speed_percent"}) {
		if (obs_property_t *property = obs_properties_get(properties, name))
			obs_property_set_visible(property, false);
	}

	// The link stays in place but is locked.
	if (obs_property_t *input = obs_properties_get(properties, "input"))
		obs_property_set_enabled(input, false);

	return properties;
}

// Settings of the internal Media Source: the user's choices from the
// properties page plus the hidden server details from config.json.
static obs_data_t *make_receiver_settings(obs_data_t *settings, const Config &config)
{
	const QByteArray url = make_srt_url(config);

	QByteArray options = config.ffmpeg_options.toUtf8();
	const QByteArray extra = QByteArray(obs_data_get_string(settings, "ffmpeg_options")).trimmed();
	if (!extra.isEmpty()) {
		if (!options.isEmpty())
			options += ' ';
		options += extra;
	}

	const char *format = obs_data_get_string(settings, "input_format");
	const int buffering = (int)obs_data_get_int(settings, "buffering_mb");
	const int reconnect = (int)obs_data_get_int(settings, "reconnect_delay_sec");

	obs_data_t *child = obs_data_create();
	obs_data_set_bool(child, "is_local_file", false);
	obs_data_set_string(child, "input", url.constData());
	obs_data_set_string(child, "input_format", (format && *format) ? format : "mpegts");
	obs_data_set_string(child, "ffmpeg_options", options.constData());
	obs_data_set_int(child, "buffering_mb", buffering > 0 ? buffering : 2);
	obs_data_set_int(child, "reconnect_delay_sec", reconnect > 0 ? reconnect : 2);
	obs_data_set_int(child, "speed_percent", 100);
	obs_data_set_bool(child, "restart_on_activate", obs_data_get_bool(settings, "restart_on_activate"));
	obs_data_set_bool(child, "hw_decode", obs_data_get_bool(settings, "hw_decode"));
	obs_data_set_bool(child, "clear_on_media_end", obs_data_get_bool(settings, "clear_on_media_end"));
	obs_data_set_bool(child, "close_when_inactive", obs_data_get_bool(settings, "close_when_inactive"));
	obs_data_set_int(child, "color_range", obs_data_get_int(settings, "color_range"));
	obs_data_set_bool(child, "linear_alpha", obs_data_get_bool(settings, "linear_alpha"));
	obs_data_set_bool(child, "seekable", obs_data_get_bool(settings, "seekable"));
	return child;
}

/*
 * Audio path: the internal receiver decodes the stream and its audio is
 * forwarded here, so this source shows up in the Audio Mixer. The capture
 * callback runs on OBS's audio thread (blocks of 1024 frames) and does no
 * locking.
 */
static void playlink_forward_audio(void *param, obs_source_t *, const struct audio_data *audio,
				   bool)
{
	auto *context = static_cast<PlayLinkSource *>(param);
	if (!context || !audio || audio->frames == 0 || !audio->data[0])
		return;

	struct obs_audio_info info {};
	if (!obs_get_audio_info(&info))
		return;

	struct obs_source_audio out {};
	const size_t channels = get_audio_channels(info.speakers);
	for (size_t i = 0; i < channels && i < MAX_AV_PLANES; ++i)
		out.data[i] = audio->data[i];
	out.frames = audio->frames;
	out.speakers = info.speakers;
	out.format = AUDIO_FORMAT_FLOAT_PLANAR;
	out.samples_per_sec = info.samples_per_sec;
	out.timestamp = audio->timestamp;

	obs_source_output_audio(context->self, &out);
}

static void detach_receiver(PlayLinkSource *context)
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

	// After this call the audio callback can no longer touch the context.
	obs_source_remove_audio_capture_callback(old, playlink_forward_audio, context);
	obs_source_remove_active_child(context->self, old);

	// Destroying an FFmpeg source joins its decode thread, which can block
	// for a long time while an SRT connection attempt is in progress. That
	// must never happen on the UI or graphics thread, so the final release
	// is done on a worker thread, after a short grace period that lets the
	// render threads finish with the pointer.
	std::thread([old]() {
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		obs_source_release(old);
	}).detach();
}

static void apply_settings(PlayLinkSource *context, obs_data_t *settings)
{
	Config config;
	if (!read_config(config))
		return; // keep whatever is running; the reason is in the log

	obs_data_t *child = make_receiver_settings(settings, config);
	const QByteArray signature(obs_data_get_json(child));

	{
		// Keep the running connection when nothing effective changed.
		std::lock_guard<std::mutex> guard(context->lock);
		if (context->receiver && context->signature == signature) {
			obs_data_release(child);
			return;
		}
	}

	// Release the old receiver BEFORE creating the new one so that two SRT
	// sessions with the same stream id are never open at the same time.
	detach_receiver(context);

	obs_source_t *receiver = obs_source_create_private("ffmpeg_source", INTERNAL_NAME, child);
	obs_data_release(child);
	if (!receiver) {
		blog(LOG_ERROR, "[PlayLink] Could not create the internal Media Source.");
		return;
	}

	// Its own audio must not reach the mix twice: it is forwarded instead.
	obs_source_set_audio_mixers(receiver, 0);
	obs_source_add_audio_capture_callback(receiver, playlink_forward_audio, context);

	if (!obs_source_add_active_child(context->self, receiver)) {
		obs_source_remove_audio_capture_callback(receiver, playlink_forward_audio, context);
		obs_source_release(receiver);
		blog(LOG_ERROR, "[PlayLink] Could not activate the internal Media Source.");
		return;
	}

	std::lock_guard<std::mutex> guard(context->lock);
	context->receiver = receiver;
	context->signature = signature;
}

static void *playlink_create(obs_data_t *settings, obs_source_t *source)
{
	auto *context = new PlayLinkSource;
	context->self = source;
	// OBS does not call update() after create(), so apply the settings here.
	// A bad config.json is logged; the source still exists (empty) so that
	// it can be fixed and the properties re-applied without removing it.
	apply_settings(context, settings);
	return context;
}

static void playlink_update(void *data, obs_data_t *settings)
{
	if (auto *context = static_cast<PlayLinkSource *>(data))
		apply_settings(context, settings);
}

static void playlink_destroy(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context)
		return;
	detach_receiver(context);
	delete context;
}

static const char *playlink_get_name(void *)
{
	return SOURCE_NAME;
}

static uint32_t playlink_width(void *data)
{
	obs_source_t *receiver = current_receiver(static_cast<PlayLinkSource *>(data));
	return receiver ? obs_source_get_width(receiver) : 0;
}

static uint32_t playlink_height(void *data)
{
	obs_source_t *receiver = current_receiver(static_cast<PlayLinkSource *>(data));
	return receiver ? obs_source_get_height(receiver) : 0;
}

static void playlink_video_render(void *data, gs_effect_t *)
{
	// The lock is NOT held while rendering. The receiver is released only
	// after a grace period (see detach_receiver), so the pointer stays valid.
	if (obs_source_t *receiver = current_receiver(static_cast<PlayLinkSource *>(data)))
		obs_source_video_render(receiver);
}

static void playlink_enum_active_sources(void *data, obs_source_enum_proc_t callback, void *param)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context)
		return;
	if (obs_source_t *receiver = current_receiver(context))
		callback(context->self, receiver, param);
}

static void register_playlink_source()
{
	static obs_source_info info = {};
	info.id = SOURCE_ID;
	info.type = OBS_SOURCE_TYPE_INPUT;
	// VIDEO | AUDIO: shows up in the Audio Mixer with volume, mute, tracks,
	// monitoring and sync offset. DO_NOT_DUPLICATE avoids a second SRT
	// session with the same stream id when a scene is duplicated.
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE;
	info.get_name = playlink_get_name;
	info.create = playlink_create;
	info.destroy = playlink_destroy;
	info.update = playlink_update;
	info.get_defaults = playlink_get_defaults;
	info.get_properties = playlink_get_properties;
	info.get_width = playlink_width;
	info.get_height = playlink_height;
	info.video_render = playlink_video_render;
	info.enum_active_sources = playlink_enum_active_sources;
	info.icon_type = OBS_ICON_TYPE_MEDIA;
	obs_register_source(&info);
}

/* ------------------------------------------------------------------ */
/* Dock                                                                */
/* ------------------------------------------------------------------ */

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
	obs_frontend_add_dock_by_id(DOCK_ID, "PlayLink Server", g_dock);
}

static void on_frontend_event(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING)
		build_dock();
}

bool obs_module_load(void)
{
	register_playlink_source();
	obs_frontend_add_event_callback(on_frontend_event, nullptr);
	build_dock();
	blog(LOG_INFO, "[PlayLink] PlayLink SRT source loaded.");
	return true;
}

void obs_module_unload(void)
{
	g_dock = nullptr;
}
