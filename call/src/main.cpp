// porchlight-call: the doorbell's side of a live view through Amazon KVS.
//
// porchlightd starts this when a viewer asks and stops it with SIGTERM when
// the server says the last one has gone. Its only peer is AWS's storage
// session, which copies the stream out to every viewer - so unlike
// webrtc-video.py it never sees who is watching, and never decides on its own
// that the call is over.

#include <fcntl.h>
#include <gst/gst.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "kvs_link.h"
#include "media.h"
#include "options.h"

namespace {

using namespace porch::call;
using Clock = std::chrono::steady_clock;

// The daemon reads only "zero or not"; the journal reads these.
constexpr int kExitOk = 0;
constexpr int kExitConfig = 1;  // will fail the same way next time: do not retry
constexpr int kExitMedia = 2;   // could not join, or could not stay joined

std::atomic<bool> g_stop{false};

void on_signal(int) { g_stop = true; }

void install_signals() {
  struct sigaction action {};
  action.sa_handler = on_signal;
  sigemptyset(&action.sa_mask);
  sigaction(SIGTERM, &action, nullptr);
  sigaction(SIGINT, &action, nullptr);
  // A daemon that has stopped reading the status line costs that line, not
  // the call.
  std::signal(SIGPIPE, SIG_IGN);
}

// What porchlightd hears of the call, on the descriptor it handed over:
// "live <session>" once a storage session is up, "down" when it is lost. The
// daemon passes both to the server, which joins viewers only to a live
// doorbell, and joins every one again when the session changes - so the
// session names one join (this process, and which of its joins), and the
// same session said twice is not mistaken for a rejoin.
class StatusLine {
 public:
  explicit StatusLine(int fd) : fd_(fd) {
    // Never waits: a line that cannot be written now is not worth stalling a
    // call for.
    if (fd_ >= 0) ::fcntl(fd_, F_SETFL, ::fcntl(fd_, F_GETFL) | O_NONBLOCK);
  }

  void update(LinkState state) {
    if (fd_ < 0 || state == last_) return;
    const bool was_live = last_ == LinkState::Live;
    last_ = state;
    if (state == LinkState::Live) {
      say("live " + std::to_string(::getpid()) + "." + std::to_string(++joins_));
    } else if (was_live) {
      say("down");
    }
  }

 private:
  void say(const std::string& text) {
    const std::string line = text + "\n";
    if (::write(fd_, line.data(), line.size()) < 0) {
      std::printf("status: could not tell the daemon '%s': %s\n", text.c_str(), std::strerror(errno));
    }
  }

  int fd_;
  LinkState last_ = LinkState::Joining;
  unsigned joins_ = 0;
};

// Every two seconds, what crossed each boundary since the last report. A
// track can look healthy while nothing moves; this is how that is ruled out.
class Report {
 public:
  // Counted from here, not from when the pipelines started: joining takes
  // seconds, and a first line averaging them over two reads as nonsense.
  void begin(const MediaCounters& m, const LinkCounters* l) {
    m_ = m;
    if (l) l_ = *l;
    last_ = Clock::now();
  }

  void print(const MediaCounters& m, const LinkCounters* l, const char* state) {
    const double secs = std::chrono::duration<double>(Clock::now() - last_).count();
    auto rate = [&](uint64_t now, uint64_t before) { return static_cast<double>(now - before) / secs; };
    std::printf("every 2 s: video %.0f fps %.0f kbps (%llu key)", rate(m.video_frames, m_.video_frames),
                rate(m.video_bytes, m_.video_bytes) * 8 / 1000,
                static_cast<unsigned long long>(m.video_keyframes - m_.video_keyframes));
    std::printf(" | audio %.0f/s", rate(m.audio_frames, m_.audio_frames));
    if (l) {
      std::printf(" | sent %.0f/s, not live %.0f/s, errors %llu | %s, offers %llu, up %llu, %d kbps, loss %.1f%%",
                  rate(l->frames_sent, l_.frames_sent), rate(l->frames_not_live, l_.frames_not_live),
                  static_cast<unsigned long long>(l->send_errors), state,
                  static_cast<unsigned long long>(l->offers),
                  static_cast<unsigned long long>(l->connections), l->bitrate_kbps, l->loss_percent);
      std::printf(" | talk %.0f/s", rate(l->talk_frames, l_.talk_frames));
      l_ = *l;
    }
    if (m.talk_level_db) {
      std::printf(" level %.0f dB", *m.talk_level_db);
    }
    std::printf("\n");
    m_ = m;
    last_ = Clock::now();
  }

