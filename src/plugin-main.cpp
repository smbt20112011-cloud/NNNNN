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

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("NNNNN", "en-US")

MODULE_EXPORT const char *obs_module_name(void)
{
 return "NNNNN SRT Caller";
}

MODULE_EXPORT const char *obs_module_description(void)
{
 return "Simple SRT receiver controls";
}

static constexpr const char *SRT_SOURCE_NAME = "NNNNN SRT Caller Feed";
static QWidget *g_dock = nullptr;

struct ConnectionConfig {
 QString ip;
 QString port;
 QString key;
 int latencyMs = 2850;
 bool valid = false;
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
 query.addQueryItem(QStringLiteral("mode"), QStringLiteral("caller"));
 query.addQueryItem(QStringLiteral("latency"), QString::number(config.latencyMs * 1000));
 query.addQueryItem(QStringLiteral("streamid"), config.key);
 url.setQuery(query);
 result = url.toString(QUrl::FullyEncoded);
 return true;
}

static obs_source_t *ensure_srt_source_exists(void)
{
 obs_source_t *source = obs_get_source_by_name(SRT_SOURCE_NAME);
 if (source)
  return source;

 obs_data_t *settings = obs_data_create();
 obs_data_set_bool(settings, "is_local_file", false);
 obs_data_set_bool(settings, "looping", false);
 obs_data_set_bool(settings, "clear_on_media_end", false);
 obs_data_set_int(settings, "reconnect_delay_sec", 3);
 obs_data_set_string(settings, "input_format", "mpegts");

 source = obs_source_create("ffmpeg_source", SRT_SOURCE_NAME, settings, nullptr);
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

static bool start_srt_source()
{
 const ConnectionConfig config = load_connection_config();
 QString callerUrl;
 if (!build_caller_url(config, callerUrl))
  return false;

 obs_source_t *source = ensure_srt_source_exists();
 if (!source)
  return false;

 obs_data_t *settings = obs_source_get_settings(source);
 obs_data_set_bool(settings, "is_local_file", false);
 obs_data_set_string(settings, "input_format", "mpegts");
 obs_data_set_string(settings, "input", callerUrl.toUtf8().constData());
 obs_source_update(source, settings);
 obs_data_release(settings);
 obs_source_release(source);

 return add_source_to_current_scene();
}

static void stop_srt_source()
{
 obs_source_t *source = obs_get_source_by_name(SRT_SOURCE_NAME);
 if (!source)
  return;

 obs_data_t *settings = obs_source_get_settings(source);
 obs_data_set_string(settings, "input", "");
 obs_source_update(source, settings);
 obs_data_release(settings);
 obs_source_release(source);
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
   statusLabel->setText(QStringLiteral("تعذر بدء البث: تحقق من إعدادات الاتصال"));
   return;
  }
  statusLabel->setText(QStringLiteral("الحالة: جارٍ الاتصال"));
 });

 QObject::connect(stopButton, &QPushButton::clicked, [statusLabel]() {
  stop_srt_source();
  statusLabel->setText(QStringLiteral("الحالة: متوقف"));
 });

 obs_frontend_add_dock_by_id("nnnnn_srt_caller_dock", "NNNNN SRT Caller", g_dock);
 blog(LOG_INFO, "[NNNNN] Minimal SRT Caller dock registered.");
}

bool obs_module_load(void)
{
 blog(LOG_INFO, "[NNNNN] Module loaded; registering minimal SRT controls.");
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
