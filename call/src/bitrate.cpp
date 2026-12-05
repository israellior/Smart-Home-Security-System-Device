#include "bitrate.h"

#include <algorithm>

namespace porch::call {
namespace {

// The SDK's EMA weight: a loss report moves the average by a twentieth of the
// difference, so one bad burst does not halve the picture.
constexpr double kLossWeight = 0.05;
constexpr auto kMinInterval = std::chrono::milliseconds(250);

}  // namespace

BitrateController::BitrateController(int min_kbps, int start_kbps, int max_kbps)
    : min_(min_kbps), max_(max_kbps), current_(std::clamp(start_kbps, min_kbps, max_kbps)) {}

void BitrateController::begin(std::chrono::steady_clock::time_point now) {
  average_loss_ = 0.0;
  last_change_.reset();
  warm_until_ = now + kWarmUp;
}

std::optional<int> BitrateController::on_feedback(std::chrono::steady_clock::time_point now,
                                                  uint64_t tx_packets, uint64_t rx_packets,
                                                  double delay_trend_ms) {
  const uint64_t lost = tx_packets > rx_packets ? tx_packets - rx_packets : 0;
  const double loss = tx_packets > 0 ? 100.0 * static_cast<double>(lost) / static_cast<double>(tx_packets) : 0.0;
  average_loss_ = kLossWeight * loss + (1.0 - kLossWeight) * average_loss_;

  if (warm_until_ && now < *warm_until_) {
    return std::nullopt;
  }
  if (last_change_ && now - *last_change_ < kMinInterval) {
    return std::nullopt;
  }

  const bool loss_congested = average_loss_ > 5.0;
  const bool delay_congested = delay_trend_ms > 0.5;
  const bool loss_clear = average_loss_ <= 2.0;
  const bool delay_clear = delay_trend_ms < -0.1;

  int next = current_;
  if (loss_congested || delay_congested) {
    double loss_factor = 1.0;
    if (average_loss_ > 10.0) {
      loss_factor = 0.7;
    } else if (loss_congested) {
      loss_factor = 0.85;
    }
    double delay_factor = 1.0;
    if (delay_trend_ms > 5.0) {
      delay_factor = 0.5;
    } else if (delay_trend_ms > 1.0) {
      delay_factor = 0.7;
    } else if (delay_congested) {
      delay_factor = 0.95;
    }
    next = static_cast<int>(current_ * std::min(loss_factor, delay_factor));
  } else if (loss_clear && delay_clear) {
    next = current_ + max_ / 40;
  } else if (loss_clear || delay_clear) {
    next = current_ + max_ / 80;
  }
  next = std::clamp(next, min_, max_);

  last_change_ = now;
  if (next == current_) {
    return std::nullopt;
  }
  current_ = next;
  return current_;
}

}  // namespace porch::call
