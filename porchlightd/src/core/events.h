#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>

#include "core/types.h"

namespace porch {

struct ButtonPressed {};
struct MotionDetected {};

struct ViewerRequested {
  PeerId peer;
  // Set when the server runs this doorbell's calls through KVS, and said
  // again every minute while anyone watches; absent, the call is LiveKit's.
  std::optional<VideoTarget> video = std::nullopt;
};

// The server's call-end: the last viewer has gone. Only a KVS call is told -
// the LiveKit script sees the room empty for itself.
struct CallEndRequested {};

// porchlight-call's state, from its status line, and Ended when it exits.
struct CallStatus {
  CallState state = CallState::Down;
  std::string session;
};

struct CallEnded {
  PeerId peer;
  std::string reason;
};

struct RecordingFinished {
  EventId event_id;
  std::string path;
  bool ok = false;
  std::chrono::milliseconds duration{0};
  std::uintmax_t bytes = 0;
};

// The recorder's detector has looked at the frames of a motion recording, or
// for the face of whoever rang. At most one per recording, always before its
// RecordingFinished, and possibly never - a recorder that dies says nothing,
// which the core reads as Unknown.
struct DetectionResult {
  EventId event_id;
  Verdict verdict = Verdict::Unknown;
  // Who, as JSON text the recorder has already cut down to known fields: ""
  // when faces were not looked at. The core carries it to the alert and never
  // reads it - a name can be added to an alert, but never decide one.
  std::string faces;
};

struct UploadFinished {
  EventId event_id;
  bool ok = false;
};

struct AlertResult {
  EventId event_id;
  Kind kind = Kind::Motion;
  AlertOutcome outcome = AlertOutcome::Failed;
};

struct ServerOnline {};

// The link is down. `permanent` says no amount of waiting will fix it - the
// credential was refused, another connection of our role took over, or there
// is no credential on the card at all - so the LED asks for a person instead
// of showing the ordinary offline blink. Everything else about being offline
// is unchanged: alerts still queue, clips still wait, and the chime still
// rings, because none of those need the server's permission.
struct ServerOffline {
  bool permanent = false;
};

// The loop arms one timer at Core::next_deadline() and sends this when it
// fires. There is no timer id: the core keeps its own deadlines, which is what
// lets a test drive every timing rule by moving a fake clock.
struct Tick {};

struct Shutdown {};

using Event = std::variant<ButtonPressed, MotionDetected, ViewerRequested, CallEnded,
                           CallEndRequested, CallStatus,
                           RecordingFinished, DetectionResult, UploadFinished, AlertResult,
                           ServerOnline,
                           ServerOffline, Tick, Shutdown>;

}  // namespace porch
