#include <obs-module.h>
#include <obs-frontend-api.h>

#include <QDockWidget>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QPushButton>
#include <QSpinBox>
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
 return "Receive SRT streams in Caller mode and add them to the current OBS scene";
}

static constexpr const char *SRT_SOURCE_NAME = "NNNNN SRT Caller Feed";
static QDockWidget *g_dock = nullptr;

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

static bool build_caller_url(const QString &input, int latencyMs, QString &result)
{
 const QString trimmed = input.trimmed();
 const QUrl url(trimmed);

 if (!url.isValid() || url.scheme().compare(QStringLiteral("srt"), Qt::CaseInsensitive) != 0 ||
     url.host().isEmpty() || url.port(-1) < 1 || url.port(-1) > 65535) {
  return false;
 }

 QUrlQuery query(url);
 query.removeAllQueryItems(QStringLiteral("mode"));
 query.removeAllQueryItems(QStringLiteral("latency"));
 query.addQueryItem(QStringLiteral("mode"), QStringLiteral("caller"));
 query.addQueryItem(QStringLiteral("latency"), QString::number(latencyMs * 1000));

 QUrl callerUrl = url;
 callerUrl.setQuery(query);
 result = callerUrl.toString(QUrl::FullyEncoded);
 return true;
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
   if (obs_scene_find_source(scene, SRT_SOURCE_NAME)) {
    added = true;
   } else {
    added = obs_scene_add(scene, source) != nullptr;
   }
  }
  obs_source_release(currentSceneSource);
 }

 obs_source_release(source);
 return added;
}

static bool apply_srt_caller_settings(const QString &url, int latencyMs)
{
 QString callerUrl;
 if (!build_caller_url(url, latencyMs, callerUrl))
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
 return true;
}

static void stop_srt_source(void)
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

static void build_custom_dock(void)
{
 if (g_dock)
  return;

 auto *mainWindow = static_cast<QMainWindow *>(obs_frontend_get_main_window());
 if (!mainWindow) {
  blog(LOG_WARNING, "[NNNNN] OBS main window is not ready; dock creation deferred.");
  return;
 }

 g_dock = new QDockWidget(QStringLiteral("NNNNN SRT Caller"), mainWindow);
 g_dock->setObjectName(QStringLiteral("NNNNNSRTCallerDock"));
 g_dock->setAllowedAreas(Qt::AllDockWidgetAreas);

 auto *container = new QWidget(g_dock);
 auto *mainLayout = new QVBoxLayout(container);

 auto *modeLabel = new QLabel(QStringLiteral("Connection mode: SRT Caller"), container);
 auto *urlInput = new QLineEdit(container);
 urlInput->setPlaceholderText(QStringLiteral("srt://receiver.example.com:9000"));

 auto *latLayout = new QHBoxLayout();
 auto *latLabel = new QLabel(QStringLiteral("Latency (ms):"), container);
 auto *latSpin = new QSpinBox(container);
 latSpin->setRange(20, 8000);
 latSpin->setValue(200);
 latLayout->addWidget(latLabel);
 latLayout->addWidget(latSpin);

 auto *statusLabel = new QLabel(QStringLiteral("Status: Ready"), container);
 auto *startButton = new QPushButton(QStringLiteral("Start Caller"), container);
 auto *stopButton = new QPushButton(QStringLiteral("Stop"), container);
 auto *reconnectButton = new QPushButton(QStringLiteral("Reconnect"), container);
 auto *sceneButton = new QPushButton(QStringLiteral("Add to Scene"), container);

 auto *firstButtonRow = new QHBoxLayout();
 firstButtonRow->addWidget(startButton);
 firstButtonRow->addWidget(stopButton);

 auto *secondButtonRow = new QHBoxLayout();
 secondButtonRow->addWidget(reconnectButton);
 secondButtonRow->addWidget(sceneButton);

 mainLayout->addWidget(modeLabel);
 mainLayout->addWidget(urlInput);
 mainLayout->addLayout(latLayout);
 mainLayout->addLayout(firstButtonRow);
 mainLayout->addLayout(secondButtonRow);
 mainLayout->addWidget(statusLabel);
 mainLayout->addStretch();

 container->setLayout(mainLayout);
 g_dock->setWidget(container);

 QObject::connect(startButton, &QPushButton::clicked, [urlInput, latSpin, statusLabel]() {
  QString callerUrl;
  if (!build_caller_url(urlInput->text(), latSpin->value(), callerUrl)) {
   statusLabel->setText(QStringLiteral("Error: Enter a valid srt://host:port URL"));
   return;
  }
  if (!apply_srt_caller_settings(urlInput->text(), latSpin->value())) {
   statusLabel->setText(QStringLiteral("Error: OBS could not create the SRT source"));
   return;
  }
  if (!add_source_to_current_scene()) {
   statusLabel->setText(QStringLiteral("Error: Select an active scene, then try again"));
   return;
  }
  statusLabel->setText(QStringLiteral("Status: Connecting as SRT Caller..."));
 });

 QObject::connect(stopButton, &QPushButton::clicked, [statusLabel]() {
  stop_srt_source();
  statusLabel->setText(QStringLiteral("Status: Stopped"));
 });

 QObject::connect(reconnectButton, &QPushButton::clicked, [urlInput, latSpin, statusLabel]() {
  QString callerUrl;
  if (!build_caller_url(urlInput->text(), latSpin->value(), callerUrl)) {
   statusLabel->setText(QStringLiteral("Error: Enter a valid srt://host:port URL"));
   return;
  }
  stop_srt_source();
  if (!apply_srt_caller_settings(urlInput->text(), latSpin->value())) {
   statusLabel->setText(QStringLiteral("Error: OBS could not create the SRT source"));
   return;
  }
  if (!add_source_to_current_scene()) {
   statusLabel->setText(QStringLiteral("Error: Select an active scene, then try again"));
   return;
  }
  statusLabel->setText(QStringLiteral("Status: Reconnecting as SRT Caller..."));
 });

 QObject::connect(sceneButton, &QPushButton::clicked, [statusLabel]() {
  statusLabel->setText(add_source_to_current_scene()
    ? QStringLiteral("Status: SRT source added to the current scene")
    : QStringLiteral("Error: Select an active scene, then try again"));
 });

 obs_frontend_add_dock_by_id("nnnnn_srt_caller_dock", "NNNNN SRT Caller", g_dock);
 blog(LOG_INFO, "[NNNNN] SRT Caller dock registered successfully.");
}

bool obs_module_load(void)
{
 blog(LOG_INFO, "[NNNNN] Module loaded; registering SRT Caller dock.");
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
