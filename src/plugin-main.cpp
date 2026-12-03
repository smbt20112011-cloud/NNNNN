#include <obs-module.h>
#include <obs-frontend-api.h>
#include <QDockWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>
#include <QPushButton>
#include <QMainWindow>
#include <QString>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("NNNNN", "en-US")

MODULE_EXPORT const char *obs_module_name(void)
{
 return "NNNNN SRT Caller";
}

MODULE_EXPORT const char *obs_module_description(void)
{
 return "Custom OBS SRT Caller receiver and dock control panel";
}

static const char *SRT_SOURCE_ID = "nnnnn_srt_caller_source";
static const char *SRT_SOURCE_NAME = "NNNNN SRT Caller Feed";

static QDockWidget *g_dock = nullptr;

static obs_source_t *ensure_srt_source_exists(void)
{
 obs_source_t *existing = obs_get_source_by_name(SRT_SOURCE_NAME);
 if (existing)
  return existing;

 obs_data_t *settings = obs_data_create();
 obs_data_set_bool(settings, "is_local_file", false);
 obs_data_set_bool(settings, "looping", false);
 obs_data_set_bool(settings, "clear_on_media_end", false);
 obs_data_set_bool(settings, "reconnect_delay_sec", 3);
 obs_data_set_string(settings, "input_format", "mpegts");

 obs_source_t *created = obs_source_create("ffmpeg_source", SRT_SOURCE_NAME, settings, nullptr);
 obs_data_release(settings);
 return created;
}

static void apply_srt_caller_settings(const QString &url, int latencyMs)
{
 obs_source_t *source = ensure_srt_source_exists();
 if (!source)
  return;

 QString cleanUrl = url.trimmed();
 if (!cleanUrl.isEmpty() && !cleanUrl.contains("mode=", Qt::CaseInsensitive)) {
  QString sep = cleanUrl.contains('?') ? "&" : "?";
  cleanUrl += sep + "mode=caller";
 }
 if (!cleanUrl.isEmpty() && !cleanUrl.contains("latency=", Qt::CaseInsensitive)) {
  QString sep = cleanUrl.contains('?') ? "&" : "?";
  cleanUrl += sep + QString("latency=%1").arg(latencyMs * 1000);
 }

 obs_data_t *settings = obs_source_get_settings(source);
 obs_data_set_bool(settings, "is_local_file", false);
 obs_data_set_string(settings, "input_format", "mpegts");
 obs_data_set_string(settings, "input", cleanUrl.toUtf8().constData());
 obs_source_update(source, settings);
 obs_data_release(settings);
 obs_source_release(source);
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

static void add_source_to_current_scene(void)
{
 obs_source_t *source = ensure_srt_source_exists();
 if (!source)
  return;

 obs_source_t *current_scene_source = obs_frontend_get_current_scene();
 if (current_scene_source) {
  obs_scene_t *scene = obs_scene_from_source(current_scene_source);
  if (scene && !obs_scene_find_source(scene, SRT_SOURCE_NAME)) {
   obs_scene_add(scene, source);
  }
  obs_source_release(current_scene_source);
 }
 obs_source_release(source);
}

static void build_custom_dock(void)
{
 QMainWindow *main_window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
 if (!main_window)
  return;

 g_dock = new QDockWidget(QStringLiteral("NNNNN SRT Caller"), main_window);
 g_dock->setObjectName(QStringLiteral("NNNNNSRTCallerDock"));
 g_dock->setAllowedAreas(Qt::AllDockWidgetAreas);

 QWidget *container = new QWidget(g_dock);
 QVBoxLayout *mainLayout = new QVBoxLayout(container);

 QLabel *modeLabel = new QLabel(QStringLiteral("Mode: Caller (Default)"), container);
 QLineEdit *urlInput = new QLineEdit(container);
 urlInput->setPlaceholderText(QStringLiteral("srt://IP:PORT"));

 QHBoxLayout *latLayout = new QHBoxLayout();
 QLabel *latLabel = new QLabel(QStringLiteral("Latency (ms):"), container);
 QSpinBox *latSpin = new QSpinBox(container);
 latSpin->setRange(20, 8000);
 latSpin->setValue(200);
 latLayout->addWidget(latLabel);
 latLayout->addWidget(latSpin);

 QLabel *statusLabel = new QLabel(QStringLiteral("Status: Ready"), container);

 QHBoxLayout *btnRow1 = new QHBoxLayout();
 QPushButton *startBtn = new QPushButton(QStringLiteral("Start Caller"), container);
 QPushButton *stopBtn = new QPushButton(QStringLiteral("Stop"), container);
 btnRow1->addWidget(startBtn);
 btnRow1->addWidget(stopBtn);

 QHBoxLayout *btnRow2 = new QHBoxLayout();
 QPushButton *reconnectBtn = new QPushButton(QStringLiteral("Reconnect"), container);
 QPushButton *sceneBtn = new QPushButton(QStringLiteral("Add to Scene"), container);
 btnRow2->addWidget(reconnectBtn);
 btnRow2->addWidget(sceneBtn);

 mainLayout->addWidget(modeLabel);
 mainLayout->addWidget(urlInput);
 mainLayout->addLayout(latLayout);
 mainLayout->addLayout(btnRow1);
 mainLayout->addLayout(btnRow2);
 mainLayout->addWidget(statusLabel);
 mainLayout->addStretch();

 container->setLayout(mainLayout);
 g_dock->setWidget(container);

 QObject::connect(startBtn, &QPushButton::clicked, [urlInput, latSpin, statusLabel]() {
  apply_srt_caller_settings(urlInput->text(), latSpin->value());
  statusLabel->setText(QStringLiteral("Status: Caller Active"));
 });

 QObject::connect(stopBtn, &QPushButton::clicked, [statusLabel]() {
  stop_srt_source();
  statusLabel->setText(QStringLiteral("Status: Stopped"));
 });

 QObject::connect(reconnectBtn, &QPushButton::clicked, [urlInput, latSpin, statusLabel]() {
  stop_srt_source();
  apply_srt_caller_settings(urlInput->text(), latSpin->value());
  statusLabel->setText(QStringLiteral("Status: Reconnecting..."));
 });

 QObject::connect(sceneBtn, &QPushButton::clicked, [statusLabel]() {
  add_source_to_current_scene();
  statusLabel->setText(QStringLiteral("Status: Added to Scene"));
 });

 obs_frontend_add_dock_by_id("nnnnn_srt_caller_dock", "NNNNN SRT Caller", g_dock);
}

bool obs_module_load(void)
{
 obs_frontend_add_event_callback([](enum obs_frontend_event event, void *) {
  if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING && !g_dock) {
   build_custom_dock();
  }
 }, nullptr);

 return true;
}

void obs_module_unload(void)
{
 g_dock = nullptr;
}
