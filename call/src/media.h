#pragma once

#include <gst/gst.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

#include "options.h"

namespace porch::call {

enum class Track { Video, Audio };

// One encoded frame, valid only for the duration of the callback.
struct EncodedFrame {
  const uint8_t* data;
  size_t size;
  // The pipeline's running time, in the SDK's 100 ns units. Both tracks come
  // from one pipeline clock, which is what keeps picture and sound together.
  uint64_t pts_100ns;
  bool key;
};

// Every direction, counted where it hands over. A track can look healthy while
// nothing moves; these say what actually crossed each boundary.
struct MediaCounters {
  uint64_t video_frames = 0;
  uint64_t video_keyframes = 0;
  uint64_t video_bytes = 0;
  uint64_t audio_frames = 0;
  uint64_t talk_frames = 0;
  uint64_t talk_bytes = 0;
  uint64_t keyframe_requests = 0;
  std::optional<double> talk_level_db;  // the last second's loudest RMS, when there was any
};

// The two GStreamer pipelines and everything done to them while they run.
// The frame sink is called from GStreamer's streaming threads; everything else
// may be called from any thread.
class Media {
 public:
  using FrameSink = std::function<void(Track, const EncodedFrame&)>;

  Media(Options options, FrameSink sink);
  ~Media();
  Media(const Media&) = delete;
  Media& operator=(const Media&) = delete;

  // Builds both pipelines, applies what the elements actually support, and
  // starts them. On failure says why; every failure here is a configuration
  // one - a missing element, no camera, no sound card - and fails identically
  // the next time.
  bool start(std::string& error);
  void stop();

  // A viewer's voice: one Opus frame from the SDK's receive thread.
  void play_talk(const uint8_t* data, size_t size);

  // A new viewer, or a lost picture: the next frame becomes a keyframe.
  // Requests closer together than a quarter second are one request.
  void request_keyframe();
  void set_video_bitrate(int kbps);

  // Called from the main loop: errors and level messages from both buses, and
  // the clock overlay's text. Returns the first error either pipeline posted.
  std::optional<std::string> poll();

  MediaCounters counters() const;

 private:
  static GstFlowReturn on_video(GstElement* sink, gpointer self);
  static GstFlowReturn on_audio(GstElement* sink, gpointer self);
  GstFlowReturn deliver(GstElement* sink, Track track);
  void configure_camera();
  void tune_dsp();
  void tune_opus();
  std::optional<std::string> drain(GstElement* pipeline);

  Options options_;
  FrameSink sink_;
  GstElement* capture_ = nullptr;
  GstElement* playback_ = nullptr;
  GstElement* encoder_ = nullptr;
  GstElement* video_sink_ = nullptr;
  GstElement* talk_src_ = nullptr;
  GstElement* clock_ = nullptr;

  std::atomic<uint64_t> video_frames_{0};
  std::atomic<uint64_t> video_keyframes_{0};
  std::atomic<uint64_t> video_bytes_{0};
  std::atomic<uint64_t> audio_frames_{0};
  std::atomic<uint64_t> talk_frames_{0};
  std::atomic<uint64_t> talk_bytes_{0};
  std::atomic<uint64_t> keyframe_requests_{0};
  // Set when the speaker pipeline fails: talk-back stops, the call does not.
  std::atomic<bool> talk_off_{false};
  mutable std::mutex level_lock_;
  std::optional<double> talk_level_db_;
  std::mutex keyframe_lock_;
  std::chrono::steady_clock::time_point last_keyframe_request_{};
};

}  // namespace porch::call
