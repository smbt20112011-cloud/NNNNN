#include <obs-module.h>
#include <obs.h>
#include <obs-frontend-api.h>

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

#include <cstring>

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

static QWidget *g_dock = nullptr;

struct PlayLinkConfig {
	QString ip;
	QString port;
	QString key;
	int latency = 2850;
	bool valid = false;
};

struct PlayLinkSource {
	obs_source_t *source = nullptr;
	obs_source_t *receiver = nullptr;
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
	config.latency = object.value("latency_ms").toInt(2850);

	bool port_ok = false;
	const int port_number = config.port.toInt(&port_ok);
	config.valid = !config.ip.isEmpty() && port_ok && port_number > 0 &&
		       port_number <= 65535 && !config.key.isEmpty() &&
		       config.latency >= 20 && config.latency <= 8000;
	return config;
}

static QString make_default_srt_url()
{
	const PlayLinkConfig config = read_config();
	if (!config.valid)
		return QString();

	QUrl url;
	url.setScheme("srt");
	url.setHost(config.ip);
	url.setPort(config.port.toInt());

	QUrlQuery query;
	query.addQueryItem("mode", "caller");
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
	obs_data_set_string(settings, "connection_profile", "playlink_server");
	obs_data_set_string(settings, "input_format", "mpegts");
	obs_data_set_int(settings, "buffering_mb", 2);
	obs_data_set_int(settings, "reconnect_delay_sec", 2);
	obs_data_set_bool(settings, "restart_on_activate", true);
	obs_data_set_bool(settings, "hw_decode", false);
	obs_data_set_bool(settings, "close_when_inactive", false);
}

static obs_properties_t *playlink_get_properties(void *)
{
	obs_properties_t *properties = obs_properties_create();
	obs_property_t *profile = obs_properties_add_list(
		properties, "connection_profile", "Connection profile",
		OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(profile, "PlayLink Server", "playlink_server");
	return properties;
}

static obs_source_t *create_internal_receiver(obs_source_t *parent, obs_data_t *settings)
{
	if (!obs_source_get_display_name("ffmpeg_source")) {
		blog(LOG_ERROR, "[PlayLink] OBS FFmpeg Media Source is unavailable.");
		return nullptr;
	}

	const char *profile = obs_data_get_string(settings, "connection_profile");
	if (!profile || strcmp(profile, "playlink_server") != 0) {
		blog(LOG_ERROR, "[PlayLink] Select the PlayLink Server connection profile.");
		return nullptr;
	}

	const QString srt_url = make_default_srt_url();
	if (srt_url.isEmpty()) {
		blog(LOG_ERROR, "[PlayLink] PlayLink Server configuration is missing or invalid.");
		return nullptr;
	}

	const QByteArray input = srt_url.toUtf8();
	obs_data_t *child_settings = obs_data_create();
	obs_data_set_string(child_settings, "input", input.constData());
const char *input_format = obs_data_get_string(settings, "input_format");
	obs_data_set_string(child_settings, "input_format",
			    input_format && *input_format ? input_format : "mpegts");
	obs_data_set_bool(child_settings, "is_local_file", false);
	obs_data_set_bool(child_settings, "restart_on_activate",
			  obs_data_get_bool(settings, "restart_on_activate"));
	obs_data_set_bool(child_settings, "hw_decode", obs_data_get_bool(settings, "hw_decode"));
	obs_data_set_bool(child_settings, "clear_on_media_end", false);
	obs_data_set_bool(child_settings, "close_when_inactive", false);
	obs_data_set_int(child_settings, "speed_percent", 100);
	const int reconnect_delay = (int)obs_data_get_int(settings, "reconnect_delay_sec");
	const int buffering = (int)obs_data_get_int(settings, "buffering_mb");
	obs_data_set_int(child_settings, "reconnect_delay_sec",
			 reconnect_delay > 0 ? reconnect_delay : 2);
	obs_data_set_int(child_settings, "buffering_mb", buffering > 0 ? buffering : 2);

	obs_source_t *receiver =
		obs_source_create_private("ffmpeg_source", INTERNAL_NAME, child_settings);
	obs_data_release(child_settings);
	UNUSED_PARAMETER(parent);
	return receiver;
}

static void playlink_remove_child(PlayLinkSource *context)
{
	if (!context || !context->receiver)
		return;
	obs_source_remove_active_child(context->source, context->receiver);
	obs_source_release(context->receiver);
	context->receiver = nullptr;
}

static void *playlink_create(obs_data_t *settings, obs_source_t *source)
{
	auto *context = new PlayLinkSource;
	context->source = source;
	context->receiver = create_internal_receiver(source, settings);
	if (!context->receiver) {
		delete context;
		return nullptr;
	}

	if (!obs_source_add_active_child(source, context->receiver)) {
		obs_source_release(context->receiver);
		delete context;
		blog(LOG_ERROR, "[PlayLink] Could not activate the internal FFmpeg receiver.");
		return nullptr;
	}

	obs_source_set_audio_active(source, true);
	blog(LOG_INFO, "[PlayLink] Independent PlayLink SRT input created.");
	return context;
}

static void playlink_update(void *data, obs_data_t *settings)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context)
		return;

	obs_source_t *replacement = create_internal_receiver(context->source, settings);
	if (!replacement)
		return;

	if (!obs_source_add_active_child(context->source, replacement)) {
		obs_source_release(replacement);
		blog(LOG_ERROR, "[PlayLink] Could not activate updated FFmpeg receiver.");
		return;
	}

	playlink_remove_child(context);
	context->receiver = replacement;
	blog(LOG_INFO, "[PlayLink] SRT receiver settings updated.");
}

