#include <obs-module.h>
#include <obs.h>
#include <obs-frontend-api.h>

#include <QByteArray>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QAbstractItemView>
#include <QContextMenuEvent>
#include <QMouseEvent>
#include <QEvent>
#include <QMainWindow>
#include <QPushButton>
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
	return "Private SRT receiver controlled from the PlayLink dock";
}

static constexpr const char *SOURCE_ID = "nnnnn_srt_feed";
static constexpr const char *SOURCE_NAME = "NNNNN SRT Caller Feed";

static QWidget *g_dock = nullptr;
static QObject *g_sources_filter = nullptr;

// Protect only the PlayLink media row. OBS delivers row mouse events to
// QAbstractItemView::viewport(), not necessarily to the view itself.
class PlayLinkSourcesProtectionFilter final : public QObject {
	bool isPlayLinkRow(QAbstractItemView *view, const QPoint &position) const
	{
		if (!view)
			return false;
		const QModelIndex index = view->indexAt(position);
		return index.isValid() &&
		       index.data(Qt::DisplayRole).toString() == QString::fromUtf8(SOURCE_NAME);
	}

	QAbstractItemView *sourceView(QObject *watched) const
	{
		auto *view = qobject_cast<QAbstractItemView *>(watched);
		if (view)
			return view;
		for (QObject *parent = watched ? watched->parent() : nullptr; parent;
		     parent = parent->parent()) {
			view = qobject_cast<QAbstractItemView *>(parent);
			if (view)
				return view;
		}
		return nullptr;
	}

	QPoint viewPosition(QObject *watched, QAbstractItemView *view,
			    const QPoint &position) const
	{
		if (watched == view->viewport())
			return position;
		return view->viewport()->mapFrom(view, position);
	}

protected:
	bool eventFilter(QObject *watched, QEvent *event) override
	{
		if (event->type() != QEvent::MouseButtonDblClick &&
		    event->type() != QEvent::ContextMenu)
			return QObject::eventFilter(watched, event);

		auto *view = sourceView(watched);
		if (!view)
			return QObject::eventFilter(watched, event);

		QPoint position;
		if (event->type() == QEvent::MouseButtonDblClick) {
			auto *mouse = static_cast<QMouseEvent *>(event);
			if (mouse->button() != Qt::LeftButton)
				return QObject::eventFilter(watched, event);
			position = mouse->position().toPoint();
		} else {
			auto *context = static_cast<QContextMenuEvent *>(event);
			position = context->pos();
		}

		if (isPlayLinkRow(view, viewPosition(watched, view, position))) {
			event->accept();
			blog(LOG_INFO, "[PlayLink] Properties access blocked for receiver source.");
			return true;
		}
		return QObject::eventFilter(watched, event);
	}
};

static void install_sources_double_click_filter()
{
	auto *window = static_cast<QWidget *>(obs_frontend_get_main_window());
	if (!window || g_sources_filter)
		return;

	auto *sources = window->findChild<QAbstractItemView *>(QStringLiteral("sources"));
	if (!sources) {
		blog(LOG_WARNING, "[PlayLink] OBS Sources item view was not found; protection was not installed.");
		return;
	}

	auto *filter = new PlayLinkSourcesProtectionFilter();
	filter->setParent(window);
	sources->installEventFilter(filter);
	sources->viewport()->installEventFilter(filter);
	g_sources_filter = filter;
	blog(LOG_INFO, "[PlayLink] Double-click and context-menu protection installed on OBS Sources view.");
}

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

static QString make_srt_url(const PlayLinkConfig &config)
{
	QUrl url;
	url.setScheme("srt");
	url.setHost(config.ip);
	url.setPort(config.port.toInt());

	QUrlQuery query;
	// Match the working OBS FFmpeg Media Source SRT caller URL.
	query.addQueryItem("mode", "caller");
	query.addQueryItem("latency", QString::number(config.latency * 1000));
	query.addQueryItem("streamid", config.key);
	url.setQuery(query);
	return url.toString(QUrl::FullyEncoded);
}

static obs_source_t *create_internal_receiver()
{
	// Use OBS Studio's built-in FFmpeg Media Source. VLC is not required.
	if (!obs_source_get_display_name("ffmpeg_source")) {
		blog(LOG_ERROR, "[PlayLink] OBS FFmpeg Media Source is unavailable.");
		return nullptr;
	}

	const PlayLinkConfig config = read_config();
	if (!config.valid) {
		blog(LOG_ERROR, "[PlayLink] Receiver configuration is missing or invalid.");
		return nullptr;
	}

	const QByteArray url = make_srt_url(config).toUtf8();
	obs_data_t *settings = obs_data_create();
	obs_data_set_string(settings, "input", url.constData());
	obs_data_set_string(settings, "input_format", "mpegts");
	obs_data_set_bool(settings, "is_local_file", false);
	obs_data_set_bool(settings, "restart_on_activate", true);
	obs_data_set_bool(settings, "hw_decode", false);
	obs_data_set_bool(settings, "clear_on_media_end", false);
	obs_data_set_bool(settings, "close_when_inactive", false);
	obs_data_set_int(settings, "speed_percent", 100);
	obs_data_set_int(settings, "reconnect_delay_sec", 2);
	obs_data_set_int(settings, "buffering_mb", 2);

	obs_source_t *receiver =
		obs_source_create("ffmpeg_source", SOURCE_NAME, settings, nullptr);
	obs_data_release(settings);
	return receiver;
}

static const char *playlink_get_name(void *)
{
	return SOURCE_NAME;
}

