#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace porch::call {

enum class Mode {
  Call,    // join the storage session and stay until SIGTERM
  Check,   // credentials and the channel only: no camera, no sound card
  DryRun,  // the pipelines only: no AWS at all
};

enum class VideoSource { Camera, Test };
enum class AudioSource { Alsa, Test, None };

// Where a viewer's voice goes. Null decodes it and measures it but plays it
// nowhere - for a machine with no speaker, where "did any arrive" is still the
// question worth answering.
enum class Talkback { Alsa, Null, Off };

struct Options {
  Mode mode = Mode::Call;

  // Where to connect. All of it comes from the server, in viewer-requested,
  // so nothing account-specific is baked into the image.
  std::string channel;
  std::string region;
  std::string thing;
  std::string credentials_endpoint;
  std::string role_alias;

  // This doorbell's key and certificate, the ones the bridge already uses for
  // IoT Core. The call reads them; it never writes or copies them.
  std::string iot_dir = "/etc/porchlight/iot";
  // Five roots of our own, not the system bundle: with the whole bundle the
  // SDK's TLS fails to find an issuer for KVS's chain (tested in WSL, against
  // a bundle that holds both roots that work on their own). See kvs-roots.pem.
  std::string ca_file = "/usr/share/porchlight/kvs-roots.pem";
  // The SDK keeps the channel's endpoints here between calls, which saves two
  // API calls (about a second) on every call after the first. It has to be
  // writable: the root filesystem is not.
  std::string cache_file = "/tmp/porchlight-call.signaling-cache";

  VideoSource video = VideoSource::Camera;
  int width = 640;
  int height = 360;
  int fps = 30;
  int bitrate_kbps = 1500;
  int min_bitrate_kbps = 300;
  int max_bitrate_kbps = 2500;
  // "continuous", "default", or a fixed distance in metres.
  std::string focus = "continuous";
  bool clock = false;

  AudioSource audio = AudioSource::Alsa;
  std::string mic_device = "hw:CARD=wm8960soundcard";
  Talkback talkback = Talkback::Alsa;
  std::string speaker_device = "hw:CARD=wm8960soundcard";
  bool aec = true;
  int opus_bitrate = 32000;

  // How long to keep trying to (re)join before giving up. A budget for a bad
  // network and nothing else: the credentials renew themselves.
  std::chrono::seconds reconnect_timeout{60};
  // How long --dry-run runs before it reports and exits.
  std::chrono::seconds dry_run_seconds{10};
  // The SDK's own: 1 verbose ... 4 warn ... 7 silent.
  int log_level = 4;
  // Where porchlightd listens for how the call is: "live <session>" and
  // "down", a line each (see StatusLine in main.cpp). -1: nobody listens.
  int status_fd = -1;

  // The files inside iot_dir - the bridge's names, not ours.
  std::string certificate_path() const { return iot_dir + "/certificate.pem"; }
  std::string key_path() const { return iot_dir + "/private.key"; }
};

struct ParseResult {
  std::optional<Options> options;
  std::string error;
  bool help = false;
};

// Everything after argv[0]. Every check that can be made without opening a
// device is made here, so a typo fails before the camera is touched.
ParseResult parse_options(const std::vector<std::string>& args);

std::string usage();

}  // namespace porch::call
