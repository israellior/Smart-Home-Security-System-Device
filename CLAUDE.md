# CLAUDE.md

Working notes for this project. Read this first; update it at the end of any session
that changes something here. Last updated 2026-12-02.

**Also read [DESIGN.md](DESIGN.md)** and
[docs/server-brief.md](docs/server-brief.md). This file describes the present.
DESIGN.md describes how the finished system is meant to work — remote access,
auth tokens, an SFU, 1–5 viewers per Pi — and those decisions are settled. The
brief is the contract with the app server, and **where this file and that one
disagree, that one wins**.

The five-step plan below is finished. What replaced it is a doorbell whose call
publishes to LiveKit Cloud. **As of 2026-09-28 the live call has run on the Pi
in both directions**, started by `porchlightd` from the app's Watch button —
picture and sound out, a viewer's voice out of the doorbell's speaker. What has
still never been checked is echo cancellation. See "Read this first".

## What this is

A learning project, not production software. It began as a crude PCM-over-HTTP
intercom, became a hand-negotiated WebRTC call between one browser and the Pi,
and is now a doorbell: `porchlightd` decides what the device does, and the live
call publishes to **LiveKit Cloud** so that it works from anywhere rather than
across one LAN.

The Pi and the viewers both connect *outward* to LiveKit, so no home router has
to accept an incoming connection and no TURN relay is needed. The app server
mints tokens and is never in the media path.

Phase 2 — opening the boxes and rewriting RTP, the jitter buffer, V4L2 capture
and signaling by hand — is still the point of the exercise. Moving to LiveKit
moved it further away rather than cancelling it: there is no `webrtcbin` in the
tree any more, and what replaced it hides more, not less. What that code taught
is under "What the webrtcbin version taught" below, and the code itself is in
the git history.

**The original PCM intercom was deleted on 2026-09-19.** It streamed raw 16-bit
LE PCM over plain HTTP — `arecord | curl` → `POST /stream` → WebSocket → Web
Audio, with `GET /talk` for the way back, and a hand-written jitter buffer and
resampler in the browser. WebRTC replaced every part of it, so it went, along
with `public/index.html`, `public/mic-worklet.js`, `pi/intercom.sh`,
`tools/tone.js`, `tools/talk-monitor.js`, `tools/talk-test.js`, the old
`README.md`, and about half of `server.js`.

Phase 2 was going to use it as a reference for hand-writing those layers again.
If that turns out to matter, it is in this conversation's history and nowhere
else — there is still no git repository (open problem 2).

## Where we are

The five-step plan below is finished, and then the ground moved: the call does
not negotiate with a browser any more. It publishes to **LiveKit Cloud**, and
the viewer is the app rather than a page served from here.

