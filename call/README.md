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

**`--status-fd N`** is how porchlightd hears the call's state: a line on that
descriptor whenever it changes - `live <session>` once a storage session is
up, `down` when it is lost. The session is `<pid>.<join>`, so the server can
tell a rejoin (after which every viewer must join again) from the same session
said twice. Non-blocking, and SIGPIPE is ignored: a daemon that has stopped
reading costs a line, never the call. porchlightd passes a pipe as fd 3, so the
log stays on stdout. In a shell: `porchlight-call … --status-fd 3 3>status.txt`.

## The trusted roots

`kvs-roots.pem` holds Amazon Root CA 1-4 and Starfield Services Root G2,
copied from Ubuntu 24.04's ca-certificates. With the whole system bundle as
the CA file, the SDK's TLS failed to find an issuer for the KVS endpoints'
chain (it ends in a Starfield-to-Amazon cross-sign), although each of the two
roots that matter worked on its own. The five cover both ways AWS may present
the chain. Check each fingerprint against a second source before changing
the file:

| Root | Until | SHA-256 |
|---|---|---|
| Amazon Root CA 1 | 2038-01-17 | `8E:CD:E6:88:4F:3D:87:B1:12:5B:A3:1A:C3:FC:B1:3D:70:16:DE:7F:57:CC:90:4F:E1:CB:97:C6:AE:98:19:6E` |
| Amazon Root CA 2 | 2040-05-26 | `1B:A5:B2:AA:8C:65:40:1A:82:96:01:18:F8:0B:EC:4F:62:30:4D:83:CE:C4:71:3A:19:C3:9C:01:1E:A4:6D:B4` |
| Amazon Root CA 3 | 2040-05-26 | `18:CE:6C:FE:7B:F1:4E:60:B2:E3:47:B8:DF:E8:68:CB:31:D0:2E:BB:3A:DA:27:15:69:F5:03:43:B4:6D:B3:A4` |
| Amazon Root CA 4 | 2040-05-26 | `E3:5D:28:41:9E:D0:20:25:CF:A6:90:38:CD:62:39:62:45:8D:A5:C6:95:FB:DE:A3:C2:2B:0B:FB:25:89:70:92` |
| Starfield Services Root CA - G2 | 2037-12-31 | `56:8D:69:05:A2:C8:87:08:A4:B3:02:51:90:ED:CF:ED:B1:97:4A:60:6A:13:C6:E5:29:0F:CB:2A:E6:3E:DA:B5` |

**Nothing but certificates may be in the file.** libwebsockets parses it
itself, and a comment line above the first certificate made it log
`d2i_X509 failed` once per run. KVS signaling verifies against this file
alone: with an unrelated root in its place (ISRG Root X1) the channel lookups
fail with "unable to get local issuer certificate". The IoT credentials
request (producer-c's) trusts the operating system's roots as well as this
file, so it verifies either way.

## On porch-2, run by porchlightd (2026-12-04)

The first call through the app, porchlightd and the bridge from `/data` by hand:
`viewer-requested` to live in **4.1 s** (joined 2.8 s, live 1.4 s after the
offer), the picture about 2 s later. 30 fps, the bitrate between 1.0 and 2.1
Mbps with up to 2.7% loss on the house Wi-Fi; a viewer's voice at -23 dB on the
speaker; `call-end` stopped it in about a second.

**A viewer must send audio before it gets anything.** The storage session sent
a viewer that offered to send audio but sent none nothing at all - no picture,
no sound - for as long as it waited (30 s); with silence on its sender, both
arrived within two seconds. The app's viewer sends Web Audio silence whenever
it is not talking (`src/lib/kvsViewer.js` in the app repo). A test viewer that
answers receive-only gets the picture without this - which is how the WSL
measurements below missed it.

**The server's role needs `GetDataEndpoint` on the stream** to join a viewer:
AWS checks `DescribeStream` and `GetDataEndpoint` on the stream for
`JoinStorageSessionAsViewer`, as well as the channel. The spike ran as an
administrator and never saw it.

## What was measured (WSL, 2026-12-03)

- A doorbell started from nothing: live in **3.6-4.8 s** (lookups ~1 s, join
  1.8-3.3 s, connected 1.0-2.1 s after the offer). One join in about fifteen
  took 14 s (the SDK waits 6 s for the offer, then asks again).
- **The storage session often sends its ICE candidate before its offer** -
  in every one of ten runs in a row. An early version cleared the queue of
  early candidates when the offer arrived, so the one candidate was lost and
  ICE failed after its timeout; that was every ICE failure seen in WSL (up to
  5 runs in 8). Since the fix, 10 of 10. kvs_link keeps early candidates
  until the offer and clears them only when a new join starts.
- A viewer joining a live doorbell: first frame **1.7 s** after the join call,
  0.1 s after connecting. A viewer that joins *before* the doorbell is live is
  connected and then dropped, so the server joins viewers only after the
  doorbell reports live.
- H.264 640x360 at 30 fps out; a viewer's voice back at 50 frames/s.
- SIGTERM ends a session in about 0.25 s.

ICE gathering is cut to 4 s and connection checks to 6 s (the SDK's defaults
are 10 and 12), so a failed attempt costs half as long before the rejoin.
