#include "core/core.h"

#include <algorithm>
#include <utility>

namespace porch {
namespace {

template <class... Ts>
struct overloaded : Ts... {
  using Ts::operator()...;
};
template <class... Ts>
overloaded(Ts...) -> overloaded<Ts...>;

}  // namespace

Core::Core(Policy policy, IdSource& ids)
    : policy_(std::move(policy)),
      ids_(ids),
      alerts_(policy_),
      upload_backoff_(policy_.retry_backoff_initial, policy_.retry_backoff_max) {}

std::vector<Action> Core::handle(const Event& event, TimePoint now) {
  std::vector<Action> out;
  lapse(now);

  // Deliberately no generic fallback: a new event type must fail to compile
  // here rather than be silently ignored.
  std::visit(overloaded{
                 [&](const ButtonPressed&) { on_button(now, out); },
                 [&](const MotionDetected&) { on_motion(now, out); },
                 [&](const ViewerRequested& e) { on_viewer(e, now, out); },
                 [&](const CallEnded& e) { on_call_ended(e); },
                 [&](const CallEndRequested&) { on_call_end_requested(out); },
                 [&](const CallStatus& e) { on_call_status(e, out); },
                 [&](const RecordingFinished& e) { on_recording_finished(e, now, out); },
                 [&](const DetectionResult& e) { on_detection(e, now, out); },
                 [&](const UploadFinished& e) { on_upload_finished(e, now); },
                 [&](const AlertResult& e) { alerts_.on_result(e.event_id, e.kind, e.outcome, now); },
                 [&](const ServerOnline&) {
                   server_online_ = true;
                   server_fault_ = false;
                 },
                 [&](const ServerOffline& e) { on_server_offline(e, now); },
                 [&](const Tick&) {},
                 [&](const Shutdown&) { on_shutdown(out); },
             },
             event);

  check_verdict_deadline(now, out);
  check_call_deadline(now, out);
  pump_alerts(now, out);
  pump_uploads(now, out);
  update_led(out);
  return out;
}

std::optional<TimePoint> Core::next_deadline() const {
  if (shutting_down_) {
    return std::nullopt;
  }
  std::optional<TimePoint> earliest;
  const auto consider = [&earliest](std::optional<TimePoint> candidate) {
    if (candidate && (!earliest || *candidate < *earliest)) {
      earliest = candidate;
    }
  };
  consider(motion_cooldown_until_);
  consider(press_window_until_);
  consider(ring_led_until_);
  consider(alerts_.next_deadline());
  consider(upload_retry_after_);
  if (recording_event_ && recording_event_->awaiting_verdict) {
    consider(recording_event_->verdict_due);
  }
  if (kvs_call_ && !kvs_call_stopping_) {
    consider(kvs_call_until_);
  }
  return earliest;
}

void Core::lapse(TimePoint now) {
  if (motion_cooldown_until_ && now >= *motion_cooldown_until_) {
    motion_cooldown_until_.reset();
  }
  if (press_window_until_ && now >= *press_window_until_) {
    press_window_until_.reset();
  }
  if (ring_led_until_ && now >= *ring_led_until_) {
    ring_led_until_.reset();
  }
}

void Core::on_motion(TimePoint now, std::vector<Action>& out) {
  if (shutting_down_ || motion_cooldown_until_) {
    return;
  }
  motion_cooldown_until_ = now + policy_.motion_cooldown;

  // A recording already running covers this motion, and a second alert moments
  // after the first one is noise rather than information.
  if (recording_ != RecordingState::Idle) {
    return;
  }
  // Only with nobody watching. During a call the camera belongs to the call,
  // so there is nothing to look with, and the alert goes out unjudged as it
  // always did.
  if (policy_.person_detection && viewers_.empty()) {
    watch_for_person(now, out);
    return;
  }
  trigger(Kind::Motion, now, viewers_.empty(), out);
}

void Core::on_button(TimePoint now, std::vector<Action>& out) {
  if (shutting_down_) {
    return;
  }
  // First, and unconditional. The chime is local, so it does not wait for the
  // server, a cooldown, or anything else that can be queued or refused.
  out.push_back(PlayChime{});
  ring_led_until_ = now + policy_.ring_led;

  if (press_window_until_) {
    return;  // one alert per window, but every press rings
  }
  press_window_until_ = now + policy_.press_dedup_window;

  // The camera said nobody and the recording is still flushing. That clip was
  // about to be thrown away, and it is the one that shows who just pressed.
  const bool rescuable = recording_event_ && recording_event_->unwanted;
  if ((recording_ == RecordingState::Active || rescuable) && recording_event_) {
    if (recording_event_->kind == Kind::Motion) {
      // The same event becomes a ring. One id, one clip, one row on the
      // server, notified as a ring because somebody is at the door. The
      // trigger time is not raised with it: the clip still starts where the
      // motion did, which is the moment its first frame shows.
      //
      // A press is the proof the detector was looking for, so a motion alert
      // still being held back is never sent at all - the ring replaces it.
      ActiveEvent& event = *recording_event_;
      event.kind = Kind::Ring;
      event.unwanted = false;
      event.alert_at = now;
      // Still looking, with faces on: the ring waits for who as well, but no
      // longer than a ring on its own would.
      if (event.awaiting_verdict && policy_.ring_face_wait > std::chrono::seconds::zero()) {
        event.verdict_due = std::min(event.verdict_due, now + policy_.ring_face_wait);
        return;
      }
      event.awaiting_verdict = false;
      // Whatever the motion already found - the usual case, since the PIR
      // sees a visitor before the button does.
      alerts_.push({event.id, Kind::Ring, now, event.faces});
      pump_alerts(now, out);
    }
    return;  // one recording per event, whichever way it started
  }

  trigger(Kind::Ring, now, viewers_.empty() && recording_ == RecordingState::Idle, out);
}

void Core::on_viewer(const ViewerRequested& event, TimePoint now, std::vector<Action>& out) {
  if (shutting_down_) {
    return;
  }
  if (recording_ == RecordingState::Active) {
    out.push_back(StopRecording{});
    recording_ = RecordingState::Stopping;
    if (recording_event_) {
      recording_event_->cut_short = true;  // whatever comes back is not a full clip
    }
    deferred_call_ = event;
    return;  // StartCall waits for RecordingFinished, not for StopRecording
  }
  if (recording_ == RecordingState::Stopping) {
    deferred_call_ = event;
    return;
  }
  start_call(event, now, out);
}

void Core::on_call_ended(const CallEnded& event) {
  viewers_.erase(event.peer);
  if (deferred_call_ && deferred_call_->peer == event.peer) {
    deferred_call_.reset();  // gave up while the recorder was still flushing
  }
  if (viewers_.empty()) {
    kvs_call_ = false;
    kvs_call_until_.reset();
    kvs_call_stopping_ = false;
    live_session_.reset();
  }
}

// Nobody is watching. A call still waiting on the recorder is not started at
// all; a running one is asked to stop, and its exit ends it for the core.
void Core::on_call_end_requested(std::vector<Action>& out) {
  if (deferred_call_ && deferred_call_->video) {
    deferred_call_.reset();
  }
  stop_kvs_call(out);
}

// Passed on whatever it says - the server decides what a state means - and
// the live session kept for answering viewer-requested.
void Core::on_call_status(const CallStatus& event, std::vector<Action>& out) {
  if (event.state == CallState::Live) {
    live_session_ = event.session;
  } else {
    live_session_.reset();
  }
  out.push_back(ReportCallStatus{event.state, event.session});
}

void Core::check_call_deadline(TimePoint now, std::vector<Action>& out) {
  if (kvs_call_until_ && now >= *kvs_call_until_) {
    stop_kvs_call(out);
  }
}

void Core::stop_kvs_call(std::vector<Action>& out) {
  if (!kvs_call_ || kvs_call_stopping_ || viewers_.empty()) {
    return;
  }
  kvs_call_stopping_ = true;
  out.push_back(StopCall{});
}

void Core::on_recording_finished(const RecordingFinished& event, TimePoint now,
                                 std::vector<Action>& out) {
  // The recording ended before the camera answered - a viewer took the camera,
  // the recorder died, the daemon is stopping. Nothing was judged, so the
  // alert goes out as it always did. Whatever the id says: this is the only
  // place the held alert lives, and it is about to be cleared.
  if (recording_event_ && recording_event_->awaiting_verdict) {
    release_held_alert(now, out);
  }

  const std::optional<ActiveEvent> described = recording_event_;
  recording_ = RecordingState::Idle;
  recording_event_.reset();

  // The kind and the trigger time live only here, and the confirm at the end of
  // the upload has to state both. A clip that cannot be described truthfully is
  // worse than one the server never receives, so it goes rather than being sent
  // under a guessed time. It takes a RecordingFinished this core did not start.
  const bool describable = described && described->id == event.event_id;
  const bool worth_keeping = event.ok && event.bytes > 0 &&
                             event.duration >= policy_.min_clip && describable &&
                             !described->unwanted;
  if (worth_keeping) {
    uploads_.push_back({UploadClip{event.event_id, event.path, described->kind,
                                   described->triggered_at, event.duration, described->cut_short},
                        event.bytes});
    enforce_spool_cap(out);
  } else if (!event.path.empty()) {
    out.push_back(DiscardClip{event.event_id, event.path});
  }

  if (deferred_call_) {
    start_call(*deferred_call_, now, out);
    deferred_call_.reset();
  }
}

void Core::on_detection(const DetectionResult& event, TimePoint now, std::vector<Action>& out) {
  // The verdict of a recording that is not the current one says nothing.
  if (!recording_event_ || recording_event_->id != event.event_id) {
    return;
  }
  // Kept even when it is too late to act on, for a press later in the clip.
  if (event.verdict != Verdict::NoPerson) {
    recording_event_->faces = event.faces;
  }
  // Nothing held: the alert has gone already, by the deadline or a press.
  if (!recording_event_->awaiting_verdict) {
    return;
  }
  // A ring is never judged. The camera can only add who, and saying nobody
  // was there - wrongly, since somebody pressed - must not silence it.
  if (recording_event_->kind == Kind::Ring || event.verdict != Verdict::NoPerson) {
    release_held_alert(now, out, event.faces);
    return;
  }

  recording_event_->awaiting_verdict = false;
  recording_event_->unwanted = true;
  // Short, so a person arriving after whatever woke the camera is looked for
  // too. The full cooldown from the trigger would still have most of its time
  // left to run.
  motion_cooldown_until_ = now + policy_.no_person_cooldown;
  if (recording_ == RecordingState::Active) {
    out.push_back(StopRecording{});
    recording_ = RecordingState::Stopping;
    // Only matters if a press rescues the clip: it is then shorter than asked.
    recording_event_->cut_short = true;
  }
}

void Core::on_upload_finished(const UploadFinished& event, TimePoint now) {
  upload_in_flight_ = false;
  if (!event.ok) {
    upload_retry_after_ = upload_backoff_.fail(now);
    return;
  }
  if (!uploads_.empty() && uploads_.front().clip.event_id == event.event_id) {
    uploads_.pop_front();
  }
  upload_backoff_.reset();
  upload_retry_after_.reset();
}

void Core::on_server_offline(const ServerOffline& event, TimePoint now) {
  server_online_ = false;
  // Latched rather than assigned: a link that has given up permanently goes on
  // reporting plain offline afterwards, and the second report must not talk the
  // LED back down into "the network will be along shortly".
  server_fault_ = server_fault_ || event.permanent;
  // Anything in flight when the link dropped never landed.
  alerts_.link_lost(now);
  if (upload_in_flight_) {
    upload_in_flight_ = false;
    upload_retry_after_ = upload_backoff_.fail(now);
  }
}

void Core::on_shutdown(std::vector<Action>& out) {
  shutting_down_ = true;
  if (recording_ == RecordingState::Active) {
    out.push_back(StopRecording{});
    recording_ = RecordingState::Stopping;
    if (recording_event_) {
      recording_event_->cut_short = true;
    }
  }
  if (!viewers_.empty()) {
    out.push_back(StopCall{});
    viewers_.clear();
  }
  deferred_call_.reset();
  out.push_back(SetLed{LedPattern::Off});
  led_ = LedPattern::Off;
}

void Core::trigger(Kind kind, TimePoint now, bool with_clip, std::vector<Action>& out) {
  if (kind == Kind::Ring && with_clip && policy_.ring_face_wait > std::chrono::seconds::zero()) {
    ring_with_a_name(now, out);
    return;
  }
  const EventId id = ids_.next();
  alerts_.push({id, kind, now, {}});
  // Before the recording starts, so the server hears about the trigger even if
  // the recorder then fails outright.
  pump_alerts(now, out);

  if (!with_clip) {
    return;
  }
  out.push_back(StartRecording{id, policy_.clip});
  recording_ = RecordingState::Active;
  recording_event_ = ActiveEvent{id, kind, now};
}

// A motion trigger with the camera as the judge. The recording starts now, as
// it would without a detector - it is what the detector looks at - but the
// alert is held until the camera has an answer or the core stops waiting.
void Core::watch_for_person(TimePoint now, std::vector<Action>& out) {
  const EventId id = ids_.next();
  out.push_back(StartRecording{id, policy_.clip, policy_.detect_window});
  recording_ = RecordingState::Active;

  ActiveEvent active{id, Kind::Motion, now};
  active.awaiting_verdict = true;
  // The face search comes after the person, so it adds to the wait.
  active.verdict_due =
      now + policy_.detect_window + policy_.face_search + policy_.detect_grace;
  active.alert_at = now;
  recording_event_ = active;
}

// A ring with faces on. The chime has already played; only the alert waits,
// and only briefly - whoever presses is standing at the camera, facing it, so
// a name comes quickly or not at all. The recorder looks for who and never
// for whether, so nothing it says can stop a ring being sent.
void Core::ring_with_a_name(TimePoint now, std::vector<Action>& out) {
  const EventId id = ids_.next();
  out.push_back(StartRecording{id, policy_.clip, std::chrono::seconds::zero(),
                               policy_.ring_face_wait});
  recording_ = RecordingState::Active;

  ActiveEvent active{id, Kind::Ring, now};
  active.awaiting_verdict = true;
  active.verdict_due = now + policy_.ring_face_wait;
  active.alert_at = now;
  recording_event_ = active;
}

// Still stamped with the trigger's time, not the verdict's: the alert says
// when the person was at the door, and it is the camera that was slow.
void Core::release_held_alert(TimePoint now, std::vector<Action>& out, const std::string& faces) {
  ActiveEvent& held = *recording_event_;
  held.awaiting_verdict = false;
  alerts_.push({held.id, held.kind, held.alert_at, faces});
  pump_alerts(now, out);
}

// The detector is a Python thread in another process; it can hang, crash or
// fall far behind on a hot Pi. None of that may cost an alert, so the core
// keeps its own deadline rather than trusting an answer to arrive.
void Core::check_verdict_deadline(TimePoint now, std::vector<Action>& out) {
  if (recording_event_ && recording_event_->awaiting_verdict &&
      now >= recording_event_->verdict_due) {
    release_held_alert(now, out);
  }
}

void Core::start_call(const ViewerRequested& request, TimePoint now, std::vector<Action>& out) {
  const bool running = !viewers_.empty();
  viewers_.insert(request.peer);
  // Which kind of call it is is settled by whoever started it: a KVS request
  // during a LiveKit call joins that call, as any second viewer does.
  if (!running) {
    kvs_call_ = request.video.has_value();
  }
  if (kvs_call_ && request.video) {
    kvs_call_until_ = now + policy_.call_keepalive;
    // Asked for again while stopping: the media side starts it again once the
    // old one has let go of the camera, so it is not stopping any more.
    kvs_call_stopping_ = false;
  }
  out.push_back(StartCall{request.peer, request.video});
  // Already up: the server hears so now rather than at the next change.
  if (running && kvs_call_ && live_session_) {
    out.push_back(ReportCallStatus{CallState::Live, *live_session_});
  }
}

void Core::pump_alerts(TimePoint now, std::vector<Action>& out) {
  if (shutting_down_) {
    return;
  }
  alerts_.expire(now);
  const auto entry = alerts_.ready(server_online_, now);
  if (!entry) {
    return;
  }
  alerts_.mark_sent();
  out.push_back(SendAlert{entry->event_id, entry->kind, entry->triggered_at, entry->faces});
}

void Core::pump_uploads(TimePoint now, std::vector<Action>& out) {
  if (shutting_down_ || upload_in_flight_ || uploads_.empty() || !server_online_) {
    return;
  }
  // One upstream link, and the person watching is waiting on it. A clip from
  // ten minutes ago can have it back when they are done. An upload already in
  // flight is left to finish, since there is no way to unsend it.
  if (!viewers_.empty()) {
    return;
  }
  if (upload_retry_after_ && now < *upload_retry_after_) {
    return;
  }
  upload_in_flight_ = true;
  out.push_back(uploads_.front().clip);
}

void Core::enforce_spool_cap(std::vector<Action>& out) {
  std::uintmax_t total = 0;
  for (const PendingUpload& pending : uploads_) {
    total += pending.bytes;
  }

  // The oldest go first: a doorbell that has been offline for a week is worth
  // more to somebody as the last hour than as the first. Never the one already
  // in flight, which is always the front - there is no way to unsend it, and
  // deleting the file underneath it would cost a failed upload as well as the
  // clip. Everything dropped here is announced, so the uploader removes the
  // sidecar with the mp4 rather than leaving it to be found later.
  std::size_t oldest = upload_in_flight_ ? 1 : 0;
  while (total > policy_.spool_max_bytes && uploads_.size() > oldest) {
    const auto victim = uploads_.begin() + static_cast<std::ptrdiff_t>(oldest);
    total -= victim->bytes;
    out.push_back(DiscardClip{victim->clip.event_id, victim->clip.path});
    uploads_.erase(victim);
  }
}

LedPattern Core::desired_led() const {
  if (shutting_down_) {
    return LedPattern::Off;
  }
  if (ring_led_until_) {
    return LedPattern::Ring;
  }
  if (!viewers_.empty()) {
    return LedPattern::Live;
  }
  if (recording_ != RecordingState::Idle) {
    return LedPattern::Recording;
  }
  if (server_fault_) {
    return LedPattern::Fault;
  }
  if (!server_online_) {
    return LedPattern::Offline;
  }
  return LedPattern::Idle;
}

void Core::update_led(std::vector<Action>& out) {
  const LedPattern wanted = desired_led();
  if (wanted == led_) {
    return;
  }
  led_ = wanted;
  out.push_back(SetLed{wanted});
}

}  // namespace porch
