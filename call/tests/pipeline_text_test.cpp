#include <gtest/gtest.h>

#include "pipeline_text.h"

namespace porch::call {
namespace {

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

Options camera() {
  Options o;
  o.mode = Mode::DryRun;
  return o;
}

// KVS's storage session takes H.264 profile 42e01f and nothing else.
TEST(Pipeline, VideoIsConstrainedBaselineH264InAccessUnits) {
  const std::string d = capture_description(camera());
  EXPECT_TRUE(has(d, "video/x-h264,stream-format=byte-stream,alignment=au,profile=constrained-baseline")) << d;
  EXPECT_TRUE(has(d, "bframes=0")) << d;
}

TEST(Pipeline, TheEncoderIsTheRecordersX264WithAKeyframeEveryTwoSeconds) {
  Options o = camera();
  o.fps = 25;
  o.bitrate_kbps = 1200;
  const std::string d = capture_description(o);
  EXPECT_TRUE(has(d, "x264enc name=encoder tune=zerolatency speed-preset=ultrafast bitrate=1200")) << d;
  EXPECT_TRUE(has(d, "key-int-max=50")) << d;
  EXPECT_TRUE(has(d, "framerate=25/1")) << d;
}

// A dropped H.264 frame breaks every frame after it until the next keyframe.
TEST(Pipeline, EncodedFramesAreNeverDroppedAtTheHandover) {
  const std::string d = capture_description(camera());
  EXPECT_TRUE(has(d, "appsink name=video max-buffers=4 drop=false")) << d;
  EXPECT_TRUE(has(d, "appsink name=audio max-buffers=16 drop=false")) << d;
  // The place to lose a frame is before the encoder, oldest first.
  EXPECT_TRUE(has(d, "queue max-size-buffers=2 leaky=downstream")) << d;
}

// Set by the runtime only if the element has them; in a launch string a
// missing property takes the pipeline down.
TEST(Pipeline, CameraPropertiesAreNotInTheLaunchString) {
  const std::string d = capture_description(camera());
  EXPECT_TRUE(has(d, "libcamerasrc name=camera ! video/x-raw,format=I420,width=640,height=360")) << d;
  EXPECT_FALSE(has(d, "sensor-config")) << d;
  EXPECT_FALSE(has(d, "af-mode")) << d;
}

TEST(Pipeline, TestSourcesWhenAskedFor) {
  Options o = camera();
  o.video = VideoSource::Test;
  o.audio = AudioSource::Test;
  const std::string d = capture_description(o);
  EXPECT_TRUE(has(d, "videotestsrc name=camera is-live=true")) << d;
  EXPECT_TRUE(has(d, "audiotestsrc name=mic is-live=true wave=ticks")) << d;
  EXPECT_FALSE(has(d, "libcamerasrc")) << d;
}

TEST(Pipeline, TheMicrophoneDeviceIsQuotedBecauseItHasAnEqualsSign) {
  const std::string d = capture_description(camera());
  EXPECT_TRUE(has(d, R"(alsasrc name=mic device="hw:CARD=wm8960soundcard" buffer-time=40000 latency-time=10000)")) << d;
}

TEST(Pipeline, TheClockIsOnlyThereWhenAskedFor) {
  Options o = camera();
  EXPECT_FALSE(has(capture_description(o), "textoverlay"));
  o.clock = true;
  EXPECT_TRUE(has(capture_description(o), "textoverlay name=clock"));
}

TEST(Pipeline, OpusInTwentyMillisecondFrames) {
  Options o = camera();
  o.opus_bitrate = 24000;
  const std::string d = capture_description(o);
  EXPECT_TRUE(has(d, "opusenc name=opus bitrate=24000 frame-size=20")) << d;
}

TEST(Pipeline, NoMicrophoneMeansNoAudioBranchAtAll) {
  Options o = camera();
  o.audio = AudioSource::None;
  const std::string d = capture_description(o);
  EXPECT_FALSE(has(d, "opusenc")) << d;
  EXPECT_FALSE(has(d, "webrtcdsp")) << d;
}

// webrtcdsp waits for its probe, and the probe lives on the way back.
TEST(Pipeline, EchoCancellationOnlyWhenItsProbeCanExist) {
  Options o = camera();
  EXPECT_TRUE(uses_echo_cancel(o));
  EXPECT_TRUE(has(capture_description(o), "webrtcdsp name=aec probe=aecprobe"));
  EXPECT_TRUE(has(playback_description(o), "webrtcechoprobe name=aecprobe"));

  o.talkback = Talkback::Off;
  EXPECT_FALSE(uses_echo_cancel(o));
  EXPECT_FALSE(has(capture_description(o), "webrtcdsp"));

  o = camera();
  o.aec = false;
  EXPECT_FALSE(has(capture_description(o), "webrtcdsp"));
  EXPECT_FALSE(has(playback_description(o), "webrtcechoprobe"));
}

TEST(Pipeline, NoTalkbackMeansNoPlaybackPipeline) {
  Options o = camera();
  o.talkback = Talkback::Off;
  EXPECT_TRUE(playback_description(o).empty());
}

// The two lessons from September: a sink that waits to preroll never starts,
// and a syncing one discards every late buffer silently.
TEST(Pipeline, TheSpeakerNeitherWaitsToPrerollNorSyncs) {
  const std::string d = playback_description(camera());
  EXPECT_TRUE(has(d, R"(alsasink name=speaker async=false sync=false device="hw:CARD=wm8960soundcard")")) << d;
  EXPECT_TRUE(has(d, "opusdec plc=true")) << d;
  EXPECT_TRUE(has(d, "level name=talklevel")) << d;
}

// The WM8960 opened as hw: refuses mono, so nothing may pin the format on the
// way to it - found on the Pi, where pinning it failed the speaker pipeline.
TEST(Pipeline, NothingPinsTheFormatOnTheWayToTheSpeaker) {
  const std::string d = playback_description(camera());
  EXPECT_FALSE(has(d, "audio/x-raw")) << d;
  EXPECT_TRUE(has(d, "opusdec plc=true ! audioconvert ! audioresample ! webrtcechoprobe")) << d;
}

TEST(Pipeline, ANullSpeakerMeasuresButPlaysNothing) {
  Options o = camera();
  o.talkback = Talkback::Null;
  const std::string d = playback_description(o);
  EXPECT_TRUE(has(d, "fakesink name=speaker async=false sync=false")) << d;
  EXPECT_TRUE(has(d, "level name=talklevel")) << d;
  EXPECT_FALSE(has(d, "alsasink")) << d;
}

}  // namespace
}  // namespace porch::call