static void playlink_destroy(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context)
		return;
	playlink_remove_child(context);
	delete context;
	blog(LOG_INFO, "[PlayLink] Independent SRT input destroyed.");
}

static uint32_t playlink_width(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	return context && context->receiver ? obs_source_get_width(context->receiver) : 0;
}

static uint32_t playlink_height(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	return context && context->receiver ? obs_source_get_height(context->receiver) : 0;
}

static void playlink_video_render(void *data, gs_effect_t *)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (context && context->receiver)
		obs_source_video_render(context->receiver);
}

static void playlink_enum_active_sources(void *data, obs_source_enum_proc_t callback,
					 void *param)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (context && context->receiver)
		callback(context->source, context->receiver, param);
}

static bool playlink_audio_render(void *data, uint64_t *ts_out,
				  struct obs_source_audio_mix *audio_output,
				  uint32_t mixers, size_t channels, size_t sample_rate)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context || !context->receiver)
		return false;

	obs_source_t *receiver = context->receiver;
	if (obs_source_audio_pending(receiver))
		return false;

	const uint64_t timestamp = obs_source_get_audio_timestamp(receiver);
	if (!timestamp)
		return false;

	struct obs_source_audio_mix child_audio {};
	obs_source_get_audio_mix(receiver, &child_audio);

	// Follow OBS scene mixing semantics: align the child block to its
	// timestamp and ADD samples into the composite output (never overwrite).
	for (size_t mix = 0; mix < MAX_AUDIO_MIXES; ++mix) {
		if ((mixers & (1U << mix)) == 0)
			continue;

		for (size_t channel = 0; channel < channels; ++channel) {
			float *output = audio_output->output[mix].data[channel];
			float *input = child_audio.output[mix].data[channel];
			if (!output || !input)
				continue;

			for (size_t frame = 0; frame < AUDIO_OUTPUT_FRAMES; ++frame)
				output[frame] += input[frame];
		}
	}

	*ts_out = timestamp;
	UNUSED_PARAMETER(sample_rate);
	return true;
}

static void playlink_media_play_pause(void *data, bool pause)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (context && context->receiver)
		obs_source_media_play_pause(context->receiver, pause);
}

static void playlink_media_restart(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (context && context->receiver)
		obs_source_media_restart(context->receiver);
}

static void playlink_media_stop(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (context && context->receiver)
		obs_source_media_stop(context->receiver);
}

static int64_t playlink_media_get_duration(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	return context && context->receiver ? obs_source_media_get_duration(context->receiver) : 0;
}

static int64_t playlink_media_get_time(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	return context && context->receiver ? obs_source_media_get_time(context->receiver) : 0;
}

static void playlink_media_set_time(void *data, int64_t milliseconds)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (context && context->receiver)
		obs_source_media_set_time(context->receiver, milliseconds);
}

static enum obs_media_state playlink_media_get_state(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	return context && context->receiver ? obs_source_media_get_state(context->receiver)
					    : OBS_MEDIA_STATE_NONE;
}

static void register_playlink_source()
{
	static obs_source_info info = {};
	info.id = SOURCE_ID;
	info.type = OBS_SOURCE_TYPE_INPUT;
	// Composite sources render child audio through audio_render; OBS_SOURCE_AUDIO
	// must not be combined with OBS_SOURCE_COMPOSITE.
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_COMPOSITE |
			    OBS_SOURCE_CONTROLLABLE_MEDIA;
	info.get_name = playlink_get_name;
	info.create = playlink_create;
	info.destroy = playlink_destroy;
	info.get_defaults = playlink_get_defaults;
	info.get_properties = playlink_get_properties;
	info.update = playlink_update;
	info.get_width = playlink_width;
	info.get_height = playlink_height;
	info.video_render = playlink_video_render;
	info.audio_render = playlink_audio_render;
	info.enum_active_sources = playlink_enum_active_sources;
	info.media_play_pause = playlink_media_play_pause;
	info.media_restart = playlink_media_restart;
	info.media_stop = playlink_media_stop;
	info.media_get_duration = playlink_media_get_duration;
	info.media_get_time = playlink_media_get_time;
	info.media_set_time = playlink_media_set_time;
	info.media_get_state = playlink_media_get_state;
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
