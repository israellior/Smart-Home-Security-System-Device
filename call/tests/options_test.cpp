#include <gtest/gtest.h>

#include "options.h"

namespace porch::call {
namespace {

std::vector<std::string> call_args() {
  return {"--channel", "porchlight-porch-2", "--region", "eu-west-1", "--thing", "porch-2",
          "--credentials-endpoint", "abc123.credentials.iot.eu-west-1.amazonaws.com",
          "--role-alias", "porchlight-doorbell-video"};
}

ParseResult with(std::vector<std::string> extra) {
  auto args = call_args();
  args.insert(args.end(), extra.begin(), extra.end());
  return parse_options(args);
}

TEST(Options, AFullCallLineParsesWithTheDefaultsTheDoorbellNeeds) {
  const ParseResult r = parse_options(call_args());
  ASSERT_TRUE(r.options) << r.error;
  const Options& o = *r.options;
  EXPECT_EQ(o.mode, Mode::Call);
  EXPECT_EQ(o.channel, "porchlight-porch-2");
  EXPECT_EQ(o.video, VideoSource::Camera);
  EXPECT_EQ(o.width, 640);
  EXPECT_EQ(o.height, 360);
  EXPECT_EQ(o.bitrate_kbps, 1500);
  EXPECT_TRUE(o.aec);
  EXPECT_EQ(o.talkback, Talkback::Alsa);
}

// The bridge writes these; a different name here is a call that cannot find
// the doorbell's own key.
TEST(Options, TheKeyFilesAreTheBridgesNames) {
  Options o;
  EXPECT_EQ(o.certificate_path(), "/etc/porchlight/iot/certificate.pem");
  EXPECT_EQ(o.key_path(), "/etc/porchlight/iot/private.key");
}

TEST(Options, EveryPartOfWhereToConnectIsRequiredForACall) {
  for (const char* name : {"--channel", "--region", "--thing", "--credentials-endpoint", "--role-alias"}) {
    auto args = call_args();
    for (size_t i = 0; i < args.size(); i += 2) {
      if (args[i] == name) {
        args.erase(args.begin() + i, args.begin() + i + 2);
        break;
      }
    }
    const ParseResult r = parse_options(args);
    EXPECT_FALSE(r.options) << name;
    EXPECT_NE(r.error.find(name), std::string::npos) << r.error;
  }
}

TEST(Options, ADryRunNeedsNoneOfIt) {
  const ParseResult r = parse_options({"--dry-run", "--video", "test", "--audio", "test"});
  ASSERT_TRUE(r.options) << r.error;
  EXPECT_EQ(r.options->mode, Mode::DryRun);
}

// They end up in URLs and an IAM resource name, where a bad one fails far away.
TEST(Options, NamesThatCannotBeWhatTheyClaimAreRefused) {
  EXPECT_FALSE(with({"--channel", "porch/other"}).options);
  EXPECT_FALSE(with({"--channel", "has space"}).options);
  EXPECT_FALSE(with({"--region", "Ireland"}).options);
  EXPECT_FALSE(with({"--thing", "porch-2;rm"}).options);
  EXPECT_FALSE(with({"--credentials-endpoint", "https://x.example"}).options);
  EXPECT_TRUE(with({"--region", "us-east-1"}).options);
}

TEST(Options, SizesMustBeEvenAndSane) {
  EXPECT_TRUE(with({"--size", "1280x720"}).options);
  EXPECT_FALSE(with({"--size", "641x360"}).options);
  EXPECT_FALSE(with({"--size", "640"}).options);
  EXPECT_FALSE(with({"--size", "32x32"}).options);
  EXPECT_FALSE(with({"--size", "3840x2160"}).options);
}

TEST(Options, BitratesMustBeInOrder) {
  EXPECT_TRUE(with({"--min-bitrate-kbps", "500", "--bitrate-kbps", "800", "--max-bitrate-kbps", "900"}).options);
  const ParseResult r = with({"--bitrate-kbps", "200"});  // below the default minimum
  EXPECT_FALSE(r.options);
  EXPECT_NE(r.error.find("min <= start <= max"), std::string::npos) << r.error;
}

TEST(Options, FocusIsAModeOrAPositiveDistance) {
  EXPECT_TRUE(with({"--focus", "continuous"}).options);
  EXPECT_TRUE(with({"--focus", "default"}).options);
  EXPECT_TRUE(with({"--focus", "1.5"}).options);
  EXPECT_FALSE(with({"--focus", "0"}).options);
  EXPECT_FALSE(with({"--focus", "-1"}).options);
  EXPECT_FALSE(with({"--focus", "far"}).options);
}

TEST(Options, ChoicesAreChecked) {
  EXPECT_FALSE(with({"--video", "webcam"}).options);
  EXPECT_FALSE(with({"--aec", "maybe"}).options);
  const ParseResult off = with({"--aec", "off", "--talkback", "null", "--audio", "none"});
  ASSERT_TRUE(off.options) << off.error;
  EXPECT_FALSE(off.options->aec);
  EXPECT_EQ(off.options->talkback, Talkback::Null);
  EXPECT_EQ(off.options->audio, AudioSource::None);
}

// porchlightd hands over a pipe for the call's state; the standard streams
// are not one, and with none given nobody is told.
TEST(Options, TheStatusLineIsADescriptorOfItsOwn) {
  EXPECT_EQ(parse_options(call_args()).options->status_fd, -1);
  const ParseResult r = with({"--status-fd", "3"});
  ASSERT_TRUE(r.options) << r.error;
  EXPECT_EQ(r.options->status_fd, 3);
  EXPECT_FALSE(with({"--status-fd", "1"}).options);
  EXPECT_FALSE(with({"--status-fd", "three"}).options);
}

TEST(Options, UnknownAndIncompleteArgumentsSayWhich) {
  ParseResult r = with({"--colour", "red"});
  EXPECT_NE(r.error.find("--colour"), std::string::npos);
  r = with({"--fps"});
  EXPECT_NE(r.error.find("--fps needs a value"), std::string::npos);
  r = with({"--fps", "200"});
  EXPECT_NE(r.error.find("--fps"), std::string::npos);
}

TEST(Options, HelpIsNotAnError) {
  const ParseResult r = parse_options({"--help"});
  EXPECT_TRUE(r.help);
  EXPECT_FALSE(usage().empty());
}

}  // namespace
}  // namespace porch::call
