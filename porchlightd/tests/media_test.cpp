// What the daemon runs to bring up a call. build_call_command is exported for
// the same reason build_pipeline is: it is the one part of the live call that
// can be checked without a camera, a sound card, a network or a Pi - and one of
// the things asserted here is a security property rather than a preference.

#include "io/script_media.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

namespace porch {
namespace {

bool has(const std::vector<std::string>& args, const std::string& want) {
  return std::find(args.begin(), args.end(), want) != args.end();
}

bool contains(const std::vector<std::string>& args, const std::string& want) {
  return std::any_of(args.begin(), args.end(),
                     [&](const std::string& arg) { return arg.find(want) != std::string::npos; });
}

// The value after a flag, or "" when the flag is absent or last.
std::string value_of(const std::vector<std::string>& args, const std::string& flag) {
  const auto it = std::find(args.begin(), args.end(), flag);
  if (it == args.end() || it + 1 == args.end()) {
    return "";
  }
  return *(it + 1);
}

VideoTarget kvs_channel() {
  return {"porchlight-porch-1", "eu-west-1", "abc.credentials.iot.eu-west-1.amazonaws.com",
          "porchlight-doorbell-video"};
}

std::vector<std::string> call_command(const MediaConfig& media) {
  return build_call_command(media, "porch-1", kvs_channel());
}

TEST(CallCommand, RunsPorchlightCallToTheServersChannelAsThisThing) {
  const auto args = call_command(MediaConfig{});
  EXPECT_EQ(args.front(), "/usr/bin/porchlight-call");
  EXPECT_EQ(value_of(args, "--channel"), "porchlight-porch-1");
  EXPECT_EQ(value_of(args, "--region"), "eu-west-1");
  EXPECT_EQ(value_of(args, "--thing"), "porch-1");
  EXPECT_EQ(value_of(args, "--credentials-endpoint"), "abc.credentials.iot.eu-west-1.amazonaws.com");
  EXPECT_EQ(value_of(args, "--role-alias"), "porchlight-doorbell-video");
}

TEST(CallCommand, TellsTheCallWhereToSayHowItIs) {
  EXPECT_EQ(value_of(call_command(MediaConfig{}), "--status-fd"), std::to_string(kCallStatusFd));
}

// The call's credentials come from the IoT certificate on this doorbell; the
// device credential has no business on its command line, as a path or not.
// Arguments are world-readable in /proc.
TEST(CallCommand, CarriesNoCredential) {
  const auto args = call_command(MediaConfig{});
  EXPECT_FALSE(contains(args, "credential-file"));
  EXPECT_FALSE(contains(args, "/etc/porchlight/credential"));
  EXPECT_FALSE(contains(args, "pl_"));
  EXPECT_FALSE(has(args, "--url"));
}

// porchlight-call takes one WIDTHxHEIGHT, not two numbers.
TEST(CallCommand, FormatsTheSizeTheWayTheCallParsesIt) {
  MediaConfig media;
  media.width = 640;
  media.height = 360;
  EXPECT_EQ(value_of(call_command(media), "--size"), "640x360");
}

// One card, a few centimetres apart. Off is a deliberate choice and has to look
// like one on the command line.
TEST(CallCommand, EchoCancellationIsOnUnlessItIsTurnedOff) {
  EXPECT_EQ(value_of(call_command(MediaConfig{}), "--aec"), "on");
  MediaConfig media;
  media.echo_cancel = false;
  EXPECT_EQ(value_of(call_command(media), "--aec"), "off");
}

TEST(CallCommand, TalkbackOffIsSaidRatherThanLeftOut) {
  MediaConfig media;
  media.talkback = false;
  const auto args = call_command(media);
  EXPECT_EQ(value_of(args, "--talkback"), "off");
  EXPECT_FALSE(has(args, "--speaker-device"));
  media.talkback = true;
  EXPECT_EQ(value_of(call_command(media), "--talkback"), "alsa");
}

// --focus on videotestsrc and --mic-device with no microphone describe nothing,
// and an argument that describes nothing is one to be read wrongly later.
TEST(CallCommand, SendsOnlyWhatTheSourcesNeed) {
  MediaConfig media;
  media.video_source = "test";
  media.audio_source = "none";
  const auto args = call_command(media);
  EXPECT_FALSE(has(args, "--focus"));
  EXPECT_FALSE(has(args, "--mic-device"));
  EXPECT_EQ(value_of(args, "--video"), "test");
  EXPECT_EQ(value_of(args, "--audio"), "none");
}

TEST(CallCommand, SendsFocusAndMicWhenTheyApply) {
  MediaConfig media;  // defaults: the camera and the real microphone
  media.focus = "1.5";
  media.mic_device = "hw:CARD=wm8960soundcard";
  const auto args = call_command(media);
  EXPECT_EQ(value_of(args, "--focus"), "1.5");
  EXPECT_EQ(value_of(args, "--mic-device"), "hw:CARD=wm8960soundcard");
}

// The daemon starts a call, not a diagnostic. Either of these would exit
// without ever joining, and the viewer would wait for a picture that was
// never coming while the journal said everything had gone well.
TEST(CallCommand, NeverRunsTheDiagnosticModes) {
  const auto args = call_command(MediaConfig{});
  EXPECT_FALSE(has(args, "--check"));
  EXPECT_FALSE(has(args, "--dry-run"));
}

// A call that meets a bad minute should sit through it rather than end,
// because the person watching is still standing there.
TEST(CallCommand, CarriesHowLongACallMayKeepTryingToRejoin) {
  MediaConfig media;
  media.reconnect_timeout = std::chrono::seconds{90};
  EXPECT_EQ(value_of(call_command(media), "--reconnect-timeout"), "90");
}

TEST(CallCommand, ProgramComesFromTheConfig) {
  MediaConfig media;
  media.call_program = "/data/kvs-test/bin/porchlight-call";
  EXPECT_EQ(call_command(media).front(), "/data/kvs-test/bin/porchlight-call");
}

}  // namespace
}  // namespace porch
