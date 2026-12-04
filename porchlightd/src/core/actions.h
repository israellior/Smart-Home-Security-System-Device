#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <variant>

#include "core/clock.h"
#include "core/types.h"

namespace porch {

struct SetLed {
  LedPattern pattern = LedPattern::Off;
};

struct PlayChime {};

struct SendAlert {
  EventId event_id;
  Kind kind = Kind::Motion;
  // When the sensor fired, not when this was emitted: an alert held through an
  // outage still reports the time of the event. Steady, so the server link
  // converts it to wall-clock as it sends.
  TimePoint triggered_at;
  // The detector's faces, as JSON text, or "" - see DetectionResult.
  std::string faces;
};

struct StartRecording {
  EventId event_id;
  std::chrono::seconds seconds{0};
  // How long the recorder's detector may look for a person before it is
  // allowed to say there is none. Zero means do not look at all: a ring needs
  // no proof that somebody is there, and neither does a device with detection
  // turned off. The core waits a little longer than this for the answer.
  std::chrono::seconds detect_for{0};
  // A ring's recording, with faces on: look only for who, for this long, and
  // never for whether - a ring is its own proof. Zero for everything else.
  std::chrono::seconds ring_faces{0};
};

struct StopRecording {};

// Everything the confirm at the end of the upload has to state, because only
// the core knows any of it once the recorder has let go of the file. The
// uploader writes it beside the clip as a sidecar and then sends it; see
// docs/protocol.md.
struct UploadClip {
  EventId event_id;
  std::string path;
  Kind kind = Kind::Motion;
  // As on SendAlert: when the sensor fired, steady, converted to wall clock as
  // it goes out. A clip uploaded after an hour offline still says when the
  // person was at the door.
  TimePoint triggered_at;
  std::chrono::milliseconds duration{0};
  // The clip is shorter than the length that was asked for, because something
  // stopped it early - a viewer arriving, or the daemon shutting down. It is
  // playable either way, and a UI should say so.
  bool partial = false;
};

// A clip that will never be uploaded: the recorder failed, or a viewer cut it
// so short there is nothing worth keeping. Someone still has to delete it.
struct DiscardClip {
  EventId event_id;
  std::string path;
};

// `video` set: porchlight-call, to that KVS channel. Absent: webrtc-video.py.
struct StartCall {
  PeerId peer;
  std::optional<VideoTarget> video = std::nullopt;
};

struct StopCall {};

// The KVS call's state, for the server.
struct ReportCallStatus {
  CallState state = CallState::Down;
  std::string session;
};

using Action = std::variant<SetLed, PlayChime, SendAlert, StartRecording, StopRecording, UploadClip,
                            DiscardClip, StartCall, StopCall, ReportCallStatus>;

}  // namespace porch
