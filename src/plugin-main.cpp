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

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/imgutils.h>
#include <libavutil/time.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("NNNNN", "en-US")

MODULE_EXPORT const char *obs_module_name(void)
{
 return "NNNNN PlayLink Server";
}

MODULE_EXPORT const char *obs_module_description(void)
{
 return "Standalone SRT receiver with native OBS video and audio output";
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

struct Receiver {
 obs_source_t *source = nullptr;
 std::atomic<bool> stop{false};
 std::thread worker;
 std::mutex waitMutex;
 std::condition_variable waitCondition;
};

static ConnectionConfig load_connection_config()
{
 ConnectionConfig config;
 char *configPath = obs_module_file("config.json");
 if (!configPath) {
  blog(LOG_ERROR, "[PlayLink] Could not resolve the private connection configuration.");
  return config;
 }

 QFile file(QString::fromUtf8(configPath));
 bfree(configPath);
 if (!file.open(QIODevice::ReadOnly)) {
  blog(LOG_ERROR, "[PlayLink] Could not read the private connection configuration.");
  return config;
 }

 QJsonParseError parseError{};
 const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
 if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
  blog(LOG_ERROR, "[PlayLink] The private connection configuration is invalid.");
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

 if (config.valid)
  blog(LOG_INFO, "[PlayLink] Private receiver configuration loaded.");
 else
  blog(LOG_ERROR, "[PlayLink] Configuration fields are missing or invalid.");

 return config;
}

static bool build_srt_url(const ConnectionConfig &config, QString &result)
{
 if (!config.valid)
  return false;

 QUrl url;
 url.setScheme(QStringLiteral("srt"));
 url.setHost(config.ip);
 url.setPort(config.port.toInt());
 QUrlQuery query;
 // Preserve the minimal SRT URL format known to work with this endpoint.
 query.addQueryItem(QStringLiteral("streamid"), config.key);
 url.setQuery(query);
 result = url.toString(QUrl::FullyEncoded);
 return true;
}

static uint64_t frame_timestamp_ns(int64_t timestamp, AVRational timeBase)
{
 if (timestamp == AV_NOPTS_VALUE)
  return static_cast<uint64_t>(av_gettime_relative()) * 1000ULL;
 const int64_t value = av_rescale_q(timestamp, timeBase, AVRational{1, 1000000000});
 return value > 0 ? static_cast<uint64_t>(value) :
  static_cast<uint64_t>(av_gettime_relative()) * 1000ULL;
}

static int interrupt_io(void *opaque)
{
 const auto *receiver = static_cast<const Receiver *>(opaque);
 return receiver->stop.load() ? 1 : 0;
}

static void close_decoder(AVCodecContext *&context)
{
 if (context)
  avcodec_free_context(&context);
}

static AVCodecContext *open_decoder(AVFormatContext *format, int streamIndex)
{
 if (streamIndex < 0)
  return nullptr;
 AVStream *stream = format->streams[streamIndex];
 const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
 if (!codec)
  return nullptr;

 AVCodecContext *context = avcodec_alloc_context3(codec);
 if (!context)
  return nullptr;
 if (avcodec_parameters_to_context(context, stream->codecpar) < 0 ||
     avcodec_open2(context, codec, nullptr) < 0) {
  avcodec_free_context(&context);
  return nullptr;
 }
 return context;
}

static void output_video_frame(Receiver *receiver, AVFrame *decoded,
                               AVStream *stream, SwsContext **scaler)
{
 if (!decoded->width || !decoded->height)
  return;

 *scaler = sws_getCachedContext(*scaler, decoded->width, decoded->height,
  static_cast<AVPixelFormat>(decoded->format), decoded->width, decoded->height,
  AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr, nullptr);
 if (!*scaler)
  return;

 obs_source_frame *output = obs_source_frame_create(VIDEO_FORMAT_BGRA,
  static_cast<uint32_t>(decoded->width), static_cast<uint32_t>(decoded->height));
 if (!output)
  return;

 uint8_t *destination[4] = {output->data[0], nullptr, nullptr, nullptr};
 int destinationLines[4] = {static_cast<int>(output->linesize[0]), 0, 0, 0};
 sws_scale(*scaler, decoded->data, decoded->linesize, 0, decoded->height,
  destination, destinationLines);

 output->timestamp = frame_timestamp_ns(decoded->best_effort_timestamp, stream->time_base);
 obs_source_output_video(receiver->source, output);
 obs_source_frame_destroy(output);
}

static void output_audio_frame(Receiver *receiver, AVFrame *decoded,
                               AVStream *stream, SwrContext **resampler,
                               AVChannelLayout *inputLayout)
{
 if (decoded->sample_rate <= 0 || decoded->nb_samples <= 0)
  return;

 if (!*resampler) {
  if (decoded->ch_layout.nb_channels > 0)
   av_channel_layout_copy(inputLayout, &decoded->ch_layout);
  else
   av_channel_layout_default(inputLayout, 2);

  AVChannelLayout outputLayout = AV_CHANNEL_LAYOUT_STEREO;
  const int result = swr_alloc_set_opts2(resampler, &outputLayout,
   AV_SAMPLE_FMT_FLTP, 48000, inputLayout, static_cast<AVSampleFormat>(decoded->format),
   decoded->sample_rate, 0, nullptr);
  av_channel_layout_uninit(&outputLayout);
  if (result < 0 || !*resampler || swr_init(*resampler) < 0) {
   if (*resampler)
    swr_free(resampler);
   return;
  }
 }

 const int capacity = swr_get_out_samples(*resampler, decoded->nb_samples);
 if (capacity <= 0)
  return;

 std::vector<float> left(static_cast<size_t>(capacity));
 std::vector<float> right(static_cast<size_t>(capacity));
 uint8_t *planes[2] = {
  reinterpret_cast<uint8_t *>(left.data()),
  reinterpret_cast<uint8_t *>(right.data())
 };
 const int samples = swr_convert(*resampler, planes, capacity,
  const_cast<const uint8_t **>(decoded->extended_data), decoded->nb_samples);
 if (samples <= 0)
  return;

 obs_source_audio output{};
 output.data[0] = planes[0];
 output.data[1] = planes[1];
 output.frames = static_cast<uint32_t>(samples);
 output.speakers = SPEAKERS_STEREO;
 output.format = AUDIO_FORMAT_FLOAT_PLANAR;
 output.samples_per_sec = 48000;
 output.timestamp = frame_timestamp_ns(decoded->best_effort_timestamp, stream->time_base);
 obs_source_output_audio(receiver->source, &output);
}

static bool decode_packet(Receiver *receiver, AVCodecContext *decoder,
                          AVPacket *packet, AVFrame *frame, bool video,
                          AVStream *stream, SwsContext **scaler,
                          SwrContext **resampler, AVChannelLayout *inputLayout)
{
 if (!decoder)
  return true;

 int result = avcodec_send_packet(decoder, packet);
 if (result < 0 && result != AVERROR(EAGAIN) && result != AVERROR_EOF)
  return false;

 while (!receiver->stop.load()) {
  result = avcodec_receive_frame(decoder, frame);
  if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
   break;
  if (result < 0)
   return false;

  if (video)
   output_video_frame(receiver, frame, stream, scaler);
  else
   output_audio_frame(receiver, frame, stream, resampler, inputLayout);
  av_frame_unref(frame);
 }
 return true;
}

static void receiver_session(Receiver *receiver, const QString &url)
{
 AVFormatContext *format = avformat_alloc_context();
 if (!format)
  return;

 format->interrupt_callback.callback = interrupt_io;
 format->interrupt_callback.opaque = receiver;

 AVDictionary *options = nullptr;
 av_dict_set(&options, "rw_timeout", "5000000", 0);
 const QByteArray encodedUrl = url.toUtf8();
 int result = avformat_open_input(&format, encodedUrl.constData(), nullptr, &options);
 av_dict_free(&options);
 if (result < 0) {
  blog(LOG_WARNING, "[PlayLink] SRT transport could not be opened; retrying.");
  if (format)
   avformat_close_input(&format);
  return;
 }

 result = avformat_find_stream_info(format, nullptr);
 if (result < 0) {
  blog(LOG_WARNING, "[PlayLink] Stream information was not detected; retrying.");
  avformat_close_input(&format);
  return;
 }

 const int videoIndex = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
 const int audioIndex = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
 AVCodecContext *videoDecoder = open_decoder(format, videoIndex);
 AVCodecContext *audioDecoder = open_decoder(format, audioIndex);
 if (!videoDecoder && !audioDecoder) {
  blog(LOG_WARNING, "[PlayLink] No supported audio or video stream was found.");
  close_decoder(videoDecoder);
  close_decoder(audioDecoder);
  avformat_close_input(&format);
  return;
 }

 blog(LOG_INFO, "[PlayLink] SRT transport connected; native demux and decode started.");
 AVPacket *packet = av_packet_alloc();
 AVFrame *frame = av_frame_alloc();
 SwsContext *scaler = nullptr;
 SwrContext *resampler = nullptr;
 AVChannelLayout inputLayout{};

 while (!receiver->stop.load() && packet && frame) {
  result = av_read_frame(format, packet);
  if (result < 0)
   break;

  if (packet->stream_index == videoIndex && videoDecoder) {
   if (!decode_packet(receiver, videoDecoder, packet, frame, true,
       format->streams[videoIndex], &scaler, &resampler, &inputLayout))
    break;
  } else if (packet->stream_index == audioIndex && audioDecoder) {
   if (!decode_packet(receiver, audioDecoder, packet, frame, false,
       format->streams[audioIndex], &scaler, &resampler, &inputLayout))
    break;
  }
  av_packet_unref(packet);
 }

 if (!receiver->stop.load())
  blog(LOG_WARNING, "[PlayLink] Stream ended or transport was interrupted; reconnecting.");

 av_channel_layout_uninit(&inputLayout);
 if (resampler)
  swr_free(&resampler);
 if (scaler)
  sws_freeContext(scaler);
 if (frame)
  av_frame_free(&frame);
 if (packet)
  av_packet_free(&packet);
 close_decoder(videoDecoder);
 close_decoder(audioDecoder);
 avformat_close_input(&format);
}

static void receiver_worker(Receiver *receiver)
{
 const ConnectionConfig config = load_connection_config();
 QString url;
 if (!build_srt_url(config, url)) {
  blog(LOG_ERROR, "[PlayLink] Receiver did not start because its configuration is invalid.");
  return;
 }

 while (!receiver->stop.load()) {
  receiver_session(receiver, url);
  if (receiver->stop.load())
   break;
  std::unique_lock<std::mutex> lock(receiver->waitMutex);
  receiver->waitCondition.wait_for(lock, std::chrono::seconds(3),
   [receiver]() { return receiver->stop.load(); });
 }
 receiver->stop.store(true);
 blog(LOG_INFO, "[PlayLink] Native receiver stopped.");
}

static void stop_receiver(Receiver *receiver)
{
 if (!receiver)
  return;
 receiver->stop.store(true);
 receiver->waitCondition.notify_all();
 if (receiver->worker.joinable())
  receiver->worker.join();
}

static void start_receiver(Receiver *receiver)
{
 if (!receiver || (receiver->worker.joinable() && !receiver->stop.load()))
  return;
 stop_receiver(receiver);
 receiver->stop.store(false);
 receiver->worker = std::thread(receiver_worker, receiver);
}

static const char *srt_source_get_name(void *)
{
 return SRT_SOURCE_NAME;
}

static obs_properties_t *srt_source_get_properties(void *)
{
 obs_properties_t *properties = obs_properties_create();
 obs_properties_add_text(properties, "url", "Connection: PlayLink Server", OBS_TEXT_INFO);
 obs_properties_add_text(properties, "engine", "Receiver: Built-in SRT engine", OBS_TEXT_INFO);
 return properties;
}

static void *srt_source_create(obs_data_t *settings, obs_source_t *source)
{
 auto *receiver = new Receiver;
 receiver->source = source;
 obs_data_set_default_bool(settings, "active", false);
 if (obs_data_get_bool(settings, "active"))
  start_receiver(receiver);
 return receiver;
}

static void srt_source_update(void *opaque, obs_data_t *settings)
{
 auto *receiver = static_cast<Receiver *>(opaque);
 if (!receiver)
  return;
 if (obs_data_get_bool(settings, "active"))
  start_receiver(receiver);
 else
  stop_receiver(receiver);
}

static void srt_source_destroy(void *opaque)
{
 auto *receiver = static_cast<Receiver *>(opaque);
 if (!receiver)
  return;
 stop_receiver(receiver);
 delete receiver;
}

static obs_source_info srt_source_info{};

static obs_source_t *ensure_srt_source_exists()
{
 obs_source_t *source = obs_get_source_by_name(SRT_SOURCE_NAME);
 if (!source) {
  source = obs_get_source_by_name("NNNNN SRT Caller Feed");
  if (source && strcmp(obs_source_get_id(source), SRT_SOURCE_ID) == 0)
   obs_source_set_name(source, SRT_SOURCE_NAME);
 }
 if (source)
  return source;

 obs_data_t *settings = obs_data_create();
 obs_data_set_bool(settings, "active", false);
 source = obs_source_create(SRT_SOURCE_ID, SRT_SOURCE_NAME, settings, nullptr);
 obs_data_release(settings);
 return source;
}

static bool add_source_to_current_scene()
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

static bool set_receiver_active(bool active)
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
 if (!add_source_to_current_scene())
  return false;
 return set_receiver_active(true);
}

