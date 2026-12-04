#include <gtest/gtest.h>

#include "support.h"

namespace porch::test {
namespace {

TEST(Call, StartsImmediatelyWhenNothingElseIsRunning) {
  Harness h;
  h.go_online();

  const auto out = h.send(ViewerRequested{"viewer-1"});

  ASSERT_NE(find<StartCall>(out), nullptr);
  EXPECT_EQ(find<StartCall>(out)->peer, "viewer-1");
}

TEST(Call, WaitsForTheRecorderToFinishBeforeItStarts) {
  Harness h;
  h.go_online();
  h.send(MotionDetected{});

  const auto stopping = h.after(3s, ViewerRequested{"viewer-1"});

  EXPECT_EQ(count<StopRecording>(stopping), 1);
  // The recorder still holds the camera and the sound card until EOS lands.
  EXPECT_EQ(count<StartCall>(stopping), 0);

  const auto finished = h.after(1s, good_clip("evt-1", 4s));

  EXPECT_EQ(count<StartCall>(finished), 1);
  EXPECT_EQ(find<StartCall>(finished)->peer, "viewer-1");
}

TEST(Call, PartialClipIsKeptAndUploadedOnceTheCallEnds) {
  Harness h;
  h.go_online();
  h.send(MotionDetected{});
  h.after(3s, ViewerRequested{"viewer-1"});

  // The clip is worth keeping, but the upstream link belongs to the viewer.
  const auto finished = h.after(1s, good_clip("evt-1", 4s));
  EXPECT_EQ(count<StartCall>(finished), 1);
  EXPECT_EQ(count<UploadClip>(finished), 0);

  const auto left = h.send(CallEnded{"viewer-1", "closed the tab"});
  ASSERT_NE(find<UploadClip>(left), nullptr);
  EXPECT_EQ(find<UploadClip>(left)->event_id, "evt-1");
}

TEST(Call, ASecondViewerJoinsTheSameCall) {
  Harness h;
  h.go_online();
  h.send(ViewerRequested{"viewer-1"});

  const auto out = h.send(ViewerRequested{"viewer-2"});

  ASSERT_NE(find<StartCall>(out), nullptr);
  EXPECT_EQ(find<StartCall>(out)->peer, "viewer-2");
}

TEST(Call, StaysLiveUntilTheLastViewerLeaves) {
  Harness h;
  h.go_online();
  h.send(ViewerRequested{"viewer-1"});
  h.send(ViewerRequested{"viewer-2"});

  const auto one_left = h.send(CallEnded{"viewer-1", "closed the tab"});
  // Still live, so the light does not change.
  EXPECT_EQ(count<SetLed>(one_left), 0);

  const auto both_left = h.send(CallEnded{"viewer-2", "closed the tab"});
  ASSERT_NE(find<SetLed>(both_left), nullptr);
  EXPECT_EQ(find<SetLed>(both_left)->pattern, LedPattern::Idle);
}

TEST(Call, AViewerWhoGivesUpWhileStoppingDoesNotGetACall) {
  Harness h;
  h.go_online();
  h.send(MotionDetected{});
  h.after(3s, ViewerRequested{"viewer-1"});
  h.send(CallEnded{"viewer-1", "gave up"});

  const auto out = h.after(1s, good_clip("evt-1", 4s));

  EXPECT_EQ(count<StartCall>(out), 0);
}

// --- Calls through KVS: porchlight-call, which never sees who is watching ---

VideoTarget channel() {
  return {"porchlight-porch-1", "eu-west-1", "abc.credentials.iot.eu-west-1.amazonaws.com",
          "porchlight-doorbell-video"};
}

ViewerRequested kvs_request() { return ViewerRequested{"kvs", channel()}; }

TEST(KvsCall, StartsPorchlightCallToTheChannelTheServerNamed) {
  Harness h;
  h.go_online();

  const auto out = h.send(kvs_request());

  ASSERT_NE(find<StartCall>(out), nullptr);
  ASSERT_TRUE(find<StartCall>(out)->video);
  EXPECT_EQ(*find<StartCall>(out)->video, channel());
}

TEST(KvsCall, TheCallsStateGoesToTheServerAsItIs) {
  Harness h;
  h.go_online();
  h.send(kvs_request());

  const auto live = h.send(CallStatus{CallState::Live, "412.1"});
  ASSERT_NE(find<ReportCallStatus>(live), nullptr);
  EXPECT_EQ(find<ReportCallStatus>(live)->state, CallState::Live);
  EXPECT_EQ(find<ReportCallStatus>(live)->session, "412.1");

  const auto down = h.send(CallStatus{CallState::Down, ""});
  ASSERT_NE(find<ReportCallStatus>(down), nullptr);
  EXPECT_EQ(find<ReportCallStatus>(down)->state, CallState::Down);
}

// A server that restarted knows nothing of the call; the next keepalive tells
// it, rather than the next change, which may never come.
TEST(KvsCall, EveryRequestWhileLiveIsAnsweredWithTheSession) {
  Harness h;
  h.go_online();
  h.send(kvs_request());

  // Not yet live: nothing to say.
  EXPECT_EQ(count<ReportCallStatus>(h.after(60s, kvs_request())), 0);

  h.send(CallStatus{CallState::Live, "412.1"});
  const auto keepalive = h.after(60s, kvs_request());
  ASSERT_NE(find<ReportCallStatus>(keepalive), nullptr);
  EXPECT_EQ(find<ReportCallStatus>(keepalive)->session, "412.1");

  // Lost its session: not live until it says so again.
  h.send(CallStatus{CallState::Down, ""});
  EXPECT_EQ(count<ReportCallStatus>(h.after(60s, kvs_request())), 0);
}

TEST(KvsCall, TheServersCallEndStopsIt) {
  Harness h;
  h.go_online();
  h.send(kvs_request());

  const auto out = h.send(CallEndRequested{});
  EXPECT_EQ(count<StopCall>(out), 1);
  // Once: the call's exit is what ends it.
  EXPECT_EQ(count<StopCall>(h.send(CallEndRequested{})), 0);

  h.send(CallStatus{CallState::Ended, ""});
  const auto ended = h.send(CallEnded{"kvs", "ended"});
  ASSERT_NE(find<SetLed>(ended), nullptr);
  EXPECT_EQ(find<SetLed>(ended)->pattern, LedPattern::Idle);
}

// LiveKit's script ends its own call when the room empties.
TEST(KvsCall, CallEndMeansNothingToALiveKitCall) {
  Harness h;
  h.go_online();
  h.send(ViewerRequested{"viewer-1"});

  EXPECT_EQ(count<StopCall>(h.send(CallEndRequested{})), 0);
  EXPECT_EQ(count<StopCall>(h.after(10min)), 0);
}

TEST(KvsCall, StopsItselfWhenTheServerStopsAsking) {
  Harness h;
  h.go_online();
  h.send(kvs_request());
  ASSERT_TRUE(h.core().next_deadline());

  // Each keepalive pushes the end back.
  h.after(60s, kvs_request());
  h.after(60s, kvs_request());
  EXPECT_EQ(count<StopCall>(h.after(149s)), 0);
  EXPECT_EQ(count<StopCall>(h.after(1s)), 1);
  EXPECT_EQ(count<StopCall>(h.after(60s)), 0);
}

// The deadline is a timer the daemon must arm, not one it may notice later.
TEST(KvsCall, TheDeadlineIsOneTheLoopWakesFor) {
  Harness h;
  h.go_online();
  h.send(kvs_request());
  const auto deadline = h.core().next_deadline();
  ASSERT_TRUE(deadline);
  EXPECT_LE(*deadline, h.now() + h.policy().call_keepalive);
}

// Asked for again while it was stopping: the media side starts it again once
// the old one has let go, so the deadline runs again from that request.
TEST(KvsCall, AskedForAgainWhileStoppingItRunsOn) {
  Harness h;
  h.go_online();
  h.send(kvs_request());
  h.send(CallEndRequested{});

  const auto again = h.after(2s, kvs_request());
  EXPECT_EQ(count<StartCall>(again), 1);
  EXPECT_EQ(count<StopCall>(h.after(149s)), 0);
  EXPECT_EQ(count<StopCall>(h.after(1s)), 1);
}

TEST(KvsCall, CallEndBeforeTheRecorderLetGoMeansNoCall) {
  Harness h;
  h.go_online();
  h.send(MotionDetected{});
  h.after(3s, kvs_request());

  h.send(CallEndRequested{});
  const auto finished = h.after(1s, good_clip("evt-1", 4s));

  EXPECT_EQ(count<StartCall>(finished), 0);
}

TEST(KvsCall, AfterACallHasEndedTheNextIsANewOne) {
  Harness h;
  h.go_online();
  h.send(kvs_request());
  h.send(CallStatus{CallState::Live, "412.1"});
  h.send(CallEndRequested{});
  h.send(CallStatus{CallState::Ended, ""});
  h.send(CallEnded{"kvs", "ended"});

  const auto next = h.after(30s, kvs_request());
  ASSERT_EQ(count<StartCall>(next), 1);
  // The old session is not passed off as this call's.
  EXPECT_EQ(count<ReportCallStatus>(next), 0);
}

}  // namespace
}  // namespace porch::test
