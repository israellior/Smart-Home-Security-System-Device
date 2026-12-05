#include "kvs_link.h"

#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <format>
#include <memory>
#include <utility>

namespace porch::call {

// Which peer connection a callback belongs to. Every connection gets its own
// tag, carrying the link's generation at the time it was built; the link bumps
// its generation whenever it retires a connection, so a callback from a
// replaced one - its close, its last candidates - is recognised and ignored
// instead of reading as the new one dying.
struct SessionTag {
  KvsLink* link;
  uint64_t generation;
};

namespace {

using Clock = std::chrono::steady_clock;

int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch())
      .count();
}

long long ms_since(Clock::time_point then) {
  return static_cast<long long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - then).count());
}

std::string hex(STATUS status) { return std::format("0x{:08x}", static_cast<unsigned>(status)); }

// What this doorbell calls itself on its channel. Any name: a channel has one
// master, and the storage session answers whoever joins as it.
constexpr const char* kClientId = "porchlight-doorbell";

// ICE can come back from a brief disconnection on its own; past this, the
// session is treated as gone and joined again.
constexpr auto kDisconnectGrace = std::chrono::seconds(10);
// A join that has not produced a working connection in this long is retried.
// The storage session usually offers within a few seconds of the join.
constexpr auto kConnectWait = std::chrono::seconds(30);
constexpr auto kJoinRetry = std::chrono::seconds(3);

// What NACKs can be answered from: three seconds of the stream at its most.
constexpr double kRollingBufferSeconds = 3.0;

bool readable(const std::string& path) { return access(path.c_str(), R_OK) == 0; }

}  // namespace

KvsLink::KvsLink(Options options, Hooks hooks)
    : options_(std::move(options)),
      hooks_(std::move(hooks)),
      bitrate_(options_.min_bitrate_kbps, options_.bitrate_kbps, options_.max_bitrate_kbps) {
  channel_ = options_.channel;
  region_ = options_.region;
  ca_path_ = options_.ca_file;
  cert_path_ = options_.certificate_path();
  key_path_ = options_.key_path();
  endpoint_ = options_.credentials_endpoint;
  alias_ = options_.role_alias;
  thing_ = options_.thing;
  cache_path_ = options_.cache_file;
}

KvsLink::~KvsLink() { stop(); }

bool KvsLink::create_client(std::string& error) {
  STATUS status = createLwsIotCredentialProvider(endpoint_.data(), cert_path_.data(), key_path_.data(),
                                                 ca_path_.data(), alias_.data(), thing_.data(),
                                                 &credentials_);
  if (STATUS_FAILED(status)) {
    error = std::format("the IoT credentials provider would not start ({})", hex(status));
    return false;
  }

  channel_info_.version = CHANNEL_INFO_CURRENT_VERSION;
  channel_info_.pChannelName = channel_.data();
  channel_info_.pRegion = region_.data();
  channel_info_.pCertPath = ca_path_.data();
  channel_info_.channelType = SIGNALING_CHANNEL_TYPE_SINGLE_MASTER;
  channel_info_.channelRoleType = SIGNALING_CHANNEL_ROLE_TYPE_MASTER;
  // The channel's endpoints are kept in a file between calls. Not the media
  // storage configuration: that one is asked fresh every time, so a channel
  // switched back to peer-to-peer is noticed on the next call.
  channel_info_.cachingPolicy = SIGNALING_API_CALL_CACHE_TYPE_FILE_EXCEPT_DESCRIBE_MEDIA;
  channel_info_.cachingPeriod = SIGNALING_API_CALL_CACHE_TTL_SENTINEL_VALUE;
  channel_info_.asyncIceServerConfig = TRUE;
  channel_info_.retry = TRUE;
  // The signaling connection lasts an hour at most; the SDK reconnects it on
  // its own, and the media session does not notice.
  channel_info_.reconnect = TRUE;
  channel_info_.messageTtl = 0;
  channel_info_.useMediaStorage = TRUE;

  client_info_.version = SIGNALING_CLIENT_INFO_CURRENT_VERSION;
  std::snprintf(client_info_.clientId, sizeof(client_info_.clientId), "%s", kClientId);
  client_info_.loggingLevel = static_cast<UINT32>(options_.log_level);
  client_info_.cacheFilePath = cache_path_.data();
  client_info_.signalingClientCreationMaxRetryAttempts =
      CREATE_SIGNALING_CLIENT_RETRY_ATTEMPTS_SENTINEL_VALUE;

  callbacks_.version = SIGNALING_CLIENT_CALLBACKS_CURRENT_VERSION;
  callbacks_.customData = reinterpret_cast<UINT64>(this);
  callbacks_.messageReceivedFn = on_message;
  callbacks_.stateChangeFn = on_signaling_state;
  callbacks_.errorReportFn = on_signaling_error;

  status = createSignalingClientSync(&client_info_, &channel_info_, &callbacks_, credentials_,
                                     &signaling_);
  if (STATUS_FAILED(status)) {
    error = std::format("the signaling client would not start ({})", hex(status));
    return false;
  }
  return true;
}

