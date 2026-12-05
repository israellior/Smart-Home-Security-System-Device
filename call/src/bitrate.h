#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace porch::call {

// The video bitrate, steered by the congestion feedback (TWCC) the SDK hands
// back for the one link this doorbell has: to AWS's storage session.
//
// Adapted from the KVS SDK sample's sampleOnPeerCongestionFeedback: loss and
// delay trend each say "congested" or "clear", congestion cuts the rate by the
// worse of the two factors, clear lets it climb by a fixed step. Rate-limited
// to one change per quarter second, because a report arrives with every
// feedback packet and x264 reconfigures on each change.
class BitrateController {
 public:
  BitrateController(int min_kbps, int start_kbps, int max_kbps);

  // A session has just come up. Its first seconds of feedback are noisy -
  // on the Pi the very first report read a 5 ms delay trend and halved the
  // picture the moment the viewer first saw it - so for kWarmUp the reports
  // only feed the loss average, and the rate is left alone.
  void begin(std::chrono::steady_clock::time_point now);
  static constexpr std::chrono::seconds kWarmUp{2};

  // One congestion report. Returns the new bitrate when it should change now,
  // nothing when it holds or a change was made too recently.
  std::optional<int> on_feedback(std::chrono::steady_clock::time_point now, uint64_t tx_packets,
                                 uint64_t rx_packets, double delay_trend_ms);

  int current_kbps() const { return current_; }
  double average_loss_percent() const { return average_loss_; }

 private:
  int min_;
  int max_;
  int current_;
  double average_loss_ = 0.0;
  std::optional<std::chrono::steady_clock::time_point> last_change_;
  std::optional<std::chrono::steady_clock::time_point> warm_until_;
};

}  // namespace porch::call