| Step | What | Status |
|---|---|---|
| 0 | Read the existing project | **done** |
| — | Install GStreamer on the Pi, verify hardware | **done** |
| 1 | Video only, `videotestsrc`, Pi → browser | **done**, and since replaced |
| 2 | Add the Pi's microphone (Opus) | **done**, and since replaced |
| 3 | Add browser mic → Pi speaker | **done** — it was a call |
| 5 | Swap `videotestsrc` for `libcamerasrc` | **done 2026-09-22 — a real camera** |
| 4 | Echo cancellation (`webrtcdsp`) | **runs on the Pi 2026-09-28 — never listened for.** Whether it cancels is unknown |
| — | The call publishes to LiveKit | **done 2026-09-28** — camera, mic and talk-back on the Pi, through the app |
| — | `porchlightd` starts the call for real | **done 2026-09-28** — Watch in the app, `viewer-requested`, the call, and it ends itself |
| — | The button, the PIR and the LED on real GPIO | **done 2026-09-26** — button, PIR and chime under systemd. LED line opens; its patterns not yet watched |
| — | Provisioning, and a link that comes and goes | **provisioning done 2026-09-26** (`--image --apply`, `--verify` 3 of 3). Reconnecting never drilled on the Pi |
| — | A device that ships: identity at the factory, wi-fi from a phone | **done 2026-09-26** — porch-2 from a birth certificate, set up from a phone, claimed in the app |
| — | Clips of the right length | **fixed 2026-09-26** — every clip claimed 204 hours; see "The clock" |
| — | An image of our own, built with Buildroot | **runs on the Pi 2026-10-13** on branch `product-image` — from a freshly flashed card: birth certificate, setup access point, one Connect from a phone, then `porchlightd` as a service with GPIO and its bridge; porch-2 online in the app; a press chimes, rings, and records a 15 s clip that uploads; Watch starts a call both ways and it ends itself. Upstream libcamera with one patch of ours, so the full sensor mode since release-9. See `image/buildroot/README.md` |
| — | A/B updates: U-Boot chooses a slot, RAUC writes the other | **runs on the Pi 2026-10-14** from a freshly flashed release card: a signed bundle into the spare slot keeps the identity and is marked good after 60 s steady; a broken one is marked bad at 318 s and the Pi falls back on its own. The boot partition is not updated by bundles, and the image still has development access and a development signing key |
| — | A read-only system slot | **runs on the Pi 2026-10-14** (release-4, then release-6 into B): root `ro`, `/var` in RAM, the log and the clock file on `/data`, one machine ID kept by U-Boot so the log runs across both slots. Survived a power cut mid-recording, and the hardware watchdog reset a crashed kernel in under 30 s. Release-7 is the first good one: release-4 cannot install updates without `rauc --mount=/run/rauc`, and release-6's RAUC refuses its own config. The boot partition is read-only since release-8 |
| — | U-Boot's environment in two raw copies | **runs on the Pi 2026-10-14** (release-8, a reflash: partitions now on 4 MiB): a copy torn on purpose was passed over for the other, and the Pi booted with its machine ID and slot counters |
| — | The full 120° camera view | **runs on the Pi 2026-10-14** (release-9, as a bundle): a patch adds `sensor-config` to upstream `libcamerasrc`; clips and calls select 2304×1296 and the call holds 30 fps |
| — | A smaller image | **runs on the Pi 2026-10-15** (release-10, a clean build, as a bundle): 296 → 228 MiB, bundle 120 → 89 MB. Kernel cut by `localmodconfig` to `kernel-modules.txt` (1904 modules → 72), checked at every build; `voaacenc` instead of FFmpeg, with a fallback for configs on `/data` that still say `avenc_aac`; no udev hwdb. Built-in drivers, and so the 23 MiB `Image`, not yet cut |
| — | The Wi-Fi signal, reported to the app | **written 2026-10-15, never run on the Pi.** `server-bridge.py` reads `/proc/net/wireless` every 30 s and sends `{"type":"link","rssi":…}` on a 3 dB change; the app shows bars on the device page and "Weak Wi-Fi" over the call. Only the parser was checked, against sample files. See `docs/server-brief.md` |
| — | Person detection gates the motion alert | **runs on the Pi 2026-10-18** (release-19, a clean build, installed by hand as a bundle): LiteRT and the model in the image, `detect.enabled` set on porch-2 only. Real visitors alert in ~1.4 s at 0.50–0.68; motion with nobody in view deletes its clip and sends nothing. Scores sit close to the 0.50 line — see "Person detection" |
| — | Faces recognised in the recorder, steps 3–4 of the face plan | **runs on the Pi 2026-10-19** (release-21, `detect.faces` on porch-2 only): after a person, the head end of the person's box is cut from the camera's 2304×1296 second stream, the face found (BlazeFace), coded (SFace, our TFLite conversion) and matched against `/data/faces/faces.json`. The owner, saved by hand as `p_0001` from four capture frames, was named at 0.65 with a 203 px face, person + face 1.85 s after the PIR; the alert carried `meta.faces`, which the server already stores. Release-20 had the face stream in an appsink and **every clip with faces on hung at its stop and was lost** — an appsink will not pass EOS holding an unpulled frame; release-21 uses a fakesink's `last-sample`, and clips finish `ok=true`. Bundle 100 → 137 MB (SFace float32). **Never tried against a second person**; thresholds are placeholders until step 5 |
| — | Faces from the server, step 6 of the face plan | **runs on the Pi 2026-10-23** (release-22, a clean build, as a bundle): the hello carries `faces: {model, revision}`, the server answers with the whole list as `faces-sync`, the bridge runs `porchlight-faces.py sync`, and `faces-status` goes back per photo. Six selfie crops uploaded with the app server's `scripts/add-face.mjs` were fetched and coded 7 s after porch-2 reconnected, 5 of 6 usable, and replaced the hand-made `p_0001`. Pillow is in the image for the JPEGs. Contract in `docs/server-brief.md` |
| — | A longer look for a face, and rings by name | **runs on the Pi 2026-10-23** (release-23, installed by hand, **published 2026-10-24**; porch-2 has `ring_wait_seconds: 4`): after the person, faces are looked for until `detect.face_seconds` (6) - stopping at the first name or the fourth unknown face - with the person's box found again before every frame; the core's wait grows by the same. A ring with faces on holds its alert up to `detect.ring_wait_seconds` (3) for a name, from a recording that looks only for who (`record-clip.py --ring`); a ring during a motion that already named someone carries that name at once. Measured: motion named at 0.70–0.73, 2.6 s after the PIR, once only on the fifth frame 2.9 s into the search (the old 1.5 s would have missed it); a ring from cold named at 0.62, 2.96 s after the press - **36 ms inside the 3 s**, so 4 s is probably the right wait. The app's Face ID-style scan, step 7, is in the app repo |
| — | The link through AWS IoT Core: MQTT, its only way to the server | **MQTT-only from release-25, 2026-12-02** (the WebSocket and its fallback removed from the bridge and the server; a doorbell's hello on the socket is refused with 1008). **Runs on the Pi 2026-12-02** (release-24, a clean build, published and installed with Update now): porch-2 asked for its own certificate and was on MQTT 1 min 43 s after Update now, and connected, Watch, a ring and the Wi-Fi list all worked over it; the slot was kept. Before that, run from a laptop against the live server. `server-bridge.py` makes its own key, asks the server for a certificate with its credential, and speaks MQTT 5 to IoT Core on 443; the daemon is unchanged. Test doorbell `porch-test`, the real bridge with the image's paho 2.1.0: certificate and `online` in 2.3 s, a ring acked in 0.4 s, Watch, `--probe`, a restart, deletion (`removed`; the server retired the certificate and the thing), and a dead certificate renewed into a 401 and `fatal: credential-rejected`. **paho 2.1.0 cannot read "session taken over"**, so the backoff now resets only after a connection lasts a minute: two bridges with one identity traded places about once a minute, not every second. Unit tests in `pi/tests/test_server_bridge.py`. See `porchlightd/docs/protocol.md` |
| — | The call through Amazon KVS: `porchlight-call` | **2026-12-04: the first call through the app on porch-2**, run by porchlightd (the server ends it: `call-end`, or 150 s after the last `viewer-requested`; its state on fd 3 to `up/call-status`). Written 2026-12-03 in WSL. Multi-viewer (storage session) on the KVS C SDK 1.20.1, credentials from the IoT certificate through a role alias. In WSL with a test picture and tone: H.264 640x360 at 30 fps out, a viewer's voice back at 50 frames/s, live 3.6-4.8 s from start in 17 of 19 runs (two ICE failures, rejoined), a viewer's first frame 1.7 s after joining a live session. **The SDK must be built with its own libwebsockets** (4.3.10): against Ubuntu's 4.3.3 every join waited ~3 s more. 30 unit tests. See `call/README.md` |

### Read this first: what has run on hardware, and what has not

Steps 1–3 and 5 were confirmed on the real Pi, and on 2026-09-26 so was the
doorbell around the call: `provision.sh --image --apply`, firstboot, the setup
access point driven from a phone, the claim in the app, and then the button,
the PIR, the chime, and fifteen-second clips recorded and uploaded — all as
systemd services on a unit that is now called `porch-2`.

On 2026-09-28 the live call ran too: Watch in the app, `porchlightd` starting
`webrtc-video.py`, 30 fps and the mic published, and a viewer's voice heard
from the speaker — **after one fix**, see "The speaker must not sync" below.
During that run the Pi's Wi-Fi dropped for about ten seconds (LiveKit and the
daemon's WebSocket timed out together) and both came back on their own, which
is the only evidence so far for reconnecting.

What **has still never been checked on the Pi**: whether echo cancellation
actually cancels, and a deliberate reconnect drill. Do not read the confident
tone of the sections below as evidence for them.

What *was* verified, and how:

| Verified | How |
|---|---|
| Both token endpoints, and exactly what their claims grant | POSTed to the live app server on `localhost:4000` |
| A rejected credential is permanent; an unreachable server is not | same, both paths exercised |
| The LiveKit SDK's real API surface | installed `livekit` 1.1.19 on the dev host and read it |
| That the SDK takes the *address* of a video buffer rather than copying it | read `_utils.get_address` — which is why frames are copied with `bytes()` |
| `build_media_command`, the config reader, the I420 size rule | `ctest`, 92 passing — in WSL, and on the Pi with GPIO on |
| The fault LED, and that a later plain outage cannot cancel it | `ctest` — it is core logic, so it needs no link at all |
| The LED blink table | `ctest` — it is deliberately free of libgpiod so it can be |
| That the GPIO code matches libgpiod's real v2 API | compiled against upstream 2.2's own `gpiod.h`, `-Wall -Wextra -Wpedantic -Wshadow`, clean |
| That a rising edge means "pressed" on an active-low line | read it out of `linux/gpio.h`: v2 edges are logical, "inactive to active" |
| The recorder's pipeline | on the Pi, 2026-09-26: `check-clip.py --drill`, then six real clips of 15.2 s. **The call's pipeline: not at all** — there is no GStreamer on this host or in WSL |
| GPIO lines moving | on the Pi, 2026-09-26: the button on 24 and the PIR on 23 raise events under systemd, built against the Pi's libgpiod 2.2.1 |
| `pi/provision.sh` | on the Pi, 2026-09-26: `--image --apply`, then `--verify` 3 of 3. It kept a days-old binary over a fresh build; fixed to compare them |
| firstboot and the phone setup | on the Pi, 2026-09-26: porch-2 from a birth certificate, `Porchlight-Y6YK` joined from a phone, home wi-fi joined, claimed in the app. It left `/etc/hosts` stale; fixed |
| The bridge's restart backoff, and the fault LED end to end | **drilled in WSL.** Started the daemon with no credential: fault at once, restarts at 1, 2, 4, 8 s, no fork loop. Wrote the credential while it ran and it came up on the next tick with no restart |
| That arming a timerfd for zero seconds disarms it | the same drill printed `starting the bridge again in 0s`, which is how the truncation was found. Both ends of that subtraction now use one `now` |
| `--probe` | on the Pi, 2026-09-26, as the second proof of `--verify` |

So for the call, on the Pi, in this order — each one isolates a different half:

```bash
./check-livekit.sh http://192.168.0.219:4000 porch-1   # the parts, before the whole
./webrtc-video.py --url … --device-id … --credential-file … --dry-run
./webrtc-video.py … --check
./webrtc-video.py … --video test
./webrtc-video.py …
```

`--dry-run` builds and runs the pipeline with **no LiveKit and no token**, and
`--check` fetches both tokens with **no camera**. They exist because the two
halves fail in completely different ways and this host can only test one.

### How the call works now

```
libcamerasrc → clock overlay → I420 → appsink ─┐
                                                ├→ publisher token → LiveKit → viewers
alsasrc → 48 kHz mono → webrtcdsp → appsink ───┘   (canPublish, canSubscribe false)

alsasink ← level ← webrtcechoprobe ← appsrc ←───── listener token ← LiveKit ← a viewer
                                                   (canSubscribe, canPublish false)
```

**Two tokens, two connections, one process.** The app server mints a publisher
token (`canPublish`, `canSubscribe: false`) and a listener token (the reverse),
both two minutes long and both scoped to `device-porch-1`. `canSubscribe: false`
is a claim *inside* the token that LiveKit rejects on, not a policy the app
server enforces — so a leaked publisher token cannot be turned into a way to
watch the house. They are not interchangeable and must not be merged.

**Tokens are fetched fresh on every connection attempt and never cached.** A
token is needed to join and for nothing after that, so expiry needs no handling
beyond not keeping one: a reconnect mints another.

**The Pi appears in the room as two participants**, `device:porch-1:pub` and
`device:porch-1:sub`. The `:sub` half publishes nothing, ever. Anything counting
who is in the room has to skip identities starting `device:` — `is_viewer()`
does, and the viewer app must too, or the Pi looks like its own audience and the
call never ends. This is written up for the app in `docs/server-brief.md`.

**The call ends itself.** The listener connection is the only thing that can see
who is in the room, so it decides: `--linger` seconds (3) after the last viewer
leaves, or `--idle-timeout` (30) if nobody ever arrived, the process exits, and
`porchlightd` learns that from a pidfd. There is no "call ended" message on any
socket.

**There is no signaling socket of ours in the media path at all.** The daemon's
bridge holds the device's one link to the app server — MQTT through AWS IoT
Core. `viewer-requested` is still the
cue, still delivered there, and still not an offer; `peer` is kept
only so the daemon knows which viewer a later `CallEnded` belongs to, and is
never passed to the media process.

### Route A, and why not WHIP

The choice was participant tokens with the LiveKit SDK (Route A) against WHIP
ingress with `whipsink` (Route B). **Route A**, and the deciding facts were not
the ones either side of the argument started with:

- **`whipsink` is in `gst-plugins-rs`, and Debian 13 does not package it.** So
  is `livekitwebrtcsink`. Both GStreamer routes need a Rust toolchain and an
  hour of `cargo` on a Pi 4; WHIP is not the cheap option, it is the same cost
  plus a server change.
- **WHIP is publish-only.** The downlink is *subscribing*, which needs a
  participant connection anyway — so Route B is Route A plus a second transport
  and a second kind of credential, not instead of it.
- **The encoder chain Route B would have protected is software x264 anyway.**
  `v4l2h264enc` stalls when fed by `libcamerasrc` (see Step 5), so the hardware
  encoder was already unusable with this camera. What the SDK encodes with
  internally is the same kind of software encode it replaces.

What Route A costs is real and worth stating: **frames go through Python**.
640×360 I420 is 345 KB a frame, copied once into Python and once into the FFI,
and the tuned `x264enc tune=zerolatency` chain is gone. What it keeps is
`webrtcdsp` — capture and playback stay in one GStreamer pipeline in one
process, which is exactly what the echo canceller needs.

**If the pure-GStreamer pipeline is ever wanted back**, `livekitwebrtcsink` is
the upgrade path and it takes `signaller::auth-token` — *the same participant
token the server already mints*, and it requires `canSubscribe: false`, which
is already what the publisher token says. The server would not change. Only the
Pi would, and only after `gst-plugins-rs` is built there.

### What the webrtcbin version taught

Steps 1–3 hand-negotiated with a browser over `server.js`. That code is gone
from the tree and lives in the git history; these are the parts worth not
re-learning, because Phase 2 means writing this layer by hand again.

- **Port 0 in an *offer* is not a rejection.** Under `max-bundle` every m-line
  after the first is offered with port 0 and `a=bundle-only`. Port 0 means
  refusal only in an *answer*.
- **Chrome will receive mono Opus but will not send it.** Caps with no
  `encoding-params` emit `a=rtpmap:98 OPUS/48000`, which SDP reads as one
  channel; Chrome's encoder only offers `opus/48000/2`, so it answers
  `m=audio 0 … 0` — its way of saying *unusable*, not *unwanted*. One refused
  m-line stalls the whole BUNDLE group.
- **Every payload type on a bundled transport must be distinct across m-lines**,
  which is why the three tracks were 96, 97 and 98.
- **`addTrack` picks the wrong transceiver** when one is already sending the
  other way: it must be matched by `mid` and attached with `replaceTrack`
  before `createAnswer`.
- **`pad-added` proves nothing about traffic.** webrtcbin takes the SSRC from
  the SDP, so the pad exists before a single RTP packet does. Everything is
  counted at the pad for that reason, and the habit survives into the LiveKit
  version: `video:`, `mic:` and `talk:` are counters, not inferences.
- **The silence that cost an evening was not WebRTC at all** — it was playing
  into `hw:CARD=Headphones` with nothing plugged into it. The HAT has its own
  jack and is a different card.

### The clock: still the most expensive lesson here, and still live code

**`alsasrc` provides a clock and `libcamerasrc` does not.** With both in one
pipeline GStreamer makes the sound card's clock the pipeline clock, while
`libcamerasrc` goes on timestamping from the system monotonic clock regardless.
Every video buffer then reaches the sink with a running time computed by
subtracting a base time in one clock's units from a timestamp in another's, and
**the video branch stalls within a second** — the camera keeps delivering 30 fps
and nothing comes out the other end — while audio, stamped against its own
clock, runs perfectly and hides the cause.

The fix is one line, `pipeline.use_clock(Gst.SystemClock.obtain())`, and it is
still in `webrtc-video.py` for exactly the same reason. **The recorder needs it
too, and a `gst-launch-1.0` command line cannot make that call** — so the
recorder is now `pi/record-clip.py`: `gst-launch -e` plus `--system-clock`.

It used to make the card decline the job instead, with `alsasrc
provide-clock=false`, which a unit test asserted — and **that never worked**.
Every clip came out as ten video frames spread over 204 hours, which a player
shows as a clip 204 hours long. `pi/check-clip.py --drill` (removed
2026-10-01, in the git history) found it on 2026-09-26 by recording six seconds eight ways: `provide-clock=false`,
`slave-method=none` and a 40 ms card buffer all failed identically, and only
the pinned clock recorded a clip. **A test that reads a command line proves the
command line, not the clip.**

`videotestsrc` paces itself off whichever clock the pipeline chose, so Steps 1–3
were immune by accident and this only appeared at Step 5. Every cheap test
misses it:

| Test | Result | Why it proves nothing |
|---|---|---|
| `libcamerasrc ! … ! x264enc ! fakesink sync=false` | 30 fps | no `alsasrc`, so no clock conflict |
| the same with `sync=true` | 30 fps | still no `alsasrc` |
| `--video test` into the real pipeline | works | `videotestsrc` follows the pipeline clock |
| `--audio none` with the camera | works | removes the other clock |
| camera + `--audio alsa` | **stalls** | the only combination that has both |

**So the bisect that finds it is `--audio none`, not any amount of
`gst-launch`** — and for a clip, reading the track timings back out of the
file rather than trusting the exit code, which is what `check-clip.py` did.

### The camera

Four decisions, all still in force:

**`libcamerasrc`, not `v4l2src`.** `/dev/video0` is the sensor and what comes
out of it is raw Bayer — the Pi's ISP is a *separate* device that turns that
into a picture. libcamera drives both halves as one unit. (Phase 2 drives them
by hand; that is the whole point of `/dev/video0` then `/dev/video11`.)

**The imx708 is 16:9 (4608×2592), so the camera default is 640×360, not
640×480.** Asking a 16:9 sensor for 4:3 makes the ISP crop the sides off, which
on the **wide** lens throws away exactly the field of view the wide lens was
bought for. The same default is now in `porchlightd`'s `media` config, and both
warn when they are given something that is not 16:9.

**The full sensor mode is forced.** Left alone, libcamera picks the binned
1536×864 mode for any small request, and that mode reads only the centre
3072×1728 of the array — about 120° of diagonal field of view reduced to about
98. `sensor-config` asks for 2304×1296, which reads the whole array and still
runs at 56 fps.

**Autofocus is set in Python, not in the pipeline string.** libcamera exposes
each sensor control as a GObject property and which ones exist depends on the
sensor and the libcamera version, so a missing one in `parse_launch` would take
the whole pipeline down. `set_focus` and `set_sensor_mode` read
`list_properties()` first and print a note instead. `tune_dsp` now does the same
for `webrtcdsp`, for the same reason. **`af-mode` defaults to *manual* at
lens-position 0, which is infinity**, so leaving focus alone is not a neutral
choice — a doorbell does not move, and `--focus 1.5` is probably what this wants
in the end, since continuous AF visibly hunts on a static scene.

**A new constraint from LiveKit: the picture size must have a width that is a
multiple of 8 and an even height.** GStreamer pads I420 rows up to a multiple of
four and the SDK reads the planes tightly packed. They agree at 640×360, 640×480
and 1280×720 and can disagree elsewhere, and the symptom would be a picture
sheared diagonally rather than an error — so `parse_size` refuses it, the
config reader refuses it, and the frame is dropped with a message if it ever
gets past both.

**`v4l2h264enc` still does not work with `libcamerasrc`** — a plain
`libcamerasrc ! videoconvert ! v4l2h264enc ! fakesink` stalls outright where
`x264enc` runs at 30 fps. It no longer blocks the call, which does not encode in
GStreamer at all, but it still constrains the recorder. Not yet investigated.

### The speaker must not sync

**Found 2026-09-28, on the first real call.** Everything worked except
talk-back: the log read `talk: 102 frames/s, -15 dBFS` — real speech — and
the speaker was silent. The tone test (`audiotestsrc ! … ! alsasink`) and the
chime both played, so the card, the mixer and the amp were fine.

The cause was `sync`. The playback chain's `appsrc` has `do-timestamp=true`,
which stamps each buffer with the running time *as it is pushed*, and the
pipeline declares no latency. So every buffer reaches `alsasink` a few
milliseconds after the moment it is stamped for, and a syncing audio sink
**discards late samples without posting anything**. The `level` element sits
before the sink, which is why the counter looked healthy.

`alsasink … sync=false` fixed it. It is safe because the audio coming out of
LiveKit's `AudioStream` has already been paced by NetEq; the card only has to
play it as it comes. The tone test did not catch this because `audiotestsrc`
is not live and runs on the card's own clock, so nothing was ever late.

**The level meter proves the audio reached the sink, not that the sink played
it.** Same lesson as the pads in Step 5: count at the point of handover, and
know which side of the handover the counter is on.

### Person detection

**Written 2026-10-03, run on porch-2 on 2026-10-18 (release-19).**
`detect.enabled` is `false` in the example config, and off means motion
behaves exactly as it did before; porch-2 has it on in its own config on
`/data`.

The PIR only wakes the camera. The recording starts at once, as before, but
the motion alert is **held** until the camera has looked. The button is not
affected: a ring is proof of a person, so it never waits and is never judged.

- **The detector lives inside `record-clip.py`**, on a second branch of a
  `tee` after the camera caps: leaky queue → `videorate` (5 fps) → scale and
  convert to square RGB → `appsink name=detect drop=true max-buffers=1`. Only
  one process can hold the camera, so it cannot open its own, and the branch
  can only ever lose *detected* frames, never recorded ones.
- **Three verdicts, not two.** `person` releases the alert. `no-person` stops
  the recording, deletes the clip, and replaces the 25 s motion cooldown with
  a 5 s one, so a visitor arriving after the cat is still looked for.
  `unknown` (no runtime, no model, too dark, too slow, stopped first) **alerts
  exactly like `person`**. Only a `no-person` earned on at least `min_frames`
  bright frames can silence anything.
- **The core keeps its own deadline**: window + grace (8 + 3 s) after the PIR,
  then it alerts anyway. A recording that ends without a verdict alerts too.
  The alert is always stamped with the PIR's time.
- **Mid-process events:** a press while looking becomes a ring at once, and the
  motion alert is never sent. A press after `no-person`, while that recording is
  still flushing, rescues the clip as a ring. A viewer while looking cuts the
  recording short, so the verdict is `unknown` and it alerts. Motion during a
  call alerts unjudged, because the call holds the camera.
- **The verdict travels as one JSON line on the recorder's stdout**, which is a
  pipe only when detecting. It is read again after the child exits, because
  epoll can report the pidfd before the pipe, and the verdict must reach the
  core before `RecordingFinished`.
- **When detecting, the recorder runs under the venv's Python**, because the
  inference runtime is a pip package. Otherwise it still runs from its shebang.

**Defaults chosen without the user confirming them** (2026-10-03): fail open
on `unknown`; `no-person` clips are deleted rather than kept for tuning; no
change to the alert protocol, so the app cannot yet tell "person" from
"unjudged motion". At night the camera has no infrared, every frame is under
`min_luma`, and every motion alerts unjudged — safe, but no filtering after
dark.

**In the image** since release-19: `python-ai-edge-litert` installs the
interpreter from Google's cp314 aarch64 wheel, only the six files
`import ai_edge_litert.interpreter` reaches (12 MB of the wheel's 41), and
`porchlight-detect` installs COCO SSD MobileNet v1 quantised (300×300,
Apache 2.0) where `detect.model` looks. Bundle 92 → 100 MB. **Not YOLO from
Ultralytics: it is AGPL**, which matters for a device that ships. Turning it
on is one line, `"detect": {"enabled": true}`, in `porchlightd.json`.

**Measured on porch-2, 2026-10-18:**

| | |
|---|---|
| runtime import / model load | 0.84 s / 92–221 ms, XNNPACK on |
| inference, idle / while x264 encodes | 78 / 82–85 ms a frame (2 threads) |
| frames judged in the 8 s window | 34–35 of 38 (the rest are the 0.5 s settle) |
| CPU, detecting + recording / recording alone | ~133% / ~65% of one core |
| ten clips back to back | 50 → 54 °C; every clip 30.0 fps, nothing lost |
| a person in view | `person` in ~1.4 s, scores 0.50–0.68 |
| motion, nobody in view | `no-person` at 0.27–0.49, clip deleted, no alert |

**Scores sit close to the 0.50 threshold**, real people included. The likely
reason is the input: the 16:9 frame is squashed to a 300×300 square, so a
person reaches the model at about half their width. Fix the input (a square
crop, or a high-resolution crop around the motion) before touching the
threshold. And the first thing to check when it says `unknown, too dark` is
the lens: on 2026-10-18 something covering it gave Y 16 at any exposure.

A healthy run reads `rec: recording id=… looking for a person for 8s`, then
`record-clip: detect: model loaded in … ms`, then the two-second
`detect: N frames in, M judged, D dark, X ms each` counters, and one
`rec: detector: person|no-person|unknown for … (why)`.

### Echo cancellation

`webrtcdsp` on the capture pipeline and `webrtcechoprobe` on the playback
pipeline, **in one process** — they find each other by element name. They were
one pipeline once, and that made the camera wait for a viewer to speak; the
`Media` docstring says why they must stay two. Playback starts first because
`webrtcdsp` looks its probe up once, as it starts. `--aec off` turns both off,
and is automatic when there is no playback to cancel against.

With the speaker no longer syncing, the probe's idea of *when* audio was played
is looser than it was. `delay-agnostic` is on for exactly this, so it should
not matter — but it is one more reason to actually listen for echo.

Only `echo-cancel` is set in the launch string. `delay-agnostic`,
`high-pass-filter`, `noise-suppression` and `gain-control` go through
`tune_dsp`, which checks `list_properties()` first — the set differs between
versions and a missing property in `parse_launch` is fatal.

Until this is confirmed working, the way to keep the mics from hearing the
speaker is still to run headphones-only on the HAT — the WM8960 drives the two
amps separately:

```bash
amixer -c 2 sset "Speaker" 0%     # restore with 82%
```

### Getting a device online, and keeping it there

**Written 2026-09-25. Provisioning ran on the Pi on 2026-09-26; reconnecting
has still never been drilled there.**

Provisioning is one script now. `pi/provision.sh` surveys by default and
changes nothing; `--apply` carries it out; `--verify` runs only the proofs at
the end, which is what to run when a doorbell that used to work has stopped.

```bash
./pi/provision.sh --url https://porchlight.example --device-id porch-1
./pi/provision.sh --url https://porchlight.example --device-id porch-1 --apply
```

**The three proofs are the point of it**, and they are in the order they fail
because in any other order they are indistinguishable:

| | What it proves | What it cannot see |
|---|---|---|
| `server-bridge.py --check` | the credential, the URL, the route | the MQTT connection |
| `server-bridge.py --probe` | the connection the daemon uses: MQTT to IoT Core, to the subscription (needs a certificate: `--iot-certificate`) | the camera, the tokens |
| `webrtc-video.py --check` | both LiveKit tokens | the camera, the card |

A network can carry the first and drop the second. A proxy that opens TLS
and breaks MQTT's ALPN on port 443 is otherwise diagnosed as "the daemon just
sits there", which is where the evening goes. `--probe` takes over a running
daemon's connection, and the bridge is back in seconds.

**The credential is never an argument.** `provision.sh` prompts for it, or
reads a file, and checks that it names *this* device — it is
`pl_<deviceId>_<secret>`, so porch-2's credential on porch-1's card is caught
before anything is installed rather than showing up as close code 4002 an hour
later. It also fixes the ownership trap: a credential at 0600 owned by whoever
typed it is unreadable to the `porchlight` user the unit runs as, and that
fails as an authentication error.

**Four things now separate "the link is down" from "the link is refusing us".**

- `ServerOffline` carries a `permanent` flag, and the LED has a seventh
  pattern, `Fault`, for it: **Offline's exact negative**, lit with two short
  gaps where Offline is dark with two flashes. Offline passes when the network
  comes back; Fault does not, and somebody has to walk up to the doorbell.
  A missing credential, a certificate request answered 401, and a `removed`
  all raise it (close codes 4001 and 4002 did, on the WebSocket).
- **The daemon checks it can read the credential before it starts the bridge.**
  A bridge that dies on a missing file dies instantly, and restarting that
  immediately was a fork loop.
- **The bridge is restarted with a backoff** (`server.restart_backoff_*`, two
  seconds to sixty, reset by the bridge's `online`). The bridge reconnects on
  its own, so it *exiting* never means the network went away. Its own
  reconnect delay resets only after a connection has lasted a minute.
- **The bridge gives up on an unanswered hello after ten seconds.** An open TCP
  connection that nothing is reading looks exactly like a working one.

Everything the server has to do to match is in
[docs/app-server-changes.md](docs/app-server-changes.md) — written against the
real backend, so it names files. The two that are not optional: **4002 means a
site visit**, so nothing transient may ever use it; and **a minted viewer token
is not proof a call started**, because a frame can be written into a half-open
socket for up to thirty seconds.

### A device that ships, and the two programs that make it one

**Written 2026-09-25, and run end to end on the Pi on 2026-09-26** — once, by
hand: a birth certificate minted as `porch-2`, `provision.sh --image --apply`,
the home network deleted, a reboot, and a phone that found `Porchlight-Y6YK`,
got the page and the claim code, handed over the home wi-fi, and claimed the
doorbell in the app. The order that isolates the halves is to start
`porchlight-firstboot` by hand and run `provision.sh --verify` *while SSH still
works*, and only then take the wi-fi away.

The device is being built to go to customers, which invalidated the way it was
provisioned and nothing else. The credential model survives intact — per
device, hashed on the server, shown once — and what changed is that no human
types it.

**One image, and a birth certificate.** Every unit is flashed from the same
image. What makes a unit itself is one file on the FAT boot partition, written
by the production line after flashing, because FAT is the only partition a
laptop can write without help:

```json
/boot/firmware/porchlight.json
{ "deviceId": "porch-1", "credential": "pl_porch-1_...",
  "url": "https://...", "name": "Front Door", "claimCode": "7K2M9P",
  "setupSsid": "Porchlight-7K2M", "setupPassword": "..." }
```

`porchlight-firstboot.py` moves the credential to `/etc/porchlight/credential`
at 0600 owned by `porchlight`, writes the non-secret half to `identity.json`
for the setup page, patches `device_id` and `server.base_url` into
`porchlightd.json`, sets the hostname, and then **overwrites and removes the
file from the boot partition** — which is best effort on a wear-levelled card,
and the honest reason it is safe is that the credential is revocable by
re-minting, not that the bytes are gone.

It **checks the credential names this device** (`pl_<deviceId>_`) before
installing anything. Minting fifty cards is exactly where two rows get crossed,
and the alternative is finding out as close code 4002 at somebody's house.

**Wi-fi comes from a phone.** `porchlight-setup.py` runs before the daemon at
every boot. Connected already? It exits and is never noticed. Not connected? It
becomes a WPA2 access point, serves a page, takes an SSID and a password,
joins, and verifies. Three things about it are rules rather than details:

- **Scan before the access point.** One radio cannot be an access point and
  look for networks at the same time, so the SSID list is captured while the
  device is still a client and cached for the page. Get this backwards and the
  page has nothing to offer.
- **The phone loses the device the moment it tries.** Joining means dropping the
  access point the phone is on, so the POST answers *before* anything happens
  and the outcome is remembered for when the customer comes back. A reply
  written after the radio moves reaches nobody.
- **Wait before deciding.** At boot NetworkManager takes seconds to associate.
  A device that gave up after two would raise an access point in a house whose
  wi-fi works, and never join it again — nobody has any reason to come and tell
  it anything. So: saved profiles means wait (45 s); no saved profiles means
  there is nothing to wait for.

**Verification is staged on purpose**: link, then DNS, then
`GET /api/devices/<id>/self`. A wrong password, a network with no internet and a
network that cannot reach Porchlight are three different things for a customer
to do about, and "could not connect" is none of them. A TLS failure with an
implausible clock is reported as the clock, because a Pi has no battery and
that failure otherwise reads as a broken network.

**The LED is the only output while the phone is elsewhere.** The setup service
holds the GPIO line and porchlightd starts only when it exits `Before=`, no
IPC. Two patterns live in the Python and nowhere else, cross-referenced from
`led_patterns.h` so the whole vocabulary is readable in one place.

**What can be tested here, and what cannot.** `pi/tests/firstboot-drill.sh` is
31 checks over every path of firstboot, and passes — it only writes files.
`pi/tests/setup-drill.sh` drives the whole setup flow against `--fake-nm`, a
pretend radio, and passes: the page, the captive-portal probes, a refused
password coming back as a sentence, and a good one ending the process with exit
0. **`nmcli`, the access point, the scan ordering, the dnsmasq redirect and the
LED are not tested by anything automated and cannot be** on a machine with no
radio; the one run on the Pi above is their only evidence.

**Two traps on the Windows side of minting.** In Git Bash, `node` is wrapped
by winpty, which refuses a redirected stdout: `node scripts/mint-device.mjs
--json > porchlight.json` prints "stdout is not a tty" and leaves an empty
file, having minted nothing. Use `node.exe`. And PowerShell's `>` writes a
byte-order mark, which firstboot now accepts (`utf-8-sig`) and plain
`json.load` does not.

Everything the app server has to change for this is in
[docs/app-server-changes.md](docs/app-server-changes.md), and the one with a
security consequence is **A6: the claim code is not the share code.** A share
code is permanent and a doorbell is bolted to the outside of a house; anyone
who photographs the sticker could otherwise join it to their own account
forever.

### A healthy run

- `camera: sensor mode 2304x1296` and `camera: continuous autofocus`
- `audio: echo cancellation on (echo-cancel, delay-agnostic, …)`
- libcamera's own `Selected sensor format: 2304x1296-SBGGR10_1X10/RAW` and
  `configuring streams: (0) 640x360-YUV420`
- `publisher: joined device-porch-1 as device:porch-1:pub`, then
  `publisher: camera published` and `publisher: microphone published`
- `listener: joined device-porch-1 as device:porch-1:sub`
- `listener: 1 viewer(s): user:…`
- `video:` lines reading `30 fps from the source, 30 published/s`, and
  **staying** that way — this is the line that catches the clock fault
- `mic: 100 frames/s`
- `talk: nothing arriving` until someone holds the button, then a real dBFS
- `room: 1 viewer(s): user:…`

`video: 30 fps from the source, but none reaching LiveKit` is the line that
turns "the picture froze" into a located fault, and it is the direct descendant
of the pad counters from Step 5.

## The machines

**The Pi** — **since 2026-10-12 its card runs our Buildroot image**, not
Raspberry Pi OS. It is device **`porch-2`** on production
(`https://api.porchl.stream`), re-minted with `--force` on 2026-10-13 and
provisioned by firstboot; hostname `porch-2`, at `192.168.0.129` on the home
Wi-Fi, SSH as `root` with the key `~/.ssh/porchlight_ed25519`, which Claude
can use too (`ssh -i ~/.ssh/porchlight_ed25519 -o BatchMode=yes
root@192.168.0.129`). Everything below about Raspberry Pi OS describes the
card's previous life, backed up whole to
`C:\Users\israe\Backups\porch-2-2026-10-12.img` and restored with Raspberry Pi
Imager → *Use custom* - but that backup's credential no longer works, so a
restored card needs another `--force` mint. As that card: user `israellior1`,
SSH by password only, and a different host key (`ssh-keygen -R
192.168.0.129` first). `porch-1` is an older record on the server, still
claimed.

- Raspberry Pi 4 Model B Rev 1.5, kernel 6.18.50+rpt-rpi-v8 (aarch64), Debian 13 trixie
- GStreamer 1.26.2. Verified present: `opusenc`/`opusdec`, `alsasrc`/`alsasink`,
  `audioconvert`, `audioresample`, `webrtcdsp`, `videotestsrc`, `textoverlay`,
  `v4l2h264enc`, `x264enc` — and `webrtcbin`, `rtpopuspay`/`rtpopusdepay`,
  `rtph264pay`, which nothing uses any more
- `appsink`/`appsrc` and `webrtcechoprobe` are what the call needs now, and
  **neither has been confirmed on this Pi** — `check-livekit.sh` is what checks
- Python bindings `Gst` imports; `GstWebRTC` and `GstSdp` did too, and are no
  longer used
- **`v4l2h264enc` exists — this is a Pi 4, which has a hardware H.264 encoder.**
  `/dev/video11` is the encoder, `/dev/video10` the decoder. (Do not repeat the
  earlier mistake of assuming a Pi 5; a Pi 5 has no H.264 encode block, a Pi 4 does.)
  It **stalls when fed by `libcamerasrc`**, though, so `recorder.encoder: "v4l2"`
  is not usable with the camera — see "The camera". `x264enc` carries 640×360/30
  easily. This constrains the **recorder** only: the call does not encode in
  GStreamer at all, so the hardware encoder is no longer on its critical path.
- `libcamerasrc` (`gstreamer1.0-libcamera` 0.7.2) installed 2026-09-22, with
  `rpicam-apps` 1.13.0 already present.
- Audio out available besides the HAT: `card 3` = the Pi's own headphone jack,
  plus two HDMI outputs. **`card 3` produced no sound when tested 2026-09-18**:
  `speaker-test -D hw:CARD=Headphones` opened it, negotiated 48 kHz stereo, ran
  its full period and reported `PCM … 78% … [on]` — and nothing was audible. So
  ALSA is fine and the fault is past it; most likely nothing is plugged into the
  Pi's own jack, the HAT having its own. Do not use `card 3` as a known-good
  output to test against until that is settled.

**The server host** — Windows 11, `192.168.0.219`, Node 24.11.1, npm 11.6.2.
Dependencies are only `express` and `ws`.

**The Wi-Fi network is classified `Private` as of 2026-09-22, and this broke the
Pi's `curl`.** The two `Node.js JavaScript Runtime` inbound rules are scoped to
the **`Public`** profile only, so when the classification changed nothing on the
LAN could reach port 3000 any more. The fix, from an **administrator**
PowerShell, is a rule for the port rather than for `node.exe` — the app rules
would grant every future Node process inbound access on the home network:

```powershell
New-NetFirewallRule -DisplayName "Pi intercom signaling (3000)" -Direction Inbound `
  -Action Allow -Protocol TCP -LocalPort 3000 -Profile Private -RemoteAddress LocalSubnet
```

Port 3000 is history; the app server on **4000** is what the Pi reaches now,
and it needs the same rule with `-LocalPort 4000`. `PUBLIC_API_URL` in the
backend's `.env` is what gets baked into every birth certificate, so it must
be this host's LAN address, never `localhost`.

To check which way round it is now:

```powershell
Get-NetConnectionProfile | Select-Object InterfaceAlias, NetworkCategory
Get-NetFirewallApplicationFilter | Where-Object Program -like '*node*' |
  ForEach-Object { $_ | Get-NetFirewallRule | Select-Object DisplayName, Profile, Action }
```

**The camera** — Raspberry Pi Camera Module 3, **wide** (120° FOV, f/2.2). Sensor
IMX708, 4608×2592, which is **16:9, not 4:3**. It has phase-detect autofocus, which
the fixed-lens Camera Module 2 did not — so `--focus` is a real control here and
would have been meaningless before. Fitted and working 2026-09-22.

It goes in the socket silkscreened **CAMERA**, not the identical-looking one
silkscreened DISPLAY, with the Pi powered off and unplugged. These are bottom-
contact ZIF sockets: the ribbon's silver contacts face **down** into the socket
and the blue stiffener faces up, and the latch has to be pressed back down evenly
on both sides. A ribbon that looks seated but whose latch never clamped is the
most common failure, and it is invisible from software. Reversing a CSI ribbon
does no damage, so when in doubt it costs nothing to try it the other way.

A Pi 4 takes the 15-pin cable the module ships with; the 22-pin adapter cable is
a Pi 5 thing and is not needed here.

The WM8960 HAT covers the GPIO header, not the CSI connector, but it makes the
ribbon awkward to route — seat the ribbon before the HAT goes back on.

If the sensor is not detected, the ribbon is the cause far more often than
anything else.

**Telling a dead cable from a software fault, in one command.** `camera_auto_detect`
runs in the VideoCore firmware before Linux exists; when it finds nothing there is
no overlay, so no sensor in the device tree, no camera I²C bus, no `/dev/video0`
and `No cameras available!` — five symptoms, one cause, and none of them say
*why*. Forcing the overlay by hand skips the firmware's decision and makes the
kernel address the chip directly:

```bash
sudo dtoverlay imx708 && sleep 2 && dmesg | tail -30
sudo i2cdetect -y 10          # the muxed bus the overlay creates; NOT i2c-0
```

It is not persistent, so a reboot undoes it. Read the result like this:

- `imx708 10-001a: failed to read chip id 708, with error -5` — `-EIO`, no ACK on
  the bus. The overlay, the drivers and the regulator are all fine and the module
  is not electrically reachable. **Hardware: seating, cable, or the module.**
  `dw9807 10-000c` failing the same way is the autofocus motor, and confirms the
  overlay matched a Camera Module 3 rather than something else.
- `/dev/video0` appears — the camera is fine and only auto-detect failed; pin it
  with a fixed `dtoverlay=imx708` in `config.txt`.

Three false leads worth not repeating, all of which cost time on 2026-09-22:

- **`dtoverlay -l` lists only overlays applied at *runtime*.** The five in
  `config.txt` never appear there, so an empty list proves nothing either way.
- **`vcgencmd get_camera` is useless here.** All three of its fields —
  `supported=`, `detected=` and `libcamera interfaces=` — read `0` on this OS with
  a fully working camera that `rpicam-hello` was listing at the same moment. It
  briefly looked like the decisive test and is not a test at all.
- **`dtoverlay imx708` failing with "Failed to apply overlay" is good news.** It
  means the firmware already applied it at boot, i.e. the camera *was* detected.
  A reboot is what cleared the hand-applied one, so this error appearing after a
  reseat is the first sign it worked.

**What is actually decisive:** `/dev/video0` existing, a sensor node under
`/proc/device-tree`, and `rpicam-hello --list-cameras` naming the camera.

**Resolved 2026-09-22.** The cause was the ribbon. With it reseated, the firmware
detects the camera at boot on its own and `rpicam-hello` reports
`imx708_wide [4608x2592 10-bit RGGB]` — the *wide* tuning file, which is the
correct one for this module. No `config.txt` change was needed; `camera_auto_detect=1`
does the whole job.

`camera_auto_detect=1` in `/boot/firmware/config.txt` is what loads the sensor
overlay; it is the default.

**The audio HAT** — Waveshare WM8960 Hi-Fi Sound Card HAT. An I²S codec on the GPIO
header, not USB. Two microphones on the board, and speaker + headphone out, so both
directions run through one card — which is why Step 4's echo cancellation is
mandatory rather than optional. ALSA card 2; always address it as
`hw:CARD=wm8960soundcard`, never `hw:2,0`, because card numbers move between boots.

Mixer routing is **correct** and is not the problem. Verified on: `Capture`,
`Left`/`Right Input Mixer Boost`, `Left Boost Mixer LINPUT1`, `Right Boost Mixer
RINPUT1`, `Left`/`Right Output Mixer PCM`. The mics are on INPUT1; LINPUT2/3 and
RINPUT2/3 being off is correct.

**Capture gain is too high, though (2026-09-18).** `Capture` sits at `100%` with
both `Input Boost Mixer *INPUT1` at `100%`, and a 3 s recording peaked at full
scale on both channels (RMS −19.9 dBFS). RMS is a healthy speaking level, so the
peaks are headroom, not loudness — but clipped samples cannot be un-clipped, and
Step 4's `webrtcdsp` cancels a clipped echo far worse than a clean one. Lower
`Capture` first, one control at a time, and re-record to check:

```bash
amixer -c 2 sset "Capture" 80%
arecord -D hw:CARD=wm8960soundcard -f S16_LE -r 48000 -c 2 -d 3 -V stereo /dev/null
                                 # want peak < 99%, RMS still around -20 dBFS
sudo alsactl store               # only once it is right
```

`ADC High Pass Filter` is `off`. Turning it on removes DC and low rumble and is
usually right for voice, but change it separately from the gain or neither result
means anything.

**The button, the PIR and the LED** — fitted 2026-09-23, on BCM lines **24**,
**23** and **25**. They avoid GPIO 2–3 and 18–21, which the WM8960 HAT holds
for its control I²C and its I²S, so the HAT and the doorbell coexist on one
header.

- **Button** — a plain switch to ground on GPIO24, with **no external
  resistor**, so the Pi's internal pull-up holds it high between presses.
  Active low. Debounced by the kernel at 30 ms through the line request.
- **PIR** — an **AM312** on GPIO23, powered from the Pi's **3.3 V** rail, OUT
  to the line, output 3.3 V logic. Active high, and its pulse measures
  **2–2.5 s**. Bias disabled: the AM312 drives both ways and a pull would fight
  it. No debounce — it is a clean digital output, not a contact, and repeats
  are `motion_cooldown_seconds` to handle. (An HC-SR501 would need care here
  instead: its delay pot sets the pulse width, and it wants 5 V.)
  **Wire it by the labels on its own board** — AM312 boards differ, and many
  put OUT in the middle. Miswired on 2026-10-18 it held GPIO23 at a weak high,
  fired only when a wire was plugged, and each change came as a storm of
  hundreds of edges that overflowed the kernel's event queue and made
  journald drop 11,000 lines, verdicts with them. Rewired, each wave was one
  clean 2.75 s pulse. The test that tells them apart in seconds, with the
  daemon stopped: request GPIO23 through Python's `gpiod` (in the image)
  once with pull-up and once with pull-down. A connected, idle AM312 reads 0
  under both; a line that follows the pull is floating. The scripts were
  one-off and were not kept.
- **LED** — one colour, GPIO25 straight into a series resistor and on to
  ground. No transistor, not addressable. Six states, no PWM, so they are told
  apart by blink rate and shape; the table is `io/led_patterns.h`.

**Both inputs are read as asserted on a rising edge**, and polarity is
reconciled per line by `active_low` in the config rather than by choosing a
different edge for each. This is kernel behaviour, not a guess: `linux/gpio.h`
defines the v2 edge flags logically — `EDGE_RISING` is "rising (*inactive to
active*) edges" — and `ACTIVE_LOW` as "line active state is physical low", so
the button's physical fall to ground **is** the rising edge. Backwards, the
doorbell rings on release, which reads as a laggy button rather than as a
polarity fault.

**libgpiod 2.x is required, and 1.x is not a fallback** — the C API is an
unrelated one. Debian 13 trixie has 2.x; Debian 12 and Ubuntu 24.04 both still
ship 1.6.3, which is why none of this could be compile-checked against a
packaged header on the dev host. The backends are behind
`-DPORCHLIGHT_GPIO=ON`, **off by default**, so WSL2 never needs a dependency it
cannot install — and with it off, the tests build but the `porchlightd` binary
does not.

## Open problems

**1. ~~The WM8960 cannot be opened.~~ It records. Do not "fix" it.**

**Resolved 2026-09-18 — the EINVAL is not reproducible.** A plain recording opened
`hw:2,0` at 48 kHz stereo on the first try and captured real audio at
**−19.9 dBFS RMS**, and `webrtc-video.py` built the `alsasrc → opusenc` pipeline
against `hw:CARD=wm8960soundcard` without complaint. No repair was applied; the
card was in exactly the state described below when it worked.

Two earlier claims here were simply wrong and have been struck:

- "its PCM was never fully built" — card 2 has both `pcm0c` and `pcm0p`, and
  `asoc-simple-card` is bound to `soc:sound`.
- "`snd_pcm_open` returns `EINVAL` … at every rate" — it does not. **Why the
  original test failed was never established** and is now moot. If it ever comes
  back, do not trust this section: re-test with a plain `arecord` first.

What survives is a real but non-blocking fragility: the kernel is tainted, two machine drivers still collide at every boot,
and DKMS will rebuild Waveshare's module on the next kernel update. It works
today; it may not survive an upgrade. **Working beats clean — leave it alone
until it actually breaks.**

The collision, from `dmesg`:

```
snd_soc_wm8960: loading out-of-tree module taints kernel.
Error: Driver 'asoc-simple-card' is already registered, aborting...
```

Waveshare's installer left out-of-tree `snd_soc_wm8960*` modules plus a
`wm8960-soundcard.service`. They register a machine driver under the same name as
the kernel's in-tree `simple-audio-card`; whichever loads second aborts. Kernel 6.18
has all of this in-tree, so Waveshare's copies should be removed and the in-tree
overlay (`dtoverlay=wm8960-soundcard`, already in `/boot/firmware/config.txt`) left
to do the work.

**Confirmed on the Pi, 2026-09-18:**

- the modules are DKMS-managed: `wm8960-soundcard/1.0 … installed (Original modules
  exist)`, living at `/lib/modules/$(uname -r)/updates/dkms/`, and `modprobe` picks
  them over anything else
- **nothing** is left under `kernel/sound/soc/codecs/`. That is not damage: DKMS
  moves aside any in-tree module it shadows and restores it on `dkms remove`, which
  is what "(Original modules exist)" means. So `dkms remove … --all` is the step
  that hands the card back to the kernel's own driver.
- `/boot/firmware/overlays/wm8960-soundcard.dtbo` **differs** from the
  distribution's at `/usr/lib/linux-image-$(uname -r)/overlays/`. Waveshare replaced
  it, and it asks for their machine driver, so it has to go back or nothing binds.
- `wm8960-soundcard.service` is enabled and active (and marked executable, which
  systemd complains about at boot)

**`pi/fix-wm8960.sh` was the tool for when it does break**, and was removed on
2026-10-01 with the other one-off checks. It is in the git history: `git show
18c8f4b:pi/fix-wm8960.sh > fix-wm8960.sh`, then copy it to the Pi. It surveyed
by default, and `--apply` moved Waveshare's files to `/var/backups/wm8960-fix`
rather than deleting them, so `--restore` could undo it. After it, the in-tree
driver starts from **its own** mixer defaults, so the routing verified below
will not carry over and has to be set again with `amixer`, then
`sudo alsactl store`.

**2. ~~Still not a git repository.~~ Fixed 2026-09-20** — but it cost something
first. The PCM intercom was deleted on 2026-09-19, eight files and half of
`server.js`, with no way to get any of it back. Work goes on `development` and
reaches `main` when it is confirmed working.

**3. ~~A secure context is needed from Step 3 on.~~ Not ours any more.**
`getUserMedia` still refuses outside a secure context, but nothing on this side
calls it: the Pi does not use a browser, and the viewer is the app, which is
served over HTTPS by the app server. This was only ever a constraint on
`public/webrtc.html`, which was deleted on 2026-09-25.

It is recorded because the reasoning applies to the **device's own setup page**,
which is the next thing to be built: a page the doorbell serves over plain HTTP
on its own access point, to be given a Wi-Fi password. **`http://localhost` is a
secure context and `http://192.168.4.1` is not**, so anything on that page that
needs a secure context — `getUserMedia`, `crypto.subtle` — will refuse, and it
has to be designed around rather than discovered. A form post is fine; a QR
scanner in the browser is not.

**4. ~~Restart the server after pulling changes.~~ There is no dev file server
any more, and nothing replaced it.** `server.js` went on 2026-09-25 with the
rest of the LAN stub, so the Pi's scripts and the daemon's tarball arrive by
`scp` and by nothing else. That is a gap rather than a decision: a shipped
device cannot be updated by hand at all, and the answer is the factory image
and an updater, neither of which exists.

**What survives is how a connection to the server host fails**, because the app
server on :4000 is reached the same way and the symptoms still tell the causes
apart. Reading one as another costs an hour:

| What you see | What it is |
|---|---|
| fast connection refused | nothing is listening — the server is not running |
| **hangs, 0 bytes, no error** | nothing answers the SYN: the Windows firewall, see "The server host" |

A hang is never a wrong path. Check `Get-NetTCPConnection -LocalPort 4000
-State Listen` on the server host first: if something *is* listening and the Pi
still hangs, it is the firewall profile every time.

**5. The Windows clock, which is now load-bearing rather than cosmetic.**
Measured 2026-09-18 at **1.76 s fast** and never synced. Re-measured
2026-09-22: **+0.28 s**, so it has been resynced at some point since and is
fine.

It matters more than it did. It used to inflate only the on-screen glass-to-
glass delay, which is read by a human who can subtract. The app server now
mints LiveKit tokens on this machine with **`nbf` set to the mint time**, so if
its clock ever runs ahead of LiveKit's, every token is *not yet valid* on
arrival — and nothing on the Pi would say so in those words. go-jose's default
leeway is a minute, so there is a lot of room, but the failure mode is
silent-looking and worth knowing exists.

```powershell
w32tm /stripchart /computer:time.windows.com /samples:3 /dataonly   # measure
w32tm /resync                            # if the service is already configured
net start w32time; w32tm /resync         # if it is not running
```

A **negative** stripchart offset means the local clock is **ahead** of true
time, which is the direction that breaks tokens.

**6. The chime cannot play during a call, and nothing handles that.**
`porchlightd`'s `AlsaChime` opens `plughw:CARD=wm8960soundcard` and the call
holds the same card for as long as it is up, so a doorbell press during a live
view will fail to chime. The daemon's own rule is that *the chime never waits
for anything* — it is a local effect and plays whether or not the server has
ever been reachable — and this quietly breaks that. Neither half knows about
the other. Options are a `dmix` plug so both can open it, or routing the chime
through the call's own pipeline. Not yet decided, and it is a real gap.

**7. ~~Nothing installs the call on a Pi.~~ `pi/provision.sh` does, as of
2026-09-25, and ran on the Pi on 2026-09-26.** It installs the packages, the
`porchlight` user and its groups, the venv with `--system-site-packages`, all
three Python halves, the config, the credential, the chime and the unit, then
proves the link three ways and refuses to enable the service until it passes.
Survey by default, `--apply` to act, `--verify` for the proofs alone.

Two things it deliberately does not do. **It does not build the daemon**: a
build takes minutes and fails in ways worth reading — a missing libgpiod 2.x
above all — and burying that in a provisioning run turns one clear compile
error into "the script failed". And **it does not fetch anything over HTTP**:
it works from the source tree beside it, so it does not care whether the tree
arrived by tarball, by scp or by clone, and it needs `porchlightd/` there
anyway for the unit file and the example config.

What remains is packaging: there is still no `.deb` and no image, so the tree
has to reach the Pi somehow before any of this runs.

**8. ~~Two seconds lost at the start of every clip.~~ Cause confirmed and
fixed 2026-10-02; the new unit is not yet installed on the Pi.** The
`porchlight` user's home is `/home/porchlight`, which does not exist, so
GStreamer could not save its plugin registry and rescanned every plugin on
every clip. `GST_DEBUG=GST_REGISTRY:4` showed the scan taking 1.54 s and then
`registry update failed ... No such file or directory`. The MESA line on every
clip was that scan loading the GL and Vulkan plugins. The fix is
`Environment=GST_REGISTRY=/var/lib/porchlight/gst-registry.bin` in
`porchlightd.service`. By hand on the Pi, `gst-inspect-1.0 fakesink` as
`porchlight` went from 1.7 s every run to 0.065 s once cached. Still to check:
the clip start against the alert, once the unit is installed. Even with the
fix, the camera starts cold on every clip; the full answer is a pre-roll
buffer, not yet designed.

**9. The clips are dark.** Seen in the app on 2026-09-26 and not investigated:
the scene, the exposure, and auto-exposure still settling on a camera that is
opened fresh for every clip are all candidates.

**10. The call's log arrives in bursts, up to a minute late.** Under systemd,
`webrtc-video.py`'s stdout is a pipe, so Python block-buffers it: on
2026-09-28 dozens of two-second reports were stamped with the same second in
the journal. It makes timing anything from the log misleading.
`PYTHONUNBUFFERED=1` in the unit, or `-u` on the interpreter, would fix it.

**11. A clip being uploaded is asked for again after the link drops.** Seen
2026-10-23 on weak Wi-Fi: `ServerOffline` marks the upload in flight as
failed and schedules a retry, but the uploader's child is still sending, so
`ScriptUploader` refuses each retry - "asked for X while X is still going" -
and answers failed, at 4, 8, 16 s, until the first send ends. Nothing is lost
and it clears itself; the core should wait for the child, not the link.

**12. The PIR's OUT wire still works loose.** On 2026-10-23 it flooded the
line with thousands of edges a second three times after being reseated, each
flood starting a recording. See "The button, the PIR and the LED" for the
pull-up/pull-down test that tells a loose wire from a working sensor.


## The codebase

```
CLAUDE.md               This file: what exists, and how to work on it.
README.md               The front page on GitHub, for visitors rather than for
                        working on it: what the doorbell does and how it is built.
RUNBOOK.md              Cold start, in order: which terminal, which machine,
                        which command. Assumes everything is already installed.
DESIGN.md               How the finished system is meant to work. Settled decisions.
docs/architecture.md    The three flows as built - alerts, clips, live stream -
                        across the Pi, the app server and the browser. Written
                        from the code. What server-brief.md specifies, this one
                        describes.
docs/server-brief.md    What the app server has to provide, written for whoever
                        builds it. Alerts, the three clip steps, LiveKit tokens.
                        Where this repo and that document disagree, that one wins.
docs/app-server-changes.md
                        The follow-up to the brief: what the app server has to
                        change for a device's first connect, and for a network
                        that comes and goes. Written against the real backend
                        rather than from the brief, so it names files. Two items
                        are required (4002 is a site visit; a minted token is
                        not proof a call started) and the rest are gaps the
                        device survives.
porchlightd/            The C++20 doorbell daemon, with its own README and its own
                        step table. Decides when to alert, record, chime and call.
                        src/io/gpio_input.* is the button and the PIR on one
                        libgpiod request; src/io/gpio_led.* drives the LED and
                        owns the timer that blinks it; src/io/led_patterns.h is
                        the blink table, free of libgpiod so the tests can read
                        it on a machine with no GPIO. All behind -DPORCHLIGHT_GPIO.
                        Every backend is a real one: the keyboard-driven fakes
                        went on 2026-10-01, so the daemon runs on the Pi only
                        and the unit tests run anywhere. The interfaces in
                        front of them (Recorder, ServerLink, Led, ...) went on
                        2026-10-12; src/backends.h names each class directly,
                        so the porchlightd binary is built only with GPIO on.
call/                   porchlight-call, the live call through Amazon KVS WebRTC
                        in Multi-viewer (storage session) mode, in C++20 on the
                        KVS C SDK. Will replace pi/webrtc-video.py and LiveKit.
                        Credentials from the doorbell's own IoT certificate;
                        x264 like the recorder; one peer, AWS's storage session,
                        so porchlightd decides when it ends. Its README has the
                        build (the SDK with its own libwebsockets), the trusted
                        roots and what was measured. Runs in WSL; not yet on
                        the Pi.
pi/webrtc-video.py      The live call. Camera and mic into LiveKit under a publisher
                        token, a viewer's mic back out of the speaker under a
                        listener token, webrtcdsp between them. No SDP, no socket
                        of ours. --dry-run is the pipeline alone, --check the
                        tokens alone. The name is stale and the references are not.
pi/server-bridge.py     porchlightd's link to the app server, as a child process:
                        C++ has no MQTT. MQTT 5 through AWS IoT Core (paho) with
                        a certificate it asks the server for, for a key it makes
                        itself (openssl); with none, no link, and it asks again
                        at every attempt. --check proves the credential over
                        HTTP, --probe the connection - a network can carry one
                        and drop the other. --iot-certificate asks for a
                        certificate now.
pi/upload-clip.py       One clip, in three steps - signed url, PUT, confirm. Judged
                        by its exit code alone; only the confirm earns a 0.
pi/record-clip.py       The recorder, as porchlightd's child: gst-launch-1.0 -e
                        plus the clock pin gst-launch cannot make. SIGINT is
                        EOS, and the exit code is the verdict. With
                        --detect-model it is also the person detector: a thread
                        fed from the pipeline's appsink, one JSON verdict on
                        stdout, any failure in it reported as "unknown". With
                        --faces-store, who - for --face-window seconds after
                        the person; with --ring, only who, for a ring.
pi/porchlight-faces.py  Faces: BlazeFace finds them, a similarity transform
                        straightens each to 112x112, SFace turns it into a
                        128-number code, and the store (ids and codes, no
                        names, no pictures) says who. numpy and LiteRT only.
                        record-clip.py loads it with --faces-store; by hand,
                        find / compare / enroll / match / bench on PPM files.
                        Its SFace is our ONNX-to-TFLite conversion, made by
                        image/buildroot/package/porchlight-face-models/
                        convert-sface.sh and published as the GitHub release
                        face-models-1, which the image downloads by hash.
pi/porchlight-firstboot.py
                        One image becomes one doorbell. Reads the birth
                        certificate off the FAT boot partition, installs the
                        credential 0600, patches device_id and base_url into
                        porchlightd.json, sets the hostname, destroys the file.
                        Idempotent; exit 2 means the card was never minted.
pi/porchlight-setup.py  Wi-fi from a phone. If the device is on no network it
                        becomes one - WPA2 access point, captive portal, a page
                        that lists what it scanned *before* the AP came up -
                        takes an SSID and a password, joins, and verifies in
                        stages so a wrong password and a network with no
                        internet are different sentences. Owns the LED until it
                        exits, which is when porchlightd starts.
pi/systemd/             The two units for those two, ordered before the daemon.
pi/tests/               Shell drills for both, no Pi needed. firstboot-drill.sh
                        looks at the files; setup-drill.sh drives the whole flow
                        against --fake-nm, a pretend radio. test_server_bridge.py
                        is the bridge's logic without a network (unittest):
                        python3 -m unittest discover -s pi/tests -p 'test_*.py'
pi/provision.sh         A fresh Pi to a connected doorbell, in one pass: packages,
                        user, venv, scripts, config, credential, unit - then the
                        three proofs, and it will not enable the service until
                        they pass. Surveys by default and changes nothing; --apply
                        acts, --verify runs only the proofs. Never takes the
                        credential as an argument. --image is the factory
                        build: enable the boot units, expect no credential.
image/buildroot/        A BR2_EXTERNAL tree for Buildroot 2026.02.3: our Pi 4
                        defconfig and board files, so the SD card image builds
                        from this repo. Its README is the build host setup -
                        WSL, a clean PATH, and a symlink because this repo's
                        path has spaces. The factory image that replaces
                        provision.sh: four partitions (boot, slot A, slot B,
                        /data), U-Boot and RAUC for updates, make-bundle.sh
                        to sign one. The signing key is never in this repo.
pi/check-livekit.sh     Read-only check of the call: the venv and the SDK, the GStreamer
                        elements, the credential and what the two tokens grant,
                        and whether anything else holds the camera or the card.
                        Read-only. Run it before the first call on a Pi.
```

**One-off hardware checks were removed on 2026-10-01**: `check-audio.sh`,
`check-camera.sh`, `check-clip.py` and `fix-wm8960.sh`. Each did its job once
— the card, the ribbon, the 204-hour clips, the driver collision — and all
four are in the git history (`git show 18c8f4b:pi/<name>`) if one is needed
again. `package.json` and `package-lock.json` went with them.

**The LAN development stub was deleted on 2026-09-25**: `server.js`, which
served the Pi's scripts by name and ran a signaling switchboard nothing used;
`public/webrtc.html`, the Steps 1-3 viewer that no Pi had answered since the
call moved to LiveKit; `tools/signal-test.js`, the fake peer for exercising
that switchboard; and `tools/clip-stub.js`, the faked clip endpoints. All four
are in the git history and nothing in the tree is Node any longer.

What went with them is the **delivery mechanism**: nothing serves `pi/*` or the
tarball, so both reach the Pi by `scp`. For a device that ships to somebody's
house that was never going to be the answer anyway; the factory image and an
updater are, and neither exists yet.

## The signaling protocol

**This is the *development* protocol. Nothing in this repository speaks it any
more, and nothing implements it either** — `server.js`, `public/webrtc.html` and
`tools/signal-test.js` were the three sides of it and all three were deleted on
2026-09-25. The protocol the Pi actually speaks to the real app server is in
[porchlightd/docs/protocol.md](porchlightd/docs/protocol.md): one link, held
by the daemon's bridge — MQTT through IoT Core — carrying alerts out and
`viewer-requested` in, and no SDP in either direction.

It is written down here because Phase 2 means writing this layer by hand again,
and because the shapes below are what the hand-negotiated version used. Treat
it as a record, not as an interface: there is no code behind it.

All JSON text frames on `/ws`. **The server never parses SDP or candidates** —
it assigns ids, remembers which socket is the Pi, and forwards by `to`, stamping `from`.

Client → server:

- `{type:'hello', role:'pi'|'browser'}` — sign in. A second Pi replaces the first.
- `{type:'request-offer', to}` — a browser asks the Pi to start.
- `{type:'offer'|'answer', to, sdp}`
- `{type:'ice', to, candidate:{candidate, sdpMLineIndex}}`
- `{type:'bye', to}`

Server → client:

- `{type:'welcome', id}` — your own peer id.
- `{type:'status', pi}` — `pi` is the Pi's id or `null`. Broadcast on every peer
  change, so **guard against asking for an offer twice**.
- `{type:'peer-left', id, role}`
- `{type:'signal-error', about, to}` — the named peer was not connected.
- Anything relayed, with `from` added.

The Pi makes the offer (it has the media), the browser answers. ICE candidates from
GStreamer can overtake the offer, so the page queues candidates until
`setRemoteDescription` has run.

**GStreamer gotcha, already hit once:** read `offer.sdp.as_text()` *before* passing
the description to `set-local-description`. That call empties the Python wrapper's
`.sdp`, and the text is then unrecoverable. The same will apply to `create-answer`
in later steps.

**No STUN or TURN.** Both machines are on one LAN, so ICE host candidates are enough.
`iceServers: []` in the page was deliberate.

**Two media, one connection.** `bundle-policy=max-bundle` puts both m-lines on one
ICE transport and one UDP port pair, so there is a single candidate pair to watch
in the stats. The browser builds its own `MediaStream` and adds every incoming
track to it rather than trusting `e.streams[0]`: one element rendering one stream
is what lets it hold the two tracks together.

## Running it

Nothing from this repository runs on the server host any more — the app
server is a separate project, and `RUNBOOK.md` is what starts it.

On the Pi. **`pi/provision.sh --apply` does everything below**, and checks it;
what follows is the same list by hand, which is what to read when one step of
it fails. There is no git clone there and nothing serves the files any more, so
the tree arrives by `scp`:

```bash
git archive --format=tar.gz --prefix=porchlight/ HEAD -o /tmp/porchlight.tar.gz
scp /tmp/porchlight.tar.gz israellior1@192.168.0.129:
# then on the Pi: tar xzf porchlight.tar.gz && cd porchlight
```

The LiveKit SDK is a pip package and `python3-gi` is an apt one, so the call
runs under a venv that can see both. **`--system-site-packages` is not
optional** — without it the SDK imports and `import gi` does not, which reads
as a GStreamer problem and is not one:

```bash
sudo apt install -y gstreamer1.0-libcamera rpicam-apps gstreamer1.0-alsa      gstreamer1.0-plugins-bad python3-gi python3-gst-1.0
sudo python3 -m venv --system-site-packages /opt/porchlight/venv
sudo /opt/porchlight/venv/bin/pip install livekit
```

Then, in this order — each one takes a different half out of the picture:

```bash
./check-livekit.sh http://192.168.0.219:4000 porch-1    # the parts, before the whole

PY=/opt/porchlight/venv/bin/python3
ARGS="--url http://192.168.0.219:4000 --device-id porch-1 --credential-file ./credential"

$PY webrtc-video.py $ARGS --dry-run       # pipeline only: camera, card, caps. No network.
$PY webrtc-video.py $ARGS --check         # tokens only: the credential. No camera.
$PY webrtc-video.py $ARGS --video test    # the whole call, camera taken out of it
$PY webrtc-video.py $ARGS                 # the real thing
```

and the rest of the switches:

```bash
$PY webrtc-video.py $ARGS --focus 1.5             # fix the lens, no AF hunting
$PY webrtc-video.py $ARGS --size 1280x720         # width must be a multiple of 8
$PY webrtc-video.py $ARGS --codec vp8             # if H.264 misbehaves in the app
$PY webrtc-video.py $ARGS --aec off               # it will howl; proves AEC is the cause
$PY webrtc-video.py $ARGS --no-talkback           # one way, but still watches the room
$PY webrtc-video.py $ARGS --audio test            # a tick, while the HAT is down
$PY webrtc-video.py $ARGS --audio none            # video only
$PY webrtc-video.py $ARGS --speaker-device hw:CARD=Headphones
$PY webrtc-video.py $ARGS --pattern smpte         # --video test: bars, not the ball
```

Normally none of this is typed: `porchlightd` runs it on `viewer-requested`,
with `backends.media: "script"` and the `media` block in its config saying which
interpreter and which switches.

**The camera and the sound card each go to one process at a time.** A stray
`rpicam-hello`, a second copy of the call, or `porchlightd`'s own recorder will
hold either, and the failure reads as "cannot open" rather than "something else
has it". `check-livekit.sh` names the pid. It is also why the core stops a
recording and waits for its EOS before it starts a call — and why the chime
cannot play while a call is up, which is a real gap and not yet solved.

`--mic-device` and `--speaker-device` both default to `hw:CARD=wm8960soundcard`.

**The Steps 1–3 viewer is gone.** `public/webrtc.html` asked a Pi for an offer,
and no Pi has answered since the call moved to LiveKit; it was deleted on
2026-09-25 with the rest of the stub. The git history is the record of what
those steps were.

## Conventions

- **Comments say why, not what.** The existing code explains the non-obvious
  decisions (why a video frame is copied with `bytes()` rather than passed as a
  memoryview, why the credential travels as a path, why the recorder pins its
  clock only when the camera is the source). Match that.
- **Counted, never inferred.** A track publishing, a pad appearing and a
  bitrate in the viewer's browser can all look healthy while nothing moves. Every
  direction has a counter at the point where it hands over, and the two-second
  report prints them. This habit has located three separate faults.
- **A property that may not exist is set in Python, not in a launch string.**
  `set_focus`, `set_sensor_mode` and `tune_dsp` all read `list_properties()`
  first and print a note. A missing property inside `parse_launch` takes the
  whole pipeline down.
- **No build step, no framework, no bundler** for the scripts. The one exception is the Pi's venv, which the LiveKit SDK forces — see open
  problem 7.
- **"One at a time, and a new one replaces the old."** Still how the daemon's
  link works: IoT Core drops an older connection with the same client ID, and
  the bridge's backoff keeps two from fighting every second. It no
  longer applies to the call: **one media process serves every viewer**, because
  the Pi publishes one stream and LiveKit copies it out. 1–5 viewers per Pi is
  the target, and that now costs the device nothing.
- **Scripts reach the Pi by `scp`**, never by paste — an indented heredoc
  terminator silently breaks a pasted script. Files here use LF endings; if
  one ever arrives with CRLF, `sed -i 's/\r$//'`.
- **`porchlightd`'s source reaches the Pi the same way, as a tarball.** There is no
  git clone on the Pi, so `git pull` there is not a thing. **Regenerate it after
  every change or the Pi silently builds yesterday's code**, which is exactly what
  happened on 2026-09-22:

  ```bash
  git archive --format=tar.gz --prefix=porchlightd/ HEAD:porchlightd \
    -o /tmp/porchlightd.tar.gz
  ```

  ```bash
  scp /tmp/porchlightd.tar.gz israellior1@porch-2.local:
  tar xzf porchlightd.tar.gz && cd porchlightd
  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j4
  ctest --test-dir build --output-on-failure
  ```

  `git archive` takes only tracked files, so the `build*/` directories and their
  vendored GoogleTest never go near it. The tarball is gitignored.

  **`pi/provision.sh` needs more than that tarball**, which holds `porchlightd/`
  alone. It works from a tree with both `pi/` and `porchlightd/` in it — it
  installs the three Python halves, and it reads the unit file and the example
  config out of `porchlightd/`. Whole-repo archive, then:

  ```bash
  git archive --format=tar.gz --prefix=porchlight/ HEAD -o /tmp/porchlight.tar.gz
  ```

  It fetches nothing over HTTP itself, deliberately: however the tree arrived
  — tarball, scp or clone — is not its business.
- **Nothing here is Node any more.** The last of it went with the LAN stub on
  2026-09-25, and `package.json` followed on 2026-10-01.

## Keeping this file current

At the end of a session that changes any of the above, update: the step table, the
open problems, the file map, and the protocol section if message shapes moved.
Prefer editing a line over appending; this is a description of the present, not a log.