bool KvsLink::start(std::string& error, bool& permanent) {
  permanent = true;
  for (const std::string* path : {&cert_path_, &key_path_, &ca_path_}) {
    if (!readable(*path)) {
      error = std::format("cannot read {} - this doorbell's IoT key and certificate are written by "
                          "the bridge, and the trusted roots come with the image",
                          *path);
      return false;
    }
  }
  STATUS status = initKvsWebRtc();
  if (STATUS_FAILED(status)) {
    error = std::format("the KVS WebRTC SDK would not initialise ({})", hex(status));
    return false;
  }
  initialized_ = true;
  permanent = false;
  if (!create_client(error)) {
    return false;
  }
  down_since_ = Clock::now();
  if (std::string join_error; !join(join_error)) {
    // Not fatal: tick() keeps trying within the reconnect budget.
    std::printf("kvs: %s; trying again\n", join_error.c_str());
    next_join_attempt_ = Clock::now() + kJoinRetry;
  }
  return true;
}

bool KvsLink::join(std::string& error) {
  const auto started = Clock::now();
  // A second join starts from a clean signaling connection: the storage
  // session offers once per join.
  if (joined_at_ != Clock::time_point{}) {
    signalingClientDisconnectSync(signaling_);
  }
  // Candidates queued before now belong to a session that is gone. From here
  // on, one that arrives ahead of the offer is for the session this join
  // starts, and is kept for it.
  {
    std::lock_guard lock(session_lock_);
    early_candidates_.clear();
  }
  STATUS status = signalingClientFetchSync(signaling_);
  if (STATUS_FAILED(status)) {
    error = std::format("could not look the channel up ({})", hex(status));
    return false;
  }
  const auto fetched = Clock::now();
  // In storage mode, connecting is joining: the SDK calls JoinStorageSession
  // once the socket is up, and the offer arrives through on_message.
  status = signalingClientConnectSync(signaling_);
  if (STATUS_FAILED(status)) {
    error = std::format("could not join the storage session ({})", hex(status));
    return false;
  }
  joined_at_ = Clock::now();
  std::printf("kvs: joined %s in %lld ms (lookups %lld)\n", channel_.c_str(), ms_since(started),
              static_cast<long long>(
                  std::chrono::duration_cast<std::chrono::milliseconds>(fetched - started).count()));
  return true;
}

