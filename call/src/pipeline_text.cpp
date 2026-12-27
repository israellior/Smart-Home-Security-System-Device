#include "pipeline_text.h"

#include <format>

namespace porch::call {
namespace {

// webrtcdsp works in S16LE and wants its buffers at the rate its probe sees, so
// the caps are pinned on both sides of the canceller rather than left open.
// 48 kHz because Opus is natively 48 kHz: there is exactly one resample, from
// whatever the card offers to this.
constexpr const char* kAudioCaps =
    "audio/x-raw,format=S16LE,rate=48000,channels=1,layout=interleaved";

std::string video_source(const Options& o) {
  if (o.video == VideoSource::Test) {
    // A moving pattern, so a frozen picture is obvious at a glance rather than
    // looking like a still that arrived correctly.
    return "videotestsrc name=camera is-live=true pattern=ball animation-mode=running-time";
  }
  // The sensor mode and the focus are set by the runtime, not here: both are
  // properties a given libcamerasrc may not have, and a property missing from
  // a launch string takes the whole pipeline down.
  return "libcamerasrc name=camera";
}

std::string mic_source(const Options& o) {
  if (o.audio == AudioSource::Test) {
    // One short beep a second. A dropout is audible as a missed beat, which a
    // steady tone hides completely - and a tone is unbearable within a minute.
    return "audiotestsrc name=mic is-live=true wave=ticks freq=880";
  }
  // Quoted: the device name has an '=' of its own (hw:CARD=...). alsasrc's
  // default 200 ms ring buffer is 200 ms of delay bought for nothing; 40 ms
  // read in 10 ms slices is plenty of headroom.
  return std::format(R"(alsasrc name=mic device="{}" buffer-time=40000 latency-time=10000)",
                     o.mic_device);
}

}  // namespace

bool uses_echo_cancel(const Options& o) {
  return o.aec && o.audio != AudioSource::None && o.talkback != Talkback::Off;
}

std::string capture_description(const Options& o) {
  std::string d = video_source(o);
  // I420 is what the Pi's ISP produces directly and what x264 takes, so the
  // converter below is a passthrough at the sizes we use. The leaky queue is
  // what stops latency growing when the encoder falls behind: it drops the
  // *oldest* frame, so a slow encoder costs frames rather than a picture that
  // drifts further behind the sound every second.
  d += std::format(
      " ! video/x-raw,format=I420,width={},height={},framerate={}/1"
      " ! queue max-size-buffers=2 leaky=downstream",
      o.width, o.height, o.fps);
  if (o.clock) {
    // The Pi's wall clock to the millisecond, set by the runtime every 50 ms.
    // A measuring instrument, not a feature: off unless asked for, because it
    // re-renders text twenty times a second on the CPU that is also encoding.
    d += R"( ! textoverlay name=clock font-desc="Mono 18" halignment=left valignment=top)"
         " xpad=12 ypad=12 shaded-background=true";
  }
  // The same x264 settings as the recorder (tune=zerolatency,
  // speed-preset=ultrafast) - the Pi's hardware encoder stalls when fed by
  // libcamerasrc. A keyframe at least every two seconds bounds how long a
  // viewer who missed one waits, and a picture-loss request forces one sooner.
  //
  // constrained-baseline is not a preference: KVS's storage session takes
  // H.264 profile 42e01f and nothing else.
  d += std::format(
      " ! videoconvert ! video/x-raw,format=I420"
      " ! x264enc name=encoder tune=zerolatency speed-preset=ultrafast bitrate={}"
      " key-int-max={} bframes=0 byte-stream=true"
      " ! video/x-h264,stream-format=byte-stream,alignment=au,profile=constrained-baseline"
      // drop=false: a dropped H.264 frame makes every frame after it
      // undecodable until the next keyframe. Frames are handed over in the
      // appsink's callback as they come, so nothing queues here; if anything
      // ever backs up, the leaky queue before the encoder is where to lose it.
      " ! appsink name=video max-buffers=4 drop=false sync=false",
      o.bitrate_kbps, o.fps * 2);

  if (o.audio != AudioSource::None) {
    d += " " + mic_source(o);
    d += std::format(
        " ! queue max-size-time=100000000 leaky=downstream"
        " ! audioconvert ! audioresample ! {}",
        kAudioCaps);
    if (uses_echo_cancel(o)) {
      // webrtcdsp finds its probe by element name; see playback_description.
      d += " ! webrtcdsp name=aec probe=aecprobe";
    }
    // 20 ms frames: what the SDK's packetizer and the browsers expect.
    d += std::format(
        " ! audioconvert ! opusenc name=opus bitrate={} frame-size=20"
        " ! appsink name=audio max-buffers=16 drop=false sync=false",
        o.opus_bitrate);
  }
  return d;
}

std::string playback_description(const Options& o) {
  if (o.talkback == Talkback::Off) {
    return {};
  }
  // What arrives is Opus, one frame per push, already reordered by the SDK's
  // jitter buffer. The caps say how to read it without an Opus header:
  // channel-mapping-family=0 is plain mono-or-stereo, and two channels decode
  // either. Quoted, because caps have commas of their own.
  //
  // do-timestamp stamps each buffer against the pipeline clock as it is
  // pushed, which is what keeps a push-to-talk gap from reading as a timestamp
  // discontinuity. plc=true lets the decoder conceal a lost frame rather than
  // click.
  std::string d =
      R"(appsrc name=talk is-live=true format=time do-timestamp=true)"
      R"( caps="audio/x-opus,channel-mapping-family=0,rate=48000,channels=2")"
      " ! queue max-size-time=200000000"
      " ! opusdec plc=true";
  // No caps pinned between here and the card: the converters negotiate what
  // the card takes. The WM8960, opened directly as hw:, refuses mono - pinning
  // it, as the capture side is, failed on the Pi with "Internal data stream
  // error" the moment the first frame arrived. The LiveKit call before this
  // one left it open for the same reason.
  d += " ! audioconvert ! audioresample";
  if (uses_echo_cancel(o)) {
    // What the speaker is about to play, shown to the canceller so it can take
    // it back out of the microphone beside it.
    d += " ! webrtcechoprobe name=aecprobe";
  }
  d += " ! level name=talklevel interval=1000000000 post-messages=true";
  if (o.talkback == Talkback::Null) {
    return d + " ! fakesink name=speaker async=false sync=false";
  }
  // async=false is what makes this pipeline startable at all: a sink normally
  // waits to preroll on a first buffer, and the first buffer arrives only when
  // somebody talks, which may be never.
  //
  // sync=false is what makes it audible. Every buffer is a few milliseconds
  // late by the time it crosses the queue and the converters, and a syncing
  // sink discards late samples silently - on the first real run in September
  // the level meter read -15 dBFS of speech while the speaker played nothing.
  return d + std::format(
                 R"( ! alsasink name=speaker async=false sync=false device="{}")"
                 " buffer-time=40000 latency-time=10000",
                 o.speaker_device);
}

}  // namespace porch::call
