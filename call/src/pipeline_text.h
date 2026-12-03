#pragma once

#include <string>

#include "options.h"

namespace porch::call {

// The two GStreamer pipelines as launch strings. Pure, so what the call asks
// GStreamer for is checkable without GStreamer.
//
// Two pipelines in one process, as webrtc-video.py had them: the echo
// canceller (in capture) finds its probe (in playback) by name, and the two
// have to share a process for that - not a pipeline.
//
// Element names the runtime looks up: camera, clock, encoder, video (appsink),
// mic, aec, opus, audio (appsink); talk (appsrc), aecprobe, talklevel, speaker.

// Camera (or test picture) to H.264 in the profile KVS requires, and microphone
// (or test tone) through the echo canceller to Opus. Two appsinks.
std::string capture_description(const Options& options);

// A viewer's voice, as Opus frames pushed into an appsrc, to the speaker.
// Empty when talkback is off.
std::string playback_description(const Options& options);

// Whether the echo canceller is in the capture pipeline. It needs its probe,
// which only exists when there is a way back to play, and a microphone to
// clean - otherwise webrtcdsp waits for a probe that never appears.
bool uses_echo_cancel(const Options& options);

// The sensor mode that keeps the wide lens wide; see pipeline_text.cpp.
inline constexpr const char* kFullFrameMode = "sensor/config,width=2304,height=1296,depth=10";

}  // namespace porch::call
