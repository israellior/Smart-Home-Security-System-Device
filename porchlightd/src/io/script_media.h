#pragma once

#include <sys/types.h>

#include <set>
#include <string>
#include <vector>

#include "config.h"
#include "core/clock.h"
#include "core/types.h"
#include "event_sink.h"
#include "reactor.h"
#include "timer_fd.h"
#include "unique_fd.h"

namespace porch {

// What the daemon runs to bring up a call: porchlight-call, to the channel the
// server named. Exported because it is the one part of this that can be
// checked without a camera, a sound card or a network. Nothing secret on it -
// the call reads this doorbell's IoT key from its own directory, as the bridge
// does.
std::vector<std::string> build_call_command(const MediaConfig& media, const std::string& device_id,
                                            const VideoTarget& video);

// The descriptor porchlight-call writes its status line to.
inline constexpr int kCallStatusFd = 3;

// The live call as a child process, watched through a pidfd: porchlight-call
// (call/ in this repository), through Amazon KVS. Its only peer is AWS's
// storage session, so it never sees who is watching: the core stops it, on the
// server's call-end or its own deadline. It says how it stands on a pipe of its
// own - "live <session>", "down" - and that, with Ended when it exits, goes to
// the core as CallStatus and on to the server.
//
// **One process serves every viewer.** A second viewer-requested while it is
// running is nothing to act on: the doorbell sends one stream and the storage
// session copies it out.
//
// "Script" is the backend's name in porchlightd.json (backends.media), from
// when the call was a Python script; the name stays so that no config changes.
class ScriptMedia {
 public:
  ScriptMedia(Reactor& reactor, EventSink sink, MediaConfig media, std::string device_id);
  ~ScriptMedia();

  void start_call(const PeerId& peer, const VideoTarget& video);
  void stop_call();

 private:
  bool spawn();
  void on_child_exit();
  void on_timer();
  void on_status();
  void release_child();
  void end_for_everyone(const std::string& reason);

  Reactor& reactor_;
  EventSink sink_;
  MediaConfig media_;
  std::string device_id_;

  TimerFd timer_;
  // Every viewer this process was started for. They all end together, because
  // the process ending is the only thing this side can observe.
  std::set<PeerId> peers_;
  // When a viewer was last asked for. A child that exits just after one had
  // already decided to go, so the request never reached it: see on_child_exit.
  TimePoint requested_at_{};
  pid_t pid_ = -1;
  UniqueFd pidfd_;
  bool stopping_ = false;
  // Asked for again while the last one was stopping: started again when it
  // has exited, rather than left for the next keepalive a minute later.
  bool requested_while_stopping_ = false;

  // The KVS channel of the call running, or of the next one. And
  // porchlight-call's status line while it runs.
  VideoTarget video_;
  UniqueFd status_;
  std::string status_buffer_;
};

}  // namespace porch