static void *playlink_create(obs_data_t *, obs_source_t *source)
{
	auto *context = new PlayLinkSource;
	context->source = source;
	context->receiver = create_internal_receiver();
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
	blog(LOG_INFO, "[PlayLink] Hidden FFmpeg media receiver started.");
	return context;
}

static void playlink_destroy(void *data)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context)
		return;
	if (context->receiver) {
		obs_source_remove_active_child(context->source, context->receiver);
		obs_source_release(context->receiver);
	}
	delete context;
	blog(LOG_INFO, "[PlayLink] Media source stopped.");
}

// FFmpeg Media Source emits asynchronous frames. Forward those frames through
// OBS's async-video API; it has no synchronous video_render callback.
static void playlink_video_tick(void *data, float)
{
	auto *context = static_cast<PlayLinkSource *>(data);
	if (!context || !context->receiver)
		return;

	obs_source_frame *frame = obs_source_get_frame(context->receiver);
	if (!frame)
		return;

	obs_source_output_video(context->source, frame);
	obs_source_release_frame(context->receiver, frame);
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
	if (!context || !context->receiver || obs_source_audio_pending(context->receiver))
		return false;

	const uint64_t timestamp = obs_source_get_audio_timestamp(context->receiver);
	if (!timestamp)
		return false;

	struct obs_source_audio_mix child_audio {};
	obs_source_get_audio_mix(context->receiver, &child_audio);
	for (size_t mix = 0; mix < MAX_AUDIO_MIXES; ++mix) {
		if ((mixers & (1U << mix)) == 0)
			continue;
		for (size_t channel = 0; channel < channels; ++channel) {
			float *output = audio_output->output[mix].data[channel];
			float *input = child_audio.output[mix].data[channel];
			if (output && input)
				std::memcpy(output, input, AUDIO_OUTPUT_FRAMES * sizeof(float));
		}
	}
	*ts_out = timestamp;
	UNUSED_PARAMETER(sample_rate);
	return true;
}

// Expose OBS media controls on the wrapper while keeping the FFmpeg
// receiver private. This makes PlayLink a controllable Media input, not
// merely a source that borrows the Media icon.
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
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_COMPOSITE |
			    OBS_SOURCE_CONTROLLABLE_MEDIA | OBS_SOURCE_CAP_DONT_SHOW_PROPERTIES;
	info.get_name = playlink_get_name;
	info.create = playlink_create;
	info.destroy = playlink_destroy;
	info.video_tick = playlink_video_tick;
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
}

static bool start_receiver()
{
	obs_source_t *existing = obs_get_source_by_name(SOURCE_NAME);
	if (existing) {
		obs_source_release(existing);
		blog(LOG_WARNING, "[PlayLink] Media source already exists.");
		return false;
	}

	obs_source_t *current = obs_frontend_get_current_scene();
	if (!current) {
		blog(LOG_ERROR, "[PlayLink] No active OBS scene.");
		return false;
	}

	if (!obs_source_get_display_name("ffmpeg_source")) {
		obs_source_release(current);
		blog(LOG_ERROR, "[PlayLink] OBS FFmpeg Media Source is unavailable.");
		return false;
	}

	obs_source_t *source = create_internal_receiver();
	if (!source) {
		obs_source_release(current);
		blog(LOG_ERROR, "[PlayLink] Could not create the FFmpeg Media Source.");
		return false;
	}

	obs_scene_t *scene = obs_scene_from_source(current);
	obs_sceneitem_t *item = scene ? obs_scene_add(scene, source) : nullptr;
	obs_source_release(source);
	obs_source_release(current);
	if (!item) {
		blog(LOG_ERROR, "[PlayLink] Could not add FFmpeg Media Source to current scene.");
		return false;
	}

	blog(LOG_INFO, "[PlayLink] Native FFmpeg Media Source added to Sources.");
	return true;
}
static void stop_receiver()
{
	obs_source_t *source = obs_get_source_by_name(SOURCE_NAME);
	if (!source) {
		blog(LOG_INFO, "[PlayLink] No active receiver to stop.");
		return;
	}
	obs_source_remove(source);
	obs_source_release(source);
	blog(LOG_INFO, "[PlayLink] Receiver source removed.");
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
	auto *start = new QPushButton(QStringLiteral("استقبال البث"), g_dock);
	auto *stop = new QPushButton(QStringLiteral("إيقاف البث"), g_dock);
	auto *status = new QLabel(QStringLiteral("الحالة: جاهز"), g_dock);
	status->setAlignment(Qt::AlignCenter);
	layout->addWidget(start);
	layout->addWidget(stop);
	layout->addWidget(status);
	layout->addStretch();

	QObject::connect(start, &QPushButton::clicked, [status]() {
		const bool ok = start_receiver();
		status->setText(ok ? QStringLiteral("الحالة: يتم استقبال البث")
				   : QStringLiteral("الحالة: تعذر بدء الاستقبال"));
	});
	QObject::connect(stop, &QPushButton::clicked, [status]() {
		stop_receiver();
		status->setText(QStringLiteral("الحالة: متوقف"));
	});

	obs_frontend_add_dock_by_id("playlink_server_dock", "PlayLink Server", g_dock);
}

bool obs_module_load(void)
{
	obs_frontend_add_event_callback(
		[](enum obs_frontend_event event, void *) {
			if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
				build_dock();
				install_sources_double_click_filter();
			}
		},
		nullptr);
	build_dock();
	install_sources_double_click_filter();
	blog(LOG_INFO, "[PlayLink] Dock controls, native FFmpeg Media Source, and targeted double-click protection registered.");
	return true;
}

void obs_module_unload(void)
{
	stop_receiver();
	g_dock = nullptr;
	blog(LOG_INFO, "[PlayLink] Module unloaded.");
}
