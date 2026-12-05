#pragma once

#include <ostream>
#include <string>

namespace porch {

using EventId = std::string;
using PeerId = std::string;

enum class Kind { Motion, Ring };

// In priority order as the core resolves them, highest first. A single
// enumerator has to stand for the whole device state, so the order here is the
// rule: a ring outranks a live call, which outranks a recording.
//
// Fault and Offline are both "the server is not hearing us", split because the
// answer to them is different: Offline passes on its own when the network
// comes back, and Fault never does - the credential was refused, or something
// else took our place, and somebody has to walk up to the device. A doorbell
// has one LED and no screen, so that distinction has nowhere else to live.
enum class LedPattern { Ring, Live, Recording, Fault, Offline, Idle, Off };

// What the server said about an alert, which is not the same question as
// whether the send worked. A rejection is permanent and must not be retried; a
// failure is the link, and must be.
enum class AlertOutcome { Delivered, Rejected, Failed };

// What the camera made of a motion trigger. Three answers, not two, and the
// third is the one that matters: Unknown means the detector could not judge -
// it broke, it was too slow, the picture was too dark, the recording ended
// first - and it is treated exactly like Person. Only a NoPerson that was
// earned by looking at enough bright frames is allowed to silence an alert,
// because a doorbell that quietly stops alerting is worse than one that alerts
// for the cat.
enum class Verdict { Person, NoPerson, Unknown };

// Where a live call goes when this doorbell runs it through Amazon KVS: the
// server's `video` in viewer-requested. Names, never credentials - the call
// gets its own from this doorbell's IoT certificate.
struct VideoTarget {
  std::string channel;
  std::string region;
  std::string credentials_endpoint;
  std::string role_alias;

  bool operator==(const VideoTarget&) const = default;
};

// How a KVS call stands: what porchlight-call says on its status line, and
// Ended once it has exited. Passed to the server, which joins viewers only to
// a live doorbell.
enum class CallState { Live, Down, Ended };

inline const char* to_string(Kind kind) {
  switch (kind) {
    case Kind::Motion: return "motion";
    case Kind::Ring: return "ring";
  }
  return "?";
}

inline const char* to_string(LedPattern pattern) {
  switch (pattern) {
    case LedPattern::Ring: return "ring";
    case LedPattern::Live: return "live";
    case LedPattern::Recording: return "recording";
    case LedPattern::Fault: return "fault";
    case LedPattern::Offline: return "offline";
    case LedPattern::Idle: return "idle";
    case LedPattern::Off: return "off";
  }
  return "?";
}

inline const char* to_string(AlertOutcome outcome) {
  switch (outcome) {
    case AlertOutcome::Delivered: return "delivered";
    case AlertOutcome::Rejected: return "rejected";
    case AlertOutcome::Failed: return "failed";
  }
  return "?";
}

inline const char* to_string(Verdict verdict) {
  switch (verdict) {
    case Verdict::Person: return "person";
    case Verdict::NoPerson: return "no-person";
    case Verdict::Unknown: return "unknown";
  }
  return "?";
}

// So a failing test prints "ring" rather than an integer.
inline const char* to_string(CallState state) {
  switch (state) {
    case CallState::Live: return "live";
    case CallState::Down: return "down";
    case CallState::Ended: return "ended";
  }
  return "?";
}

inline std::ostream& operator<<(std::ostream& out, Kind kind) { return out << to_string(kind); }
inline std::ostream& operator<<(std::ostream& out, LedPattern p) { return out << to_string(p); }
inline std::ostream& operator<<(std::ostream& out, AlertOutcome o) { return out << to_string(o); }
inline std::ostream& operator<<(std::ostream& out, Verdict v) { return out << to_string(v); }
inline std::ostream& operator<<(std::ostream& out, CallState s) { return out << to_string(s); }

}  // namespace porch
