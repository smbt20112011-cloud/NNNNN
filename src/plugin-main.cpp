#include <obs-module.h>
#include <obs-frontend-api.h>

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QString>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <QWidget>

#include <cstring>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("NNNNN", "en-US")

MODULE_EXPORT const char *obs_module_name(void)
{
 return "NNNNN SRT Caller";
}

MODULE_EXPORT const char *obs_module_description(void)
{
 return "Custom SRT receiver source and controls";
}

static constexpr const char *SRT_SOURCE_ID = "nnnnn_srt_feed";
static constexpr const char *SRT_SOURCE_NAME = "PlayLink Server";
static QWidget *g_dock = nullptr;

struct ConnectionConfig {
 QString ip;
 QString port;
 QString key;
 int latencyMs = 2850;
 bool valid = false;
};

struct SrtSourceData {
 obs_source_t *parent = nullptr;
 obs_source_t *decoder = nullptr;
};

static ConnectionConfig load_connection_config()
{
 ConnectionConfig config;
 char *configPath = obs_module_file("config.json");
 if (!configPath) {
  blog(LOG_ERROR, "[NNNNN] Could not resolve config.json path.");
  return config;
 }

 QFile file(QString::fromUtf8(configPath));
 bfree(configPath);
 if (!file.open(QIODevice::ReadOnly)) {
  blog(LOG_ERROR, "[NNNNN] Could not open config.json.");
  return config;
 }

 QJsonParseError parseError{};
 const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
 if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
  blog(LOG_ERROR, "[NNNNN] config.json is invalid: %s", qPrintable(parseError.errorString()));
  return config;
 }

 const QJsonObject object = document.object();
 config.ip = object.value(QStringLiteral("ip")).toString().trimmed();
 config.port = object.value(QStringLiteral("port")).toString().trimmed();
 config.key = object.value(QStringLiteral("key")).toString().trimmed();
 config.latencyMs = object.value(QStringLiteral("latency_ms")).toInt(2850);

 bool portOk = false;
 const int portNumber = config.port.toInt(&portOk);
 config.valid = !config.ip.isEmpty() && portOk && portNumber >= 1 &&
  portNumber <= 65535 && !config.key.isEmpty() &&
  config.latencyMs >= 20 && config.latencyMs <= 8000;

 if (!config.valid)
  blog(LOG_ERROR, "[NNNNN] config.json requires ip, port, key and latency_ms.");
 else
  blog(LOG_INFO, "[NNNNN] Connection configuration loaded successfully.");

 return config;
}

static bool build_caller_url(const ConnectionConfig &config, QString &result)
{
 if (!config.valid)
  return false;

 QUrl url;
 url.setScheme(QStringLiteral("srt"));
 url.setHost(config.ip);
 url.setPort(config.port.toInt());
 QUrlQuery query;
 // Keep the exact minimal SRT URL form that was previously verified with this server.
 query.addQueryItem(QStringLiteral("streamid"), config.key);
 url.setQuery(query);
 result = url.toString(QUrl::FullyEncoded);
 return true;
}

static const char *srt_source_get_name(void *)
{
 return SRT_SOURCE_NAME;
}

static obs_properties_t *srt_source_get_properties(void *)
{
 // Display a read-only URL alias. The real SRT address remains private.
 obs_properties_t *properties = obs_properties_create();
 obs_property_t *urlProperty =
  obs_properties_add_text(properties, "url", "URL: PlayLink Server", OBS_TEXT_INFO);
 if (urlProperty)
  obs_property_set_enabled(urlProperty, false);
 return properties;
}

static void srt_source_apply_connection(SrtSourceData *data, bool active)
{
 if (!data || !data->decoder)
  return;

 QString callerUrl;
 if (active) {
  const ConnectionConfig config = load_connection_config();
  if (!build_caller_url(config, callerUrl)) {
   blog(LOG_ERROR, "[NNNNN] Cannot start custom SRT source: invalid connection config.");
   active = false;
  }
 }

 obs_data_t *settings = obs_source_get_settings(data->decoder);
 obs_data_set_bool(settings, "is_local_file", false);
 obs_data_set_int(settings, "reconnect_delay_sec", 3);
 obs_data_set_string(settings, "input", active ? callerUrl.toUtf8().constData() : "");
 obs_source_update(data->decoder, settings);
 obs_data_release(settings);
}