bool KvsLink::check(const Options& options, std::string& report) {
  KvsLink link(options, {});
  for (const std::string* path : {&link.cert_path_, &link.key_path_, &link.ca_path_}) {
    if (!readable(*path)) {
      report = std::format("cannot read {}", *path);
      return false;
    }
  }
  if (STATUS_FAILED(initKvsWebRtc())) {
    report = "the KVS WebRTC SDK would not initialise";
    return false;
  }
  link.initialized_ = true;
  std::string error;
  if (!link.create_client(error)) {
    report = error;
    return false;
  }
  PAwsCredentials credentials = nullptr;
  STATUS status = link.credentials_->getCredentialsFn(link.credentials_, &credentials);
  if (STATUS_FAILED(status) || !credentials) {
    report = std::format("the certificate got no credentials from role alias {} ({})", link.alias_,
                         hex(status));
    return false;
  }
  // The SDK's time is 100 ns units since the epoch.
  const long long now_100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count() /
                              100;
  const long long minutes =
      (static_cast<long long>(credentials->expiration) - now_100ns) / (600LL * 1000 * 1000);
  const auto started = Clock::now();
  status = signalingClientFetchSync(link.signaling_);
  if (STATUS_FAILED(status)) {
    report = std::format("credentials good for {} min, but the channel lookups failed ({})",
                         minutes, hex(status));
    return false;
  }
  report = std::format(
      "credentials from {} good for {} min; channel {} found, with its storage configuration, "
      "endpoints and TURN servers, in {} ms",
      link.alias_, minutes, link.channel_, ms_since(started));
  return true;
}

// --- signaling --------------------------------------------------------------

STATUS KvsLink::on_message(UINT64 self, PReceivedSignalingMessage received) {
  auto* link = reinterpret_cast<KvsLink*>(self);
  const SignalingMessage& message = received->signalingMessage;
  switch (message.messageType) {
    case SIGNALING_MESSAGE_TYPE_OFFER:
      return link->handle_offer(message);
    case SIGNALING_MESSAGE_TYPE_ICE_CANDIDATE:
      link->handle_candidate(message);
      return STATUS_SUCCESS;
    case SIGNALING_MESSAGE_TYPE_STATUS_RESPONSE:
      // How the service reports a message of ours it refused.
      std::printf("kvs: the channel refused a message: %u %.200s\n", received->statusCode,
                  received->description);
      return STATUS_SUCCESS;
    default:
      std::printf("kvs: signaling message type %d\n", static_cast<int>(message.messageType));
      return STATUS_SUCCESS;
  }
}

STATUS KvsLink::on_signaling_state(UINT64 self, SIGNALING_CLIENT_STATE state) {
  (void)self;
  if (state == SIGNALING_CLIENT_STATE_CONNECTED || state == SIGNALING_CLIENT_STATE_DISCONNECTED) {
    PCHAR name = nullptr;
    signalingClientGetStateString(state, &name);
    std::printf("kvs: signaling %s\n", name ? name : "?");
  }
  return STATUS_SUCCESS;
}

STATUS KvsLink::on_signaling_error(UINT64 self, STATUS status, PCHAR message, UINT32 length) {
  (void)self;
  std::printf("kvs: signaling error %s: %.*s\n", hex(status).c_str(),
              static_cast<int>(std::min<UINT32>(length, 200)), message ? message : "");
  return STATUS_SUCCESS;
}

STATUS KvsLink::send_signaling(SIGNALING_MESSAGE_TYPE type, const char* payload, uint32_t length) {
  // A SignalingMessage is over 10 KiB of fixed arrays; on the heap, not the
  // stack of whichever SDK thread this runs on.
  auto message = std::make_unique<SignalingMessage>();
  message->version = SIGNALING_MESSAGE_CURRENT_VERSION;
  message->messageType = type;
  {
    std::lock_guard lock(peer_lock_);
    std::snprintf(message->peerClientId, sizeof(message->peerClientId), "%s", peer_id_.c_str());
  }
  length = std::min<uint32_t>(length, MAX_SIGNALING_MESSAGE_LEN);
  std::memcpy(message->payload, payload, length);
  message->payloadLen = length;
  if (type == SIGNALING_MESSAGE_TYPE_ANSWER) {
    std::snprintf(message->correlationId, sizeof(message->correlationId), "answer-%lld",
                  static_cast<long long>(now_ms()));
  }
  std::lock_guard lock(signaling_send_lock_);
  return signalingClientSendMessageSync(signaling_, message.get());
}

