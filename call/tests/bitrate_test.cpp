#include <gtest/gtest.h>

#include "bitrate.h"

namespace porch::call {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

TEST(Bitrate, StartsWhereAskedWithinTheLimits) {
  EXPECT_EQ(BitrateController(300, 1500, 2500).current_kbps(), 1500);
  EXPECT_EQ(BitrateController(300, 100, 2500).current_kbps(), 300);
  EXPECT_EQ(BitrateController(300, 9000, 2500).current_kbps(), 2500);
}

TEST(Bitrate, AClearLinkClimbsByAFortiethOfTheMaximum) {
  BitrateController b(300, 1500, 2500);
  const auto t = Clock::now();
  // No loss, and the delay falling: both clear.
  const auto next = b.on_feedback(t, 100, 100, -0.5);
  ASSERT_TRUE(next);
  EXPECT_EQ(*next, 1500 + 2500 / 40);
}

TEST(Bitrate, OnlyOneChangeAQuarterSecond) {
  BitrateController b(300, 1500, 2500);
  const auto t = Clock::now();
  ASSERT_TRUE(b.on_feedback(t, 100, 100, -0.5));
  EXPECT_FALSE(b.on_feedback(t + milliseconds(100), 100, 100, -0.5));
  EXPECT_TRUE(b.on_feedback(t + milliseconds(300), 100, 100, -0.5));
}

TEST(Bitrate, AGrowingDelayCutsHard) {
  BitrateController b(300, 2000, 2500);
  const auto next = b.on_feedback(Clock::now(), 100, 100, 6.0);
  ASSERT_TRUE(next);
  EXPECT_EQ(*next, 1000);  // halved
}

// One bad report moves the average by a twentieth: a burst does not halve the
// picture, a sustained loss does bring it down.
TEST(Bitrate, LossIsAveragedBeforeItCuts) {
  BitrateController b(300, 2000, 2500);
  auto t = Clock::now();
  // 50% lost once: the average is 2.5%, neither congested nor clear on loss,
  // and a flat delay is not clear either - so it holds.
  EXPECT_FALSE(b.on_feedback(t, 100, 50, 0.0));
  EXPECT_NEAR(b.average_loss_percent(), 2.5, 1e-9);
  for (int i = 0; i < 40; ++i) {
    t += milliseconds(300);
    b.on_feedback(t, 100, 50, 0.0);
  }
  EXPECT_GT(b.average_loss_percent(), 10.0);
  EXPECT_LT(b.current_kbps(), 2000);
}

// Found on the Pi: the first report of a session read a 5 ms delay trend and
// halved the picture the moment the viewer first saw it.
TEST(Bitrate, ASessionsFirstSecondsDoNotMoveTheRate) {
  BitrateController b(300, 1500, 2500);
  const auto t = Clock::now();
  b.begin(t);
  EXPECT_FALSE(b.on_feedback(t + milliseconds(100), 100, 100, 5.35));
  EXPECT_FALSE(b.on_feedback(t + milliseconds(1900), 100, 100, 5.35));
  EXPECT_EQ(b.current_kbps(), 1500);
  // Past the warm-up, the same report counts.
  const auto next = b.on_feedback(t + BitrateController::kWarmUp + milliseconds(10), 100, 100, 5.35);
  ASSERT_TRUE(next);
  EXPECT_EQ(*next, 750);
}

TEST(Bitrate, NeverBelowTheMinimumOrAboveTheMaximum) {
  BitrateController b(300, 400, 2500);
  auto t = Clock::now();
  for (int i = 0; i < 50; ++i) {
    t += milliseconds(300);
    b.on_feedback(t, 100, 100, 10.0);
  }
  EXPECT_EQ(b.current_kbps(), 300);
  for (int i = 0; i < 200; ++i) {
    t += milliseconds(300);
    b.on_feedback(t, 100, 100, -1.0);
  }
  EXPECT_EQ(b.current_kbps(), 2500);
}

}  // namespace
}  // namespace porch::call