static void *srt_source_create(obs_data_t *settings, obs_source_t *source)
{
 auto *data = new SrtSourceData;
 data->parent = source;
 obs_data_set_default_string(settings, "url", "PlayLink Server");

 obs_data_t *decoderSettings = obs_data_create();
 obs_data_set_bool(decoderSettings, "is_local_file", false);
 obs_data_set_bool(decoderSettings, "looping", false);
 obs_data_set_bool(decoderSettings, "clear_on_media_end", false);
 obs_data_set_bool(decoderSettings, "restart_on_activate", false);
 obs_data_set_bool(decoderSettings, "close_when_inactive", false);
 obs_data_set_bool(decoderSettings, "log_changes", true);
 obs_data_set_int(decoderSettings, "reconnect_delay_sec", 3);
 // Let FFmpeg probe the incoming transport stream format automatically.

 data->decoder = obs_source_create_private("ffmpeg_source", "NNNNN internal SRT decoder", decoderSettings);
 obs_data_release(decoderSettings);

 if (!data->decoder) {
  blog(LOG_ERROR, "[NNNNN] Could not create internal FFmpeg decoder.");
  delete data;
  return nullptr;
 }

 obs_source_add_active_child(source, data->decoder);
 srt_source_apply_connection(data, obs_data_get_bool(settings, "active"));
 return data;
}

static void srt_source_destroy(void *opaque)
{
 auto *data = static_cast<SrtSourceData *>(opaque);
 if (!data)
  return;

 if (data->parent && data->decoder)
  obs_source_remove_active_child(data->parent, data->decoder);
 if (data->decoder)
  obs_source_release(data->decoder);
 delete data;
}

static void srt_source_update(void *opaque, obs_data_t *settings)
{
 srt_source_apply_connection(static_cast<SrtSourceData *>(opaque), obs_data_get_bool(settings, "active"));
}

static void srt_source_video_render(void *opaque, gs_effect_t *)
{
 auto *data = static_cast<SrtSourceData *>(opaque);
 if (data && data->decoder)
  obs_source_video_render(data->decoder);
}

static uint32_t srt_source_get_width(void *opaque)
{
 auto *data = static_cast<SrtSourceData *>(opaque);
 return data && data->decoder ? obs_source_get_width(data->decoder) : 0;
}

static uint32_t srt_source_get_height(void *opaque)
{
 auto *data = static_cast<SrtSourceData *>(opaque);
 return data && data->decoder ? obs_source_get_height(data->decoder) : 0;
}

static bool srt_source_audio_render(void *opaque, uint64_t *tsOut,
 struct obs_source_audio_mix *audioOutput, uint32_t mixers, size_t channels, size_t sampleRate)
{
 (void)sampleRate;
 auto *data = static_cast<SrtSourceData *>(opaque);
 if (!data || !data->decoder)
  return false;

 const uint64_t timestamp = obs_source_get_audio_timestamp(data->decoder);
 if (!timestamp)
  return false;

 struct obs_source_audio_mix childAudio {};
 obs_source_get_audio_mix(data->decoder, &childAudio);

 for (size_t mix = 0; mix < MAX_AUDIO_MIXES; mix++) {
  if ((mixers & (1U << mix)) == 0)
   continue;
  for (size_t channel = 0; channel < channels; channel++) {
   if (audioOutput->output[mix].data[channel] && childAudio.output[mix].data[channel]) {
    std::memcpy(audioOutput->output[mix].data[channel],
     childAudio.output[mix].data[channel], AUDIO_OUTPUT_FRAMES * sizeof(float));
   }
  }
 }

 *tsOut = timestamp;
 return true;
}

static void srt_source_enum_active_sources(void *opaque, obs_source_enum_proc_t callback, void *param)
{
 auto *data = static_cast<SrtSourceData *>(opaque);
 if (data && data->decoder)
  callback(data->parent, data->decoder, param);
}

static obs_source_info srt_source_info{};

static obs_source_t *ensure_srt_source_exists(void)
{
 obs_source_t *source = obs_get_source_by_name(SRT_SOURCE_NAME);

 // Migrate the previous custom source name without creating a duplicate.
 if (!source) {
  source = obs_get_source_by_name("NNNNN SRT Caller Feed");
  if (source && strcmp(obs_source_get_id(source), SRT_SOURCE_ID) == 0)
   obs_source_set_name(source, SRT_SOURCE_NAME);
 }

 // Retire the old public FFmpeg source and remove its exposed connection URL.
 if (!source) {
  source = obs_get_source_by_name("NNNNN SRT Caller");
  if (source && strcmp(obs_source_get_id(source), SRT_SOURCE_ID) != 0) {
   obs_data_t *legacySettings = obs_source_get_settings(source);
   obs_data_set_string(legacySettings, "input", "");
   obs_source_update(source, legacySettings);
   obs_data_release(legacySettings);
   obs_source_set_name(source, "NNNNN Legacy SRT Decoder (inactive)");
   obs_source_release(source);
   source = nullptr;
  }
 }
 if (source)
  return source;

 obs_data_t *settings = obs_data_create();
 obs_data_set_bool(settings, "active", false);
 obs_data_set_default_string(settings, "url", "PlayLink Server");
 source = obs_source_create(SRT_SOURCE_ID, SRT_SOURCE_NAME, settings, nullptr);
 obs_data_release(settings);
 return source;
}

