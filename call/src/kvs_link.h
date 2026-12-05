#pragma once

#include <com/amazonaws/kinesis/video/webrtcclient/Include.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "bitrate.h"
#include "media.h"
#include "options.h"

namespace porch::call {

enum class LinkState { Joining, Live, Rejoining };

// Which peer connection a callback belongs to; see kvs_link.cpp.
struct SessionTag;

struct LinkCounters {
  uint64_t frames_sent = 0;
  uint64_t frames_not_live = 0;  // made while nobody could receive them
  uint64_t send_errors = 0;
  uint64_t offers = 0;
  uint64_t connections = 0;  // times the storage session came up
  uint64_t candidates_in = 0;
  uint64_t candidates_out = 0;
  uint64_t talk_frames = 0;
  int bitrate_kbps = 0;
  double loss_percent = 0.0;
};

// This doorbell's end of a KVS WebRTC storage session: credentials from its
// IoT certificate, the signaling channel, and the one peer connection there
// ever is - to AWS's storage session, which copies the stream out to viewers.
//
// Threads: the SDK calls back on its own threads, and freeing a peer
// connection waits for them. So no callback takes session_lock_ (it guards the
// peer connection, and writeFrame holds it), and a connection is freed outside
// it - otherwise a callback waiting for the lock while the free waits for the
// callback is a deadlock.
class KvsLink {
 public:
  struct Hooks {
    std::function<void(const uint8_t*, size_t)> talk;  // a viewer's Opus frame
    std::function<void()> keyframe;                    // a picture was lost, or a session began
    std::function<void(int)> bitrate;                  // the controller moved
  };

  KvsLink(Options options, Hooks hooks);
  ~KvsLink();
  KvsLink(const KvsLink&) = delete;
  KvsLink& operator=(const KvsLink&) = delete;

  // Credentials, the channel, and the first join. `permanent` says whether
  // the same call would fail the same way again: missing key files are; a
  // network that is down is not.
  bool start(std::string& error, bool& permanent);

  // --check: the credentials and the channel's lookups, without joining.
  static bool check(const Options& options, std::string& report);

  // From GStreamer's streaming threads.
  void send(Track track, const EncodedFrame& frame);

  // From the main loop. Replaces a dead session by joining again; false once
  // the reconnect budget is spent without one.
  bool tick();

  LinkState state() const { return state_; }
  LinkCounters counters() const;
  void stop();

 private:
  static STATUS on_message(UINT64 self, PReceivedSignalingMessage message);
  static STATUS on_signaling_state(UINT64 self, SIGNALING_CLIENT_STATE state);
  static STATUS on_signaling_error(UINT64 self, STATUS status, PCHAR message, UINT32 length);
  static VOID on_ice_candidate(UINT64 self, PCHAR candidate_json);
  static VOID on_connection_state(UINT64 self, RTC_PEER_CONNECTION_STATE state);
  static VOID on_talk_frame(UINT64 self, PFrame frame);
  static VOID on_picture_loss(UINT64 self);
  static STATUS on_congestion(UINT64 self, PCongestionCtx congestion);

  bool create_client(std::string& error);
  STATUS handle_offer(const SignalingMessage& offer);
  void handle_candidate(const SignalingMessage& message);
  STATUS send_signaling(SIGNALING_MESSAGE_TYPE type, const char* payload, uint32_t length);
  STATUS build_peer_connection(SessionTag* tag, PRtcPeerConnection* pc, PRtcRtpTransceiver* video,
                               PRtcRtpTransceiver* audio);
  void retire_session();
  void free_retired();
  bool join(std::string& error);
  static KvsLink* current(UINT64 custom);

  Options options_;
  Hooks hooks_;

  // ChannelInfo and the credential provider keep pointers into these.
  std::string channel_, region_, ca_path_, cert_path_, key_path_, endpoint_, alias_, thing_,
      cache_path_;
  PAwsCredentialProvider credentials_ = nullptr;
  SIGNALING_CLIENT_HANDLE signaling_ = INVALID_SIGNALING_CLIENT_HANDLE_VALUE;
  ChannelInfo channel_info_{};
  SignalingClientInfo client_info_{};
  SignalingClientCallbacks callbacks_{};
  std::mutex signaling_send_lock_;

  // The peer connection and what writeFrame needs from it.
  mutable std::mutex session_lock_;
  PRtcPeerConnection pc_ = nullptr;
  SessionTag* tag_ = nullptr;
  PRtcRtpTransceiver video_ = nullptr;
  PRtcRtpTransceiver audio_ = nullptr;
  std::vector<std::string> early_candidates_;  // arrived before the offer was applied
  uint32_t frame_index_ = 0;
  // Replaced connections, freed by the main loop - never on an SDK thread.
  std::vector<std::pair<PRtcPeerConnection, SessionTag*>> retired_;
  // Bumped whenever a connection is retired: a callback carrying an older
  // generation is from a connection that no longer counts.
  std::atomic<uint64_t> generation_{0};

  // What the callbacks need, never under session_lock_.
  std::mutex peer_lock_;
  std::string peer_id_;
  bool answer_sent_ = false;
  std::vector<std::string> held_candidates_;  // ours, made before the answer went

  std::atomic<bool> connected_{false};
  std::atomic<bool> session_dead_{false};
  std::atomic<LinkState> state_{LinkState::Joining};
  std::atomic<int64_t> disconnected_since_ms_{0};
  std::chrono::steady_clock::time_point joined_at_{};
  std::chrono::steady_clock::time_point offer_at_{};
  std::optional<std::chrono::steady_clock::time_point> down_since_;
  std::chrono::steady_clock::time_point next_join_attempt_{};

  std::mutex bitrate_lock_;
  BitrateController bitrate_;

  std::atomic<uint64_t> frames_sent_{0}, frames_not_live_{0}, send_errors_{0}, offers_{0},
      connections_{0}, candidates_in_{0}, candidates_out_{0}, talk_frames_{0},
      host_candidates_skipped_{0}, relay_candidates_out_{0}, early_candidates_seen_{0};
  bool initialized_ = false;
};

}  // namespace porch::call