STATUS KvsLink::handle_offer(const SignalingMessage& offer) {
  offers_++;
  offer_at_ = Clock::now();
  // Any offer means a fresh connection: in storage mode the service does not
  // renegotiate, and a second offer is it starting over.
  retire_session();
  {
    std::lock_guard lock(peer_lock_);
    peer_id_ = offer.peerClientId;
    answer_sent_ = false;
    held_candidates_.clear();
  }

  // Each step timed: the answer is on the path between Watch and a picture,
  // and "slow" is not something to guess the cause of.
  auto mark = Clock::now();
  auto lap = [&mark] {
    const auto now = Clock::now();
    const long long taken =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - mark).count();
    mark = now;
    return taken;
  };
  auto* tag = new SessionTag{this, generation_.load()};
  PRtcPeerConnection pc = nullptr;
  PRtcRtpTransceiver video = nullptr;
  PRtcRtpTransceiver audio = nullptr;
  STATUS status = build_peer_connection(tag, &pc, &video, &audio);
  const long long build_ms = lap();
  if (STATUS_FAILED(status)) {
    std::printf("kvs: could not build a peer connection (%s)\n", hex(status).c_str());
    delete tag;
    session_dead_ = true;
    return status;
  }

  RtcSessionDescriptionInit remote{};
  RtcSessionDescriptionInit answer{};
  status = deserializeSessionDescriptionInit(const_cast<PCHAR>(offer.payload), offer.payloadLen,
                                             &remote);
  if (STATUS_SUCCEEDED(status)) {
    status = setRemoteDescription(pc, &remote);
  }
  const long long remote_ms = lap();
  if (STATUS_SUCCEEDED(status)) {
    const NullableBool trickle = canTrickleIceCandidates(pc);
    if (NULLABLE_CHECK_EMPTY(trickle) || !trickle.value) {
      // The storage session always trickles; anything else is not it.
      std::printf("kvs: the offer does not trickle ICE - is this channel in storage mode?\n");
    }
    status = setLocalDescription(pc, &answer);
  }
  const long long local_ms = lap();
  if (STATUS_SUCCEEDED(status)) {
    status = createAnswer(pc, &answer);
  }
  const long long answer_ms = lap();

  // Published before the answer goes, so the storage session's candidates,
  // which follow the answer, find a connection to land on. From here on the
  // connection belongs to the link, and failing below retires it like any
  // other.
  long long publish_ms = 0;
  {
    std::lock_guard lock(session_lock_);
    publish_ms = lap();  // how long the lock took
    pc_ = pc;
    tag_ = tag;
    video_ = video;
    audio_ = audio;
    frame_index_ = 0;
    // addIceCandidate calls nothing of ours back, so it is safe under the lock.
    for (const std::string& candidate : early_candidates_) {
      addIceCandidate(pc_, const_cast<PCHAR>(candidate.c_str()));
    }
    early_candidates_.clear();
  }
  if (STATUS_FAILED(status)) {
    std::printf("kvs: could not answer the offer (%s)\n", hex(status).c_str());
    session_dead_ = true;
    return status;
  }

  auto sdp = std::make_unique<char[]>(MAX_SESSION_DESCRIPTION_INIT_SDP_LEN + 1);
  UINT32 length = MAX_SESSION_DESCRIPTION_INIT_SDP_LEN + 1;
  status = serializeSessionDescriptionInit(&answer, sdp.get(), &length);
  lap();
  if (STATUS_SUCCEEDED(status)) {
    status = send_signaling(SIGNALING_MESSAGE_TYPE_ANSWER, sdp.get(),
                            static_cast<uint32_t>(std::strlen(sdp.get())));
  }
  const long long send_ms = lap();
  if (STATUS_FAILED(status)) {
    std::printf("kvs: could not send the answer (%s)\n", hex(status).c_str());
    session_dead_ = true;
    return status;
  }
  // Our own candidates were held until now, so none reaches the far end
  // before the answer it belongs to.
  std::vector<std::string> held;
  {
    std::lock_guard lock(peer_lock_);
    answer_sent_ = true;
    held.swap(held_candidates_);
  }
  for (const std::string& candidate : held) {
    send_signaling(SIGNALING_MESSAGE_TYPE_ICE_CANDIDATE, candidate.c_str(),
                   static_cast<uint32_t>(candidate.size()));
    candidates_out_++;
    if (candidate.find(" typ relay") != std::string::npos) {
      relay_candidates_out_++;
    }
  }
  std::printf("kvs: offer answered in %lld ms (build %lld, remote %lld, local %lld, answer %lld, "
              "lock %lld, send %lld; %zu candidates held)\n",
              ms_since(offer_at_), build_ms, remote_ms, local_ms, answer_ms, publish_ms, send_ms,
              held.size());
  return STATUS_SUCCESS;
}