static bool add_source_to_current_scene(void)
{
 obs_source_t *source = ensure_srt_source_exists();
 if (!source)
  return false;

 bool added = false;
 obs_source_t *currentSceneSource = obs_frontend_get_current_scene();
 if (currentSceneSource) {
  obs_scene_t *scene = obs_scene_from_source(currentSceneSource);
  if (scene) {
   if (obs_scene_find_source(scene, SRT_SOURCE_NAME))
    added = true;
   else
    added = obs_scene_add(scene, source) != nullptr;
  }
  obs_source_release(currentSceneSource);
 }
 obs_source_release(source);
 return added;
}

static bool set_srt_source_active(bool active)
{
 obs_source_t *source = ensure_srt_source_exists();
 if (!source)
  return false;

 obs_data_t *settings = obs_source_get_settings(source);
 obs_data_set_bool(settings, "active", active);
 obs_source_update(source, settings);
 obs_data_release(settings);
 obs_source_release(source);
 return true;
}

static bool start_srt_source()
{
 // Put the parent source in the active scene first so its private FFmpeg child
 // is active before the connection URL is applied.
 if (!add_source_to_current_scene())
  return false;
 if (!set_srt_source_active(true))
  return false;
 blog(LOG_INFO, "[NNNNN] PlayLink Server connection requested using the configured SRT endpoint.");
 return true;
}

static void stop_srt_source()
{
 set_srt_source_active(false);
}

static void build_custom_dock()
{
 if (g_dock)
  return;

 auto *mainWindow = static_cast<QMainWindow *>(obs_frontend_get_main_window());
 if (!mainWindow) {
  blog(LOG_WARNING, "[NNNNN] OBS main window is not ready; dock creation deferred.");
  return;
 }

 g_dock = new QWidget(mainWindow);
 g_dock->setObjectName(QStringLiteral("NNNNNSRTCallerWidget"));
 g_dock->setMinimumWidth(220);

 auto *layout = new QVBoxLayout(g_dock);
 auto *startButton = new QPushButton(QStringLiteral("استقبال البث"), g_dock);
 auto *stopButton = new QPushButton(QStringLiteral("إيقاف البث"), g_dock);
 auto *statusLabel = new QLabel(QStringLiteral("الحالة: جاهز"), g_dock);
 statusLabel->setAlignment(Qt::AlignCenter);

 layout->addWidget(startButton);
 layout->addWidget(stopButton);
 layout->addWidget(statusLabel);
 layout->addStretch();

 QObject::connect(startButton, &QPushButton::clicked, [statusLabel]() {
  if (!start_srt_source()) {
   statusLabel->setText(QStringLiteral("تعذر بدء المصدر"));
   return;
  }
  statusLabel->setText(QStringLiteral("الحالة: جارٍ الاتصال"));
 });

 QObject::connect(stopButton, &QPushButton::clicked, [statusLabel]() {
  stop_srt_source();
  statusLabel->setText(QStringLiteral("الحالة: متوقف"));
 });

 obs_frontend_add_dock_by_id("nnnnn_srt_caller_dock", "PlayLink Server", g_dock);
 blog(LOG_INFO, "[NNNNN] Minimal SRT Caller dock registered.");
}

bool obs_module_load(void)
{
 srt_source_info.id = SRT_SOURCE_ID;
 srt_source_info.type = OBS_SOURCE_TYPE_INPUT;
 srt_source_info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_COMPOSITE;
 srt_source_info.get_name = srt_source_get_name;
 srt_source_info.create = srt_source_create;
 srt_source_info.destroy = srt_source_destroy;
 srt_source_info.update = srt_source_update;
 srt_source_info.get_properties = srt_source_get_properties;
 srt_source_info.video_render = srt_source_video_render;
 srt_source_info.get_width = srt_source_get_width;
 srt_source_info.get_height = srt_source_get_height;
 srt_source_info.audio_render = srt_source_audio_render;
 srt_source_info.enum_active_sources = srt_source_enum_active_sources;
 obs_register_source(&srt_source_info);
 blog(LOG_INFO, "[NNNNN] Registered private-settings SRT feed source.");
 build_custom_dock();

 obs_frontend_add_event_callback([](enum obs_frontend_event event, void *) {
  if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING && !g_dock)
   build_custom_dock();
 }, nullptr);

 return true;
}

void obs_module_unload(void)
{
 g_dock = nullptr;
}
