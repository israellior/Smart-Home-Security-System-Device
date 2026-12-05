#include "media.h"

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <format>
#include <sys/time.h>
#include <utility>

#include "pipeline_text.h"

namespace porch::call {
namespace {

bool has_property(GstElement* element, const char* name) {
  return g_object_class_find_property(G_OBJECT_GET_CLASS(element), name) != nullptr;
}

GstElement* child(GstElement* pipeline, const char* name) {
  return pipeline ? gst_bin_get_by_name(GST_BIN(pipeline), name) : nullptr;
}

std::string wall_clock_text() {
  timeval tv{};
  gettimeofday(&tv, nullptr);
  tm local{};
  localtime_r(&tv.tv_sec, &local);
  return std::format("{:02}:{:02}:{:02}.{:03}", local.tm_hour, local.tm_min, local.tm_sec,
                     static_cast<int>(tv.tv_usec / 1000));
}

}  // namespace

Media::Media(Options options, FrameSink sink) : options_(std::move(options)), sink_(std::move(sink)) {}

Media::~Media() { stop(); }

bool Media::start(std::string& error) {
  GError* parse_error = nullptr;
  const std::string capture = capture_description(options_);
  capture_ = gst_parse_launch(capture.c_str(), &parse_error);
  if (!capture_ || parse_error) {
    error = std::format("capture pipeline: {}", parse_error ? parse_error->message : "unknown error");
    g_clear_error(&parse_error);
    return false;
  }
  const std::string playback = playback_description(options_);
  if (!playback.empty()) {
    playback_ = gst_parse_launch(playback.c_str(), &parse_error);
    if (!playback_ || parse_error) {
      error = std::format("playback pipeline: {}", parse_error ? parse_error->message : "unknown error");
      g_clear_error(&parse_error);
      return false;
    }
    talk_src_ = child(playback_, "talk");
  }

  encoder_ = child(capture_, "encoder");
  video_sink_ = child(capture_, "video");
  clock_ = child(capture_, "clock");
  configure_camera();
  tune_dsp();
  tune_opus();

  // Callbacks rather than signals: they run on the streaming thread with no
  // GLib main loop needed, and the frame is handed over as it is made.
  GstAppSinkCallbacks video_callbacks{};
  video_callbacks.new_sample = [](GstAppSink* s, gpointer self) {
    return on_video(GST_ELEMENT(s), self);
  };
  gst_app_sink_set_callbacks(GST_APP_SINK(video_sink_), &video_callbacks, this, nullptr);
  if (GstElement* audio_sink = child(capture_, "audio")) {
    GstAppSinkCallbacks audio_callbacks{};
    audio_callbacks.new_sample = [](GstAppSink* s, gpointer self) {
      return on_audio(GST_ELEMENT(s), self);
    };
    gst_app_sink_set_callbacks(GST_APP_SINK(audio_sink), &audio_callbacks, this, nullptr);
    gst_object_unref(audio_sink);
  }

  // Playback first: the echo probe lives there, and the canceller in capture
  // looks it up by name when it starts.
  if (playback_ && gst_element_set_state(playback_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
    error = "the speaker pipeline would not start - is the sound card there?";
    return false;
  }
  if (gst_element_set_state(capture_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
    error = "the capture pipeline would not start - is the camera or the microphone there?";
    return false;
  }
  // A source that cannot open its device often says so on the bus a moment
  // later rather than in the state change.
  if (auto bus_error = drain(capture_)) {
    error = *bus_error;
    return false;
  }
  std::printf("media: capture %dx%d@%d H.264 from %d kbps, %s; talkback %s\n", options_.width,
              options_.height, options_.fps, options_.bitrate_kbps,
              options_.audio == AudioSource::None ? "no microphone" : "Opus",
              options_.talkback == Talkback::Off    ? "off"
              : options_.talkback == Talkback::Null ? "measured, not played"
                                                    : options_.speaker_device.c_str());
  return true;
}

void Media::stop() {
  for (GstElement** p : {&capture_, &playback_}) {
    if (*p) {
      gst_element_set_state(*p, GST_STATE_NULL);
    }
  }
  for (GstElement** e : {&encoder_, &video_sink_, &talk_src_, &clock_, &capture_, &playback_}) {
    if (*e) {
      gst_object_unref(*e);
      *e = nullptr;
    }
  }
}

void Media::configure_camera() {
  if (options_.video != VideoSource::Camera) {
    return;
  }
  GstElement* camera = child(capture_, "camera");
  if (!camera) {
    return;
  }
  // The full-frame sensor mode, so the wide lens stays wide: anything at or
  // below 1536x864 otherwise gets the binned mode that reads only the centre
  // of the array, about 98 degrees of the lens's 120.
  if (has_property(camera, "sensor-config")) {
    if (GstStructure* mode = gst_structure_from_string(kFullFrameMode, nullptr)) {
      g_object_set(camera, "sensor-config", mode, nullptr);
      gst_structure_free(mode);
      std::printf("camera: sensor mode 2304x1296, the full array\n");
    }
  } else {
    std::printf("camera: this libcamerasrc cannot choose the sensor mode; the field of view is libcamera's choice\n");
  }
  // Leaving focus alone is not neutral: af-mode defaults to manual at lens
  // position 0, which is infinity, so an unconfigured Camera Module 3 films
  // past the horizon while the caller stands a metre away.
  if (!has_property(camera, "af-mode")) {
    std::printf("camera: no af-mode, leaving focus alone\n");
  } else if (options_.focus == "continuous" || !has_property(camera, "lens-position")) {
    gst_util_set_object_arg(G_OBJECT(camera), "af-mode", "continuous");
    std::printf("camera: continuous autofocus\n");
  } else if (options_.focus != "default") {
    // A doorbell does not move, and continuous autofocus hunts on a static
    // scene. libcamera measures lens position in dioptres: 1 / metres.
    const double metres = std::strtod(options_.focus.c_str(), nullptr);
    gst_util_set_object_arg(G_OBJECT(camera), "af-mode", "manual");
    g_object_set(camera, "lens-position", static_cast<gfloat>(1.0 / metres), nullptr);
    std::printf("camera: focus fixed at %g m\n", metres);
  }
  gst_object_unref(camera);
}

void Media::tune_dsp() {
  GstElement* dsp = child(capture_, "aec");
  if (!dsp) {
    return;
  }
  // Which of these a webrtcdsp has depends on its version, so they are set
  // here, each only if present, and the absent ones are named.
  const std::pair<const char*, gboolean> tuning[] = {
      {"echo-cancel", TRUE},
      // The delay between what the probe sees and what the microphone hears is
      // ALSA buffering, the amplifier and the air - not knowable here.
      {"delay-agnostic", TRUE},
      {"high-pass-filter", TRUE},
      {"noise-suppression", TRUE},
      // A doorbell is talked to from wherever the caller stands.
      {"gain-control", TRUE},
  };
  std::string applied, missing;
  for (const auto& [name, value] : tuning) {
    if (has_property(dsp, name)) {
      g_object_set(dsp, name, value, nullptr);
      applied += std::string(applied.empty() ? "" : ", ") + name;
    } else {
      missing += std::string(missing.empty() ? "" : ", ") + name;
    }
  }
  std::printf("aec: %s%s%s\n", applied.c_str(), missing.empty() ? "" : "; this webrtcdsp has no ",
              missing.c_str());
  gst_object_unref(dsp);
}

void Media::tune_opus() {
  GstElement* opus = child(capture_, "opus");
  if (!opus) {
    return;
  }
  // A doorbell's microphone hears mostly a voice; the voice mode spends the
  // bits there. Set only if present, like the rest.
  if (has_property(opus, "audio-type")) {
    gst_util_set_object_arg(G_OBJECT(opus), "audio-type", "voice");
  }
  gst_object_unref(opus);
}

GstFlowReturn Media::on_video(GstElement* sink, gpointer self) {
  return static_cast<Media*>(self)->deliver(sink, Track::Video);
}

GstFlowReturn Media::on_audio(GstElement* sink, gpointer self) {
  return static_cast<Media*>(self)->deliver(sink, Track::Audio);
}

GstFlowReturn Media::deliver(GstElement* sink, Track track) {
  GstSample* sample = gst_app_sink_pull_sample(GST_APP_SINK(sink));
  if (!sample) {
    return GST_FLOW_EOS;
  }
  GstBuffer* buffer = gst_sample_get_buffer(sample);
  const GstSegment* segment = gst_sample_get_segment(sample);
  const GstClockTime running =
      gst_segment_to_running_time(segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
  GstMapInfo map;
  if (GST_CLOCK_TIME_IS_VALID(running) && gst_buffer_map(buffer, &map, GST_MAP_READ)) {
    const bool key = !GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT);
    if (track == Track::Video) {
      video_frames_++;
      video_bytes_ += map.size;
      if (key) {
        video_keyframes_++;
      }
    } else {
      audio_frames_++;
    }
    sink_(track, EncodedFrame{map.data, map.size, running / 100, key});
    gst_buffer_unmap(buffer, &map);
  }
  gst_sample_unref(sample);
  return GST_FLOW_OK;
}

void Media::play_talk(const uint8_t* data, size_t size) {
  if (!talk_src_ || size == 0 || talk_off_) {
    return;
  }
  talk_frames_++;
  talk_bytes_ += size;
  GstBuffer* buffer = gst_buffer_new_memdup(data, size);
  // Takes the buffer; nothing to unref here.
  gst_app_src_push_buffer(GST_APP_SRC(talk_src_), buffer);
}

void Media::request_keyframe() {
  {
    std::lock_guard lock(keyframe_lock_);
    const auto now = std::chrono::steady_clock::now();
    if (now - last_keyframe_request_ < std::chrono::milliseconds(250)) {
      return;
    }
    last_keyframe_request_ = now;
  }
  if (!video_sink_) {
    return;
  }
  keyframe_requests_++;
  // Upstream from the appsink, so it reaches x264enc as a request to make the
  // next frame a keyframe - with the headers, which a viewer joining late needs.
  gst_element_send_event(video_sink_,
                         gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
}

void Media::set_video_bitrate(int kbps) {
  if (encoder_) {
    // x264enc's bitrate is one of the properties it takes while playing.
    g_object_set(encoder_, "bitrate", static_cast<guint>(kbps), nullptr);
  }
}

std::optional<std::string> Media::drain(GstElement* pipeline) {
  if (!pipeline) {
    return std::nullopt;
  }
  GstBus* bus = gst_element_get_bus(pipeline);
  std::optional<std::string> error;
  while (GstMessage* message = gst_bus_pop(bus)) {
    switch (GST_MESSAGE_TYPE(message)) {
      case GST_MESSAGE_ERROR: {
        GError* err = nullptr;
        gchar* debug = nullptr;
        gst_message_parse_error(message, &err, &debug);
        if (!error) {
          error = std::format("{}: {}", GST_OBJECT_NAME(message->src), err ? err->message : "error");
        }
        g_clear_error(&err);
        g_free(debug);
        break;
      }
      case GST_MESSAGE_ELEMENT: {
        const GstStructure* s = gst_message_get_structure(message);
        if (s && gst_structure_has_name(s, "level")) {
          // The loudest channel's RMS over the last second. Silence is a very
          // large negative number, which is still an answer: something
          // reached the speaker branch.
          const GValue* rms = gst_structure_get_value(s, "rms");
          double loudest = -INFINITY;
          // level still posts a GValueArray, which GLib has deprecated in
          // favour of nothing level uses yet; a list is read too, for the day
          // it changes.
          G_GNUC_BEGIN_IGNORE_DEPRECATIONS
          if (rms && GST_VALUE_HOLDS_LIST(rms)) {
            for (guint i = 0; i < gst_value_list_get_size(rms); ++i) {
              loudest = std::max(loudest, g_value_get_double(gst_value_list_get_value(rms, i)));
            }
          } else if (rms && G_VALUE_HOLDS(rms, g_value_array_get_type())) {
            GValueArray* array = static_cast<GValueArray*>(g_value_get_boxed(rms));
            for (guint i = 0; array && i < array->n_values; ++i) {
              loudest = std::max(loudest, g_value_get_double(g_value_array_get_nth(array, i)));
            }
          }
          G_GNUC_END_IGNORE_DEPRECATIONS
          if (std::isfinite(loudest)) {
            std::lock_guard lock(level_lock_);
            talk_level_db_ = loudest;
          }
        }
        break;
      }
      default:
        break;
    }
    gst_message_unref(message);
  }
  gst_object_unref(bus);
  return error;
}

std::optional<std::string> Media::poll() {
  if (clock_) {
    g_object_set(clock_, "text", wall_clock_text().c_str(), nullptr);
  }
  // The speaker failing is not a reason to end the call: the picture and the
  // doorbell's own microphone matter more, and a viewer can still see who is
  // there. Talk-back goes, says so once, and the call carries on.
  //
  // Stopped, not freed: play_talk runs on the SDK's thread and may be pushing
  // into the appsrc this instant. The flag turns it away; the elements live
  // until stop().
  if (auto playback_error = drain(playback_); playback_error && !talk_off_.exchange(true)) {
    std::printf("media: the speaker failed (%s); talk-back is off for this call\n",
                playback_error->c_str());
    gst_element_set_state(playback_, GST_STATE_NULL);
  }
  return drain(capture_);
}

MediaCounters Media::counters() const {
  MediaCounters c;
  c.video_frames = video_frames_;
  c.video_keyframes = video_keyframes_;
  c.video_bytes = video_bytes_;
  c.audio_frames = audio_frames_;
  c.talk_frames = talk_frames_;
  c.talk_bytes = talk_bytes_;
  c.keyframe_requests = keyframe_requests_;
  std::lock_guard lock(level_lock_);
  c.talk_level_db = talk_level_db_;
  return c;
}

}  // namespace porch::call
