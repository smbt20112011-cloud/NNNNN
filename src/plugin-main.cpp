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

MODULE_EXPORT const char *obs_module_name(void) { return "NNNNN PlayLink Server"; }
MODULE_EXPORT const char *obs_module_description(void) { return "Private SRT receiver using the installed OBS VLC Video Source"; }

static const char *SOURCE_NAME = "PlayLink Server";
static QWidget *g_dock = nullptr;
static obs_scene_t *g_scene = nullptr;
static obs_source_t *g_vlc = nullptr;

struct Config { QString ip, port, key; int latency = 2850; bool valid = false; };

static Config read_config()
{
 Config c;
 char *path = obs_module_file("config.json");
 if (!path) return c;
 QFile f(QString::fromUtf8(path));
 bfree(path);
 if (!f.open(QIODevice::ReadOnly)) return c;
 QJsonParseError e{};
 QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &e);
 if (e.error != QJsonParseError::NoError || !d.isObject()) return c;
 QJsonObject o = d.object();
 c.ip = o.value("ip").toString().trimmed();
 c.port = o.value("port").toString().trimmed();
 c.key = o.value("key").toString().trimmed();
 c.latency = o.value("latency_ms").toInt(2850);
 bool ok = false;
 int p = c.port.toInt(&ok);
 c.valid = !c.ip.isEmpty() && ok && p > 0 && p <= 65535 && !c.key.isEmpty() && c.latency >= 20 && c.latency <= 8000;
 return c;
}

static QString make_url(const Config &c)
{
 QUrl u;
 u.setScheme("srt");
 u.setHost(c.ip);
 u.setPort(c.port.toInt());
 QUrlQuery q;
 q.addQueryItem("streamid", c.key);
 q.addQueryItem("latency", QString::number(c.latency));
 u.setQuery(q);
 return u.toString(QUrl::FullyEncoded);
}

static bool ensure_engine()
{
 if (g_vlc && g_scene) return true;
 if (!obs_source_get_display_name("vlc_source")) {
  blog(LOG_ERROR, "[PlayLink] VLC Video Source is unavailable in OBS.");
  return false;
 }
 obs_data_t *s = obs_data_create();
 obs_data_set_bool(s, "loop", false);
 obs_data_set_bool(s, "shuffle", false);
 obs_data_set_int(s, "network_caching", 1000);
 obs_data_set_string(s, "playback_behavior", "always_play");
 g_vlc = obs_source_create_private("vlc_source", "PlayLink VLC Engine", s);
 obs_data_release(s);
 if (!g_vlc) return false;
 g_scene = obs_scene_create_private("PlayLink Server");
 if (!g_scene || !obs_scene_add(g_scene, g_vlc)) {
  if (g_scene) obs_scene_release(g_scene);
  g_scene = nullptr;
  obs_source_release(g_vlc);
  g_vlc = nullptr;
  return false;
 }
 return true;
}

static bool update_vlc(const QString &url)
{
 if (!ensure_engine()) return false;
 obs_data_array_t *a = obs_data_array_create();
 if (!url.isEmpty()) {
  obs_data_t *item = obs_data_create();
  QByteArray u = url.toUtf8();
  obs_data_set_string(item, "value", u.constData());
  obs_data_set_bool(item, "hidden", false);
  obs_data_set_bool(item, "selected", true);
  obs_data_array_push_back(a, item);
  obs_data_release(item);
 }
 obs_data_t *s = obs_data_create();
 obs_data_set_array(s, "playlist", a);
 obs_data_set_bool(s, "loop", false);
 obs_data_set_bool(s, "shuffle", false);
 obs_data_set_int(s, "network_caching", 1000);
 obs_data_set_string(s, "playback_behavior", "always_play");
 obs_source_update(g_vlc, s);
 obs_data_release(s);
 obs_data_array_release(a);
 return true;
}

static void stop_receiver()
{
 if (g_vlc) update_vlc(QString());
}