void KvsLink::handle_candidate(const SignalingMessage& message) {
  candidates_in_++;
  RtcIceCandidateInit candidate{};
  if (STATUS_FAILED(deserializeRtcIceCandidateInit(const_cast<PCHAR>(message.payload),
                                                   message.payloadLen, &candidate))) {
    std::printf("kvs: an ICE candidate that does not parse\n");
    return;
  }
  std::lock_guard lock(session_lock_);
  if (pc_) {
    addIceCandidate(pc_, candidate.candidate);
  } else {
    early_candidates_.emplace_back(candidate.candidate);
    early_candidates_seen_++;
  }
}

// --- the peer connection ----------------------------------------------------

STATUS KvsLink::build_peer_connection(SessionTag* tag, PRtcPeerConnection* pc,
                                      PRtcRtpTransceiver* video, PRtcRtpTransceiver* audio) {
  const UINT64 custom = reinterpret_cast<UINT64>(tag);

  RtcConfiguration config{};
  config.iceTransportPolicy = ICE_TRANSPORT_POLICY_ALL;
  // The SDK's defaults (10 s to gather, 12 s for a pair to answer) are sized
  // for peer-to-peer through any network. Here there is one peer, AWS's relay,
  // and in WSL a working pair answered within 0.9-1.5 s of the offer in every
  // run; a failed attempt cost 12 s before the rejoin. Six seconds keeps four
  // times the slowest success and halves the cost of a failure. Gathering
  // stays shorter than checking, as the SDK requires, so a late candidate
  // still gets its checks.
  config.kvsRtcConfiguration.iceLocalCandidateGatheringTimeout = 4 * HUNDREDS_OF_NANOS_IN_A_SECOND;
  config.kvsRtcConfiguration.iceConnectionCheckTimeout = 6 * HUNDREDS_OF_NANOS_IN_A_SECOND;
  std::snprintf(config.iceServers[0].urls, sizeof(config.iceServers[0].urls),
                "stun:stun.kinesisvideo.%s.amazonaws.com:443", region_.c_str());
  UINT32 count = 0;
  if (STATUS_SUCCEEDED(signalingClientGetIceConfigInfoCount(signaling_, &count)) && count > 0) {
    // One TURN server's URIs (UDP, TCP and TLS on one host), as the SDK's own
    // samples do: more only lengthens candidate gathering.
    PIceConfigInfo info = nullptr;
    if (STATUS_SUCCEEDED(signalingClientGetIceConfigInfo(signaling_, 0, &info)) && info) {
      UINT32 server = 1;
      for (UINT32 j = 0; j < info->uriCount && server < MAX_ICE_SERVERS_COUNT; ++j, ++server) {
        RtcIceServer& ice = config.iceServers[server];
        std::snprintf(ice.urls, sizeof(ice.urls), "%s", info->uris[j]);
        std::snprintf(ice.username, sizeof(ice.username), "%s", info->userName);
        std::snprintf(ice.credential, sizeof(ice.credential), "%s", info->password);
      }
    }
  }

  STATUS status = createPeerConnection(&config, pc);
  if (STATUS_FAILED(status)) {
    return status;
  }
  auto check = [&](STATUS s) {
    status = s;
    return STATUS_SUCCEEDED(s);
  };
  RtcMediaStreamTrack video_track{};
  video_track.kind = MEDIA_STREAM_TRACK_KIND_VIDEO;
  video_track.codec = RTC_CODEC_H264_PROFILE_42E01F_LEVEL_ASYMMETRY_ALLOWED_PACKETIZATION_MODE;
  std::snprintf(video_track.streamId, sizeof(video_track.streamId), "porchlight");
  std::snprintf(video_track.trackId, sizeof(video_track.trackId), "camera");
  RtcRtpTransceiverInit video_init{};
  video_init.direction = RTC_RTP_TRANSCEIVER_DIRECTION_SENDONLY;

  // Two-way: the storage session mixes every viewer's voice into this one.
  RtcMediaStreamTrack audio_track{};
  audio_track.kind = MEDIA_STREAM_TRACK_KIND_AUDIO;
  audio_track.codec = RTC_CODEC_OPUS;
  std::snprintf(audio_track.streamId, sizeof(audio_track.streamId), "porchlight");
  std::snprintf(audio_track.trackId, sizeof(audio_track.trackId), "microphone");
  RtcRtpTransceiverInit audio_init{};
  audio_init.direction = RTC_RTP_TRANSCEIVER_DIRECTION_SENDRECV;

  const bool ok =
      check(peerConnectionOnIceCandidate(*pc, custom, on_ice_candidate)) &&
      check(peerConnectionOnConnectionStateChange(*pc, custom, on_connection_state)) &&
      check(addSupportedCodec(*pc, RTC_CODEC_H264_PROFILE_42E01F_LEVEL_ASYMMETRY_ALLOWED_PACKETIZATION_MODE)) &&
      check(addSupportedCodec(*pc, RTC_CODEC_OPUS)) &&
      check(addTransceiver(*pc, &video_track, &video_init, video)) &&
      check(configureTransceiverRollingBuffer(*video, &video_track, kRollingBufferSeconds,
                                              options_.max_bitrate_kbps * 1000.0)) &&
      check(transceiverOnPictureLoss(*video, custom, on_picture_loss)) &&
      check(addTransceiver(*pc, &audio_track, &audio_init, audio)) &&
      check(configureTransceiverRollingBuffer(*audio, &audio_track, kRollingBufferSeconds, 128000.0)) &&
      check(transceiverOnFrame(*audio, custom, on_talk_frame)) &&
      check(setOnPeerCongestionFeedbackFn(*pc, custom, on_congestion));
  if (!ok) {
    freePeerConnection(pc);
  }
  return status;
}

