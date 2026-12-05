#pragma once

#include <sys/types.h>

#include <optional>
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

// What the daemon runs to bring up a call. Exported because it is the one part
// of this that can be checked without a camera, a sound card or a network -
// and because one of its properties is a rule rather than a detail: the device
// credential is passed as a *path*, never as a value, or it would be readable
// in `ps` by every user on the machine.
std::vector<std::string> build_media_command(const ServerConfig& server, const MediaConfig& media,
                                             const std::string& device_id);

// What it runs for a call through Amazon KVS: porchlight-call, to the channel
// the server named. Nothing secret on this one either - the call reads this
// doorbell's IoT key from its own directory, as the bridge does.
std::vector<std::string> build_call_command(const MediaConfig& media, const std::string& device_id,
                                            const VideoTarget& video);

// The descriptor porchlight-call writes its status line to.
inline constexpr int kCallStatusFd = 3;

// The live call as a child process, watched through a pidfd. One of two:
//
// - pi/webrtc-video.py, for LiveKit. It fetches its own tokens with the
//   device credential, joins the room, and decides for itself when the call
//   is over - it is the half that can see who is in the room. The whole
//   interface is: start it, and learn that it stopped.
// - porchlight-call, for KVS, when viewer-requested carries `video`. Its only
//   peer is AWS's storage session, so it never sees who is watching: the core
//   stops it, on the server's call-end or its own deadline. It says how it
//   stands on a pipe of its own - "live <session>", "down" - and that, with
//   Ended when it exits, goes to the core as CallStatus and on to the server.
//
// **One process serves every viewer.** A second viewer-requested while it is
// running is nothing to act on: the doorbell sends one stream and LiveKit, or
// the storage session, copies it out.
class ScriptMedia {
 public:
  ScriptMedia(Reactor& reactor, EventSink sink, ServerConfig server, MediaConfig media,
              std::string device_id);
  ~ScriptMedia();

  void start_call(const PeerId& peer, const std::optional<VideoTarget>& video = std::nullopt);
  void stop_call();

 private:
  bool spawn();
  void on_child_exit();
  void on_timer();
  void on_status();
  void release_child();
  void end_for_everyone(const std::string& reason);
  const std::filesystem::path& program() const;

  Reactor& reactor_;
  EventSink sink_;
  ServerConfig server_;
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

  // The KVS channel of the call running, or of the next one; nullopt for
  // LiveKit. And porchlight-call's status line while it runs.
  std::optional<VideoTarget> video_;
  bool kvs_running_ = false;
  UniqueFd status_;
  std::string status_buffer_;
};

}  // namespace porch
