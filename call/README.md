# porchlight-call

The doorbell's side of a live view through Amazon Kinesis Video Streams
(KVS) WebRTC, in **Multi-viewer** (storage session) mode. It replaces
`pi/webrtc-video.py` and LiveKit.

`porchlightd` starts it when the server says a viewer wants to watch and stops
it with SIGTERM when the server says the last one has gone. Its only peer is
AWS's storage session, which copies the stream out to every viewer - so,
unlike `webrtc-video.py`, it never sees who is watching and never decides on
its own that the call is over.

```
libcamerasrc -> (clock) -> I420 -> x264 (constrained baseline) -> appsink --\
                                                                             > writeFrame -> storage session -> viewers
alsasrc -> 48 kHz mono -> webrtcdsp -> opusenc ----------------> appsink --/

alsasink <- level <- webrtcechoprobe <- opusdec <- appsrc <- every viewer's voice, mixed by AWS
```

Credentials come from this doorbell's own IoT certificate (the one the bridge
uses for MQTT), through IoT Core's credentials provider and a role alias whose
role reaches only `channel/porchlight-<thing>` and `stream/porchlight-<thing>`.
Where to connect - channel, region, credentials endpoint, role alias - comes
from the server in `viewer-requested`; nothing account-specific is in the image.

## Layout

| File | What |
|---|---|
| `src/options.*` | Arguments, checked before anything is opened. Pure. |
| `src/pipeline_text.*` | The two GStreamer launch strings, and the reasons for each setting. Pure. |
| `src/bitrate.*` | The video bitrate controller, fed by congestion feedback. Pure. |
| `src/media.*` | The pipelines at run time: camera and echo-canceller settings applied only where the element has them, frames out, a viewer's voice in, keyframe requests. |
| `src/kvs_link.*` | Credentials, the signaling channel, the one peer connection, rejoining. |
| `src/main.cpp` | Modes, signals, exit codes, the two-second report. |
| `kvs-roots.pem` | The roots trusted for AWS; see below. |
| `tests/` | GoogleTest for the pure parts. Links nothing else. |

## Building in WSL

The pure parts and their tests need only a compiler:

```bash
cmake -S call -B build-call -DPORCHLIGHT_CALL_PROGRAM=OFF && cmake --build build-call -j4
ctest --test-dir build-call --output-on-failure
```

The program needs GStreamer and the KVS WebRTC C SDK, built **with its own
libwebsockets**:

```bash
sudo apt-get install -y pkg-config libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev \
  gstreamer1.0-plugins-{base,good,bad,ugly} libsrtp2-dev
git clone --depth 1 --branch v1.20.1 https://github.com/awslabs/amazon-kinesis-video-streams-webrtc-sdk-c.git ~/kvs/sdk
cmake -S ~/kvs/sdk -B ~/kvs/sdk/build -DBUILD_DEPENDENCIES=OFF -DBUILD_WEBSOCKETS=ON \
  -DBUILD_USRSCTP=ON -DENABLE_DATA_CHANNEL=OFF -DBUILD_SAMPLE=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build ~/kvs/sdk/build -j4
cmake -S call -B build-call -DKVS_SDK_ROOT=$HOME/kvs/sdk -DCMAKE_BUILD_TYPE=Release
cmake --build build-call -j4
```

Ubuntu has no `webrtcdsp`, so in WSL run with `--aec off`.

**The libwebsockets matters.** Against Ubuntu's 4.3.3, every join waited about
three seconds before the request left: the SDK's HTTPS calls need a lock the
signaling socket's thread holds while it waits for events, and the wake-up the
SDK sends it was not acted on promptly. AWS's offer came 4.5-5 s after the
socket was up. With the SDK's pinned 4.3.10 it came in 0.6-0.7 s. The image
must build the same way, not with Buildroot's libwebsockets.

`usrsctp` is required by the SDK's CMake even with data channels off.

## Running

```bash
porchlight-call --dry-run --video test --audio test --talkback null --aec off   # pipelines only, no AWS
porchlight-call --check --channel … --region … --thing … --credentials-endpoint … --role-alias …
porchlight-call --channel … --region … --thing … --credentials-endpoint … --role-alias …
```

Every two seconds it prints what crossed each boundary: frames encoded, sent,
made while nobody could receive them, a viewer's voice frames and their level.
Exit codes: 0 stopped, 1 configuration (will fail the same way again), 2 media.

## The trusted roots

`kvs-roots.pem` holds Amazon Root CA 1-4 and Starfield Services Root G2,
copied from Ubuntu 24.04's ca-certificates with their SHA-256 fingerprints
written above them. With the whole system bundle as the CA file, the SDK's TLS
failed to find an issuer for the KVS endpoints' chain (it ends in a
Starfield-to-Amazon cross-sign), although each of the two roots that matter
worked on its own. The five cover both ways AWS may present the chain. Check
each fingerprint against a second source before changing the file.

## What was measured (WSL, 2026-12-03)

- A doorbell started from nothing: live in **3.6-4.8 s** (lookups ~1 s, join
  1.8-3.3 s, connected 0.9-1.5 s after the offer), 17 of 19 runs. Two failed
  ICE and rejoined; one join took 14 s (the SDK waits 6 s for the offer, then
  asks again).
- A viewer joining a live doorbell: first frame **1.7 s** after the join call,
  0.1 s after connecting. A viewer that joins *before* the doorbell is live is
  connected and then dropped, so the server joins viewers only after the
  doorbell reports live.
- H.264 640x360 at 30 fps out; a viewer's voice back at 50 frames/s.
- SIGTERM ends a session in about 0.25 s.

ICE gathering is cut to 4 s and connection checks to 6 s (the SDK's defaults
are 10 and 12), so a failed attempt costs half as long before the rejoin.