void KvsLink::retire_session() {
  {
    std::lock_guard lock(session_lock_);
    // Before anything else, so the old connection's callbacks - its close
    // above all - stop counting from this moment.
    generation_++;
    if (pc_) {
      retired_.emplace_back(pc_, tag_);
    }
    pc_ = nullptr;
    tag_ = nullptr;
    video_ = nullptr;
    audio_ = nullptr;
    // early_candidates_ is left alone: handle_offer retires the old session
    // first thing, and the storage session sometimes sends its candidate
    // *before* its offer. Clearing here threw that candidate away - no TURN
    // permission for it, so no check could succeed, and ICE failed after the
    // timeout in about one run in seven. join() clears it instead.
  }
  connected_ = false;
  disconnected_since_ms_ = 0;
}

void KvsLink::free_retired() {
  // Outside every lock of ours: freeing a connection waits for its threads,
  // and they may be in a callback waiting for one.
  std::vector<std::pair<PRtcPeerConnection, SessionTag*>> dead;
  {
    std::lock_guard lock(session_lock_);
    dead.swap(retired_);
  }
  for (auto& [pc, tag] : dead) {
    closePeerConnection(pc);
    freePeerConnection(&pc);
    delete tag;
  }
}

// --- callbacks from the peer connection -------------------------------------

KvsLink* KvsLink::current(UINT64 custom) {
  auto* tag = reinterpret_cast<SessionTag*>(custom);
  return tag && tag->generation == tag->link->generation_.load() ? tag->link : nullptr;
}

VOID KvsLink::on_ice_candidate(UINT64 custom, PCHAR candidate_json) {
  KvsLink* link = current(custom);
  if (!link || !candidate_json) {
    return;  // a replaced connection, or gathering finished
  }
  // AWS's ingestion guide: don't send host candidates to the storage session.
  // A private LAN address is never reachable from AWS, and the pairs it makes
  // are only more checks for the agent to fail before a working one.
  if (std::strstr(candidate_json, " typ host")) {
    link->host_candidates_skipped_++;
    return;
  }
  {
    std::lock_guard lock(link->peer_lock_);
    if (!link->answer_sent_) {
      link->held_candidates_.emplace_back(candidate_json);
      return;
    }
  }
  link->send_signaling(SIGNALING_MESSAGE_TYPE_ICE_CANDIDATE, candidate_json,
                       static_cast<uint32_t>(std::strlen(candidate_json)));
  link->candidates_out_++;
  if (std::strstr(candidate_json, " typ relay")) {
    link->relay_candidates_out_++;
  }
}