static void stop_srt_source()
{
 set_receiver_active(false);
}

static void build_custom_dock()
{
 if (g_dock)
  return;
 auto *mainWindow = static_cast<QMainWindow *>(obs_frontend_get_main_window());
 if (!mainWindow)
  return;

 g_dock = new QWidget(mainWindow);
 g_dock->setObjectName(QStringLiteral("PlayLinkServerDock"));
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
   statusLabel->setText(QStringLiteral("تعذر إضافة المصدر للمشهد"));
   return;
  }
  statusLabel->setText(QStringLiteral("الحالة: جارٍ استقبال SRT"));
 });
 QObject::connect(stopButton, &QPushButton::clicked, [statusLabel]() {
  stop_srt_source();
  statusLabel->setText(QStringLiteral("الحالة: متوقف"));
 });

 obs_frontend_add_dock_by_id("playlink_server_dock", "PlayLink Server", g_dock);
}

bool obs_module_load(void)
{
 avformat_network_init();

 srt_source_info.id = SRT_SOURCE_ID;
 srt_source_info.type = OBS_SOURCE_TYPE_INPUT;
 srt_source_info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO;
 srt_source_info.get_name = srt_source_get_name;
 srt_source_info.create = srt_source_create;
 srt_source_info.destroy = srt_source_destroy;
 srt_source_info.update = srt_source_update;
 srt_source_info.get_properties = srt_source_get_properties;
 obs_register_source(&srt_source_info);

 build_custom_dock();
 obs_frontend_add_event_callback([](enum obs_frontend_event event, void *) {
  if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING && !g_dock)
   build_custom_dock();
 }, nullptr);

 blog(LOG_INFO, "[PlayLink] Standalone SRT receiver source registered.");
 return true;
}

void obs_module_unload(void)
{
 g_dock = nullptr;
 avformat_network_deinit();
}