static bool add_private_scene()
{
 if (!g_scene) return false;
 obs_source_t *child = obs_scene_get_source(g_scene);
 obs_source_t *current = obs_frontend_get_current_scene();
 if (!child || !current) {
  if (current) obs_source_release(current);
  return false;
 }
 obs_scene_t *scene = obs_scene_from_source(current);
 bool ok = false;
 if (scene) {
  if (obs_scene_find_source(scene, SOURCE_NAME)) ok = true;
  else if (obs_scene_add(scene, child)) ok = true;
 }
 obs_source_release(current);
 return ok;
}
static bool start_receiver()
{
 Config c = read_config();
 if (!c.valid) {
  blog(LOG_ERROR, "[PlayLink] Private receiver configuration is invalid.");
  return false;
 }
 if (!update_vlc(make_url(c))) return false;
 if (!add_private_scene()) {
  stop_receiver();
  return false;
 }
 blog(LOG_INFO, "[PlayLink] SRT receiver started through VLC Video Source.");
 return true;
}

struct PlayLinkSource {
 obs_source_t *sceneSource = nullptr;
};

static const char *playlink_source_name(void *)
{
 return "PlayLink Server";
}

static void *playlink_source_create(obs_data_t *, obs_source_t *)
{
 if (!ensure_engine()) return nullptr;
 auto *ctx = new PlayLinkSource;
 ctx->sceneSource = obs_scene_get_source(g_scene);
 if (!ctx->sceneSource) {
  delete ctx;
  return nullptr;
 }
 return ctx;
}

static void playlink_source_destroy(void *data)
{
 auto *ctx = static_cast<PlayLinkSource *>(data);
 if (!ctx) return;
 if (ctx->sceneSource) obs_source_release(ctx->sceneSource);
 delete ctx;
}

static uint32_t playlink_source_width(void *data)
{
 auto *ctx = static_cast<PlayLinkSource *>(data);
 return ctx && ctx->sceneSource ? obs_source_get_width(ctx->sceneSource) : 0;
}

static uint32_t playlink_source_height(void *data)
{
 auto *ctx = static_cast<PlayLinkSource *>(data);
 return ctx && ctx->sceneSource ? obs_source_get_height(ctx->sceneSource) : 0;
}

static void playlink_source_render(void *data, gs_effect_t *)
{
 auto *ctx = static_cast<PlayLinkSource *>(data);
 if (ctx && ctx->sceneSource) obs_source_video_render(ctx->sceneSource);
}

static void register_playlink_source()
{
 static obs_source_info info = {};
 info.id = "nnnnn_srt_feed";
 info.type = OBS_SOURCE_TYPE_INPUT;
 info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO;
 info.get_name = playlink_source_name;
 info.create = playlink_source_create;
 info.destroy = playlink_source_destroy;
 info.get_width = playlink_source_width;
 info.get_height = playlink_source_height;
 info.video_render = playlink_source_render;
 obs_register_source(&info);
}

static void build_dock()
{
 if (g_dock) return;
 auto *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
 if (!window) return;
 g_dock = new QWidget(window);
 g_dock->setObjectName("PlayLinkServerDock");
 g_dock->setMinimumWidth(220);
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
  status->setText(start_receiver() ? QStringLiteral("الحالة: استقبال VLC") : QStringLiteral("تعذر بدء استقبال VLC"));
 });
 QObject::connect(stop, &QPushButton::clicked, [status]() {
  stop_receiver();
  status->setText(QStringLiteral("الحالة: متوقف"));
 });
 obs_frontend_add_dock_by_id("playlink_server_dock", "PlayLink Server", g_dock);
}

bool obs_module_load(void)
{
 register_playlink_source();
 build_dock();
 obs_frontend_add_event_callback([](enum obs_frontend_event e, void *) {
  if (e == OBS_FRONTEND_EVENT_FINISHED_LOADING && !g_dock) build_dock();
 }, nullptr);
 blog(LOG_INFO, "[PlayLink] VLC-based SRT receiver module loaded.");
 return true;
}

void obs_module_unload(void)
{
 stop_receiver();
 if (g_scene) { obs_scene_release(g_scene); g_scene = nullptr; }
 if (g_vlc) { obs_source_release(g_vlc); g_vlc = nullptr; }
 g_dock = nullptr;
}