VOID KvsLink::on_connection_state(UINT64 custom, RTC_PEER_CONNECTION_STATE state) {
  KvsLink* link = current(custom);
  if (!link) {
    return;
  }
  switch (state) {
    case RTC_PEER_CONNECTION_STATE_CONNECTED:
      link->disconnected_since_ms_ = 0;
      link->connected_ = true;
      link->state_ = LinkState::Live;
      link->connections_++;
      {
        std::lock_guard lock(link->bitrate_lock_);
        link->bitrate_.begin(Clock::now());
      }
      std::printf("kvs: live - connected to the storage session %lld ms after the offer "
                  "(candidates: %llu in, %llu of them ahead of the offer; %llu out of which %llu "
                  "relay)\n",
                  ms_since(link->offer_at_),
                  static_cast<unsigned long long>(link->candidates_in_.load()),
                  static_cast<unsigned long long>(link->early_candidates_seen_.load()),
                  static_cast<unsigned long long>(link->candidates_out_.load()),
                  static_cast<unsigned long long>(link->relay_candidates_out_.load()));
      // A viewer can only start decoding at a keyframe.
      if (link->hooks_.keyframe) link->hooks_.keyframe();
      break;
    case RTC_PEER_CONNECTION_STATE_DISCONNECTED: {
      link->connected_ = false;
      int64_t expected = 0;
      link->disconnected_since_ms_.compare_exchange_strong(expected, now_ms());
      std::printf("kvs: disconnected; waiting for ICE to come back\n");
      break;
    }
    case RTC_PEER_CONNECTION_STATE_FAILED:
    case RTC_PEER_CONNECTION_STATE_CLOSED:
      link->connected_ = false;
      link->session_dead_ = true;
      // What was tried, so a failure says more than that it happened.
      std::printf("kvs: the session %s %lld ms after the offer (candidates: %llu in, %llu out of "
                  "which %llu relay, %llu host not sent)\n",
                  state == RTC_PEER_CONNECTION_STATE_FAILED ? "failed" : "closed",
                  ms_since(link->offer_at_),
                  static_cast<unsigned long long>(link->candidates_in_.load()),
                  static_cast<unsigned long long>(link->candidates_out_.load()),
                  static_cast<unsigned long long>(link->relay_candidates_out_.load()),
                  static_cast<unsigned long long>(link->host_candidates_skipped_.load()));
      break;
    default:
      break;
  }
}

VOID KvsLink::on_talk_frame(UINT64 custom, PFrame frame) {
  KvsLink* link = current(custom);
  if (!link || !frame) {
    return;
  }
  link->talk_frames_++;
  if (link->hooks_.talk) link->hooks_.talk(frame->frameData, frame->size);
}

VOID KvsLink::on_picture_loss(UINT64 custom) {
  KvsLink* link = current(custom);
  if (link && link->hooks_.keyframe) {
    link->hooks_.keyframe();
  }
}

STATUS KvsLink::on_congestion(UINT64 custom, PCongestionCtx congestion) {
  KvsLink* link = current(custom);
  if (!link || !congestion) {
    return STATUS_SUCCESS;
  }
  std::optional<int> next;
  double loss = 0;
  {
    std::lock_guard lock(link->bitrate_lock_);
    next = link->bitrate_.on_feedback(Clock::now(), congestion->txPackets, congestion->rxPackets,
                                      congestion->congestionState.delayTrend);
    loss = link->bitrate_.average_loss_percent();
  }
  if (next) {
    if (link->hooks_.bitrate) link->hooks_.bitrate(*next);
    std::printf("kvs: video bitrate %d kbps (loss %.1f%%, delay trend %.2f ms)\n", *next, loss,
                congestion->congestionState.delayTrend);
  }
  return STATUS_SUCCESS;
}