 private:
  MediaCounters m_{};
  LinkCounters l_{};
  Clock::time_point last_ = Clock::now();
};

int run_check(const Options& options) {
  std::string report;
  const bool ok = KvsLink::check(options, report);
  std::printf("check: %s\n", report.c_str());
  return ok ? kExitOk : kExitMedia;
}

int run_dry(const Options& options) {
  Media media(options, [](Track, const EncodedFrame&) {});
  std::string error;
  if (!media.start(error)) {
    std::printf("media: %s\n", error.c_str());
    return kExitConfig;
  }
  Report report;
  const auto end = Clock::now() + options.dry_run_seconds;
  auto next_report = Clock::now() + std::chrono::seconds(2);
  while (!g_stop && Clock::now() < end) {
    if (auto failure = media.poll()) {
      std::printf("media: %s\n", failure->c_str());
      return kExitConfig;
    }
    if (Clock::now() >= next_report) {
      report.print(media.counters(), nullptr, "dry run");
      next_report += std::chrono::seconds(2);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  const MediaCounters counted = media.counters();
  media.stop();
  std::printf("dry run: %llu video frames (%llu key), %llu audio frames\n",
              static_cast<unsigned long long>(counted.video_frames),
              static_cast<unsigned long long>(counted.video_keyframes),
              static_cast<unsigned long long>(counted.audio_frames));
  return counted.video_frames > 0 ? kExitOk : kExitMedia;
}

int run_call(const Options& options) {
  // Each needs the other: the pipeline hands frames to the link, the link
  // hands a viewer's voice, keyframe requests and bitrate changes back. Atomic,
  // because the SDK's threads read it while this one sets and clears it.
  std::atomic<Media*> media_ptr{nullptr};
  KvsLink link(options, KvsLink::Hooks{
                            [&](const uint8_t* data, size_t size) {
                              if (Media* m = media_ptr) m->play_talk(data, size);
                            },
                            [&] {
                              if (Media* m = media_ptr) m->request_keyframe();
                            },
                            [&](int kbps) {
                              if (Media* m = media_ptr) m->set_video_bitrate(kbps);
                            },
                        });
  Media media(options, [&](Track track, const EncodedFrame& frame) { link.send(track, frame); });
  media_ptr = &media;

  // The camera and the sound card first: a missing one is a configuration
  // fault, and finding out costs no AWS calls.
  std::string error;
  if (!media.start(error)) {
    std::printf("media: %s\n", error.c_str());
    return kExitConfig;
  }
  bool permanent = false;
  if (!link.start(error, permanent)) {
    std::printf("kvs: %s\n", error.c_str());
    return permanent ? kExitConfig : kExitMedia;
  }

  Report report;
  {
    const LinkCounters counted = link.counters();
    report.begin(media.counters(), &counted);
  }
  auto next_report = Clock::now() + std::chrono::seconds(2);
  StatusLine status(options.status_fd);
  int code = kExitOk;
  while (!g_stop) {
    if (auto failure = media.poll()) {
      std::printf("media: %s\n", failure->c_str());
      code = kExitMedia;
      break;
    }
    if (!link.tick()) {
      std::printf("kvs: no session for %lld s; giving up\n",
                  static_cast<long long>(options.reconnect_timeout.count()));
      code = kExitMedia;
      break;
    }
    status.update(link.state());
    if (Clock::now() >= next_report) {
      const LinkCounters counted = link.counters();
      const char* state = link.state() == LinkState::Live      ? "live"
                          : link.state() == LinkState::Joining ? "joining"
                                                               : "rejoining";
      report.print(media.counters(), &counted, state);
      next_report += std::chrono::seconds(2);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  // Leave the session first, then let go of the camera and the sound card:
  // the daemon may start a recording the moment this exits.
  link.stop();
  media_ptr = nullptr;
  media.stop();
  std::printf("stopped%s\n", g_stop ? " (asked to)" : "");
  return code;
}

}  // namespace

int main(int argc, char** argv) {
  // Line-buffered even into a pipe or the journal: a log that arrives only at
  // exit is no log at all when the exit is a kill.
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  std::vector<std::string> args(argv + 1, argv + argc);
  const ParseResult parsed = parse_options(args);
  if (parsed.help) {
    std::printf("%s", usage().c_str());
    return kExitOk;
  }
  if (!parsed.options) {
    std::fprintf(stderr, "porchlight-call: %s\n\n%s", parsed.error.c_str(), usage().c_str());
    return kExitConfig;
  }
  install_signals();
  gst_init(nullptr, nullptr);

  const Options& options = *parsed.options;
  switch (options.mode) {
    case Mode::Check:
      return run_check(options);
    case Mode::DryRun:
      return run_dry(options);
    case Mode::Call:
      break;
  }
  return run_call(options);
}