// --- frames and housekeeping ------------------------------------------------

void KvsLink::send(Track track, const EncodedFrame& encoded) {
  if (!connected_) {
    frames_not_live_++;
    return;
  }
  std::lock_guard lock(session_lock_);
  PRtcRtpTransceiver transceiver = track == Track::Video ? video_ : audio_;
  if (!transceiver) {
    frames_not_live_++;
    return;
  }
  Frame frame{};
  frame.version = FRAME_CURRENT_VERSION;
  frame.index = frame_index_++;
  frame.trackId = track == Track::Video ? DEFAULT_VIDEO_TRACK_ID : DEFAULT_AUDIO_TRACK_ID;
  frame.flags = encoded.key ? FRAME_FLAG_KEY_FRAME : FRAME_FLAG_NONE;
  frame.presentationTs = encoded.pts_100ns;
  frame.decodingTs = encoded.pts_100ns;
  frame.size = static_cast<UINT32>(encoded.size);
  frame.frameData = const_cast<PBYTE>(encoded.data);
  const STATUS status = writeFrame(transceiver, &frame);
  if (status == STATUS_SUCCESS) {
    frames_sent_++;
  } else if (status == STATUS_SRTP_NOT_READY_YET) {
    frames_not_live_++;
  } else {
    send_errors_++;
  }
}

bool KvsLink::tick() {
  free_retired();

  const auto now = Clock::now();
  if (const int64_t since = disconnected_since_ms_; since != 0 &&
      now_ms() - since > std::chrono::duration_cast<std::chrono::milliseconds>(kDisconnectGrace).count()) {
    std::printf("kvs: still disconnected after %lld s; joining again\n",
                static_cast<long long>(kDisconnectGrace.count()));
    session_dead_ = true;
  }
  const bool waiting_for_join = next_join_attempt_ != Clock::time_point{};
  if (state_ != LinkState::Live && !session_dead_ && !waiting_for_join &&
      joined_at_ != Clock::time_point{} && now - joined_at_ > kConnectWait) {
    std::printf("kvs: no connection %lld s after joining; joining again\n",
                static_cast<long long>(kConnectWait.count()));
    session_dead_ = true;
  }

  if (session_dead_.exchange(false)) {
    retire_session();
    free_retired();
    state_ = LinkState::Rejoining;
    if (!down_since_) down_since_ = now;
    next_join_attempt_ = now;
  }
  if (state_ == LinkState::Live) {
    down_since_.reset();
  }

  if (next_join_attempt_ != Clock::time_point{} && now >= next_join_attempt_) {
    std::string error;
    if (join(error)) {
      next_join_attempt_ = Clock::time_point{};
    } else {
      std::printf("kvs: %s; trying again\n", error.c_str());
      next_join_attempt_ = now + kJoinRetry;
    }
  }

  return !(down_since_ && state_ != LinkState::Live && now - *down_since_ > options_.reconnect_timeout);
}

LinkCounters KvsLink::counters() const {
  LinkCounters c;
  c.frames_sent = frames_sent_;
  c.frames_not_live = frames_not_live_;
  c.send_errors = send_errors_;
  c.offers = offers_;
  c.connections = connections_;
  c.candidates_in = candidates_in_;
  c.candidates_out = candidates_out_;
  c.talk_frames = talk_frames_;
  std::lock_guard lock(const_cast<KvsLink*>(this)->bitrate_lock_);
  c.bitrate_kbps = bitrate_.current_kbps();
  c.loss_percent = bitrate_.average_loss_percent();
  return c;
}

void KvsLink::stop() {
  retire_session();
  free_retired();
  if (IS_VALID_SIGNALING_CLIENT_HANDLE(signaling_)) {
    freeSignalingClient(&signaling_);
  }
  if (credentials_) {
    freeIotCredentialProvider(&credentials_);
  }
  if (initialized_) {
    deinitKvsWebRtc();
    initialized_ = false;
  }
}

}  // namespace porch::call
