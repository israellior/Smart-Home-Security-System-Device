# Device protocol

What `porchlightd` needs from the app server, and what it now speaks to a real
one. The LAN development stub, `server.js`, was never that server — it had no
event message and no upload endpoint — and it was deleted on 2026-09-25. The
real app server implements everything below.

Two channels, because they have different failure modes:

| | carries | transport |
|---|---|---|
| `BridgeServerLink` | alerts and the call's state out, viewer requests in | MQTT through AWS IoT Core — `pi/server-bridge.py` holds it |
| `ScriptUploader` | the MP4 | a separate HTTPS request per clip |

An alert must arrive in under a second and is small. A clip is megabytes and can
wait. Putting them on one channel would let an upload delay a doorbell.

## One connection, and the daemon's bridge holds it

**The device holds exactly one connection to the server: the bridge's MQTT
connection to AWS IoT Core.** The certificate it was made with says which
doorbell it is, and IoT Core's policy lets it use that doorbell's own topics and
nothing else, so there are no roles and no sign-in message. The call has no
connection to us at all: `porchlight-call` gets AWS credentials from the same
IoT certificate and talks to Amazon KVS; `webrtc-video.py`, on a doorbell still
on LiveKit, POSTs for its tokens with the device credential.

Before release-24 (2026-12-02) the link was the app server's signaling
WebSocket, signed in as `role: "device"` with the credential. Release-24 moved
it to MQTT and kept the WebSocket as a fallback; release-25 removed it. The
server now refuses a doorbell's hello there with close code 1008 — the way in
has moved, the credential is fine — so a card from before release-24 has no
link at all, and is brought up to date by hand (`rauc install`) or re-flashed.

## The credential

Written onto the card when the device is built. There is no enrolment call and
no way to read it back, so a lost credential means the device is re-minted and
re-flashed. The device only ever reads it — as `Authorization: Bearer` on HTTP,
including the request for its IoT Core certificate.

The device is never told who owns it and does not need to know. It reports; the
server decides who hears about it.

`pi/provision.sh` is what writes it, and it checks two things nothing else
does: that the credential names **this** device (`pl_<deviceId>_...`, so
porch-2's credential cannot be installed on porch-1 and discovered as a
rejected credential an hour later), and that the file ends up owned by the user
the unit runs as. A credential at 0600 owned by whoever typed it is unreadable
to the daemon, and that fails as an authentication error rather than as a
permission one.

The daemon checks it can read the file before it starts the bridge at all, for
the same reason: a bridge that exits on a missing credential exits instantly,
every time, and a restart loop over that is a busy CPU and a log that says
nothing.

## MQTT through AWS IoT Core

The type is in the topic as well as in the body, and the topic is what counts:

```
porchlight/<deviceId>/up/<type>     doorbell → server: event, hello, link, update-status, wifi-*, faces-status, call-status
porchlight/<deviceId>/down/<type>   server → doorbell: event-ack, viewer-requested, call-end, update, wifi-*, faces-sync, removed
```

- **Port 443, with the ALPN name `x-amzn-mqtt-ca`**, not 8883: to a firewall it
  is the HTTPS the doorbell already makes. IoT Core's certificate is checked
  against the system's own trust store, so there is no CA file to ship.
- **A persistent session.** Never a clean start, and the session outlives the
  connection by an hour, so the subscription to `down/#` survives a reconnect,
  and so does a command sent meanwhile — unless it expired first. The server
  gives each command its own expiry: `viewer-requested` and `call-end` 30 s,
  `wifi-*` 60 s, `update` and `faces-sync` ten minutes, `event-ack` and
  `removed` none.
- **Keepalive 30 s**, so IoT Core declares a doorbell that lost power gone
  within 45 s. Presence comes from IoT Core's connect and disconnect events,
  not from anything the doorbell says.
- **Subscribe, then hello.** The hello can make the server send the list of
  people at once, and on a first connection an answer that raced the
  subscription would be lost. The hello has no token, role or deviceId — only
  what the device runs and can do: its version, `updater`, `wifi`, and
  `kvsCall` when `porchlight-call` is installed (the daemon passes the bridge
  `--kvs-call` only then).
- **QoS 1 both ways**, except `link`, at QoS 0: a lost reading is replaced by
  the next. QoS 1 can deliver twice, so the bridge makes a repeat harmless: an
  `event-ack` passes once (see Alerts), an `update` to the version already
  running is ignored, and so is a `wifi-join` with the id just handled.
- **`faces-sync` comes in parts**, one person per message —
  `{revision, part, parts, people: [one]}` — because a whole list can pass
  MQTT's 128 KB. The bridge puts them back together in any order. Parts still
  missing after two minutes are asked for again with a hello, at most three
  times for one revision.

### The certificate

The doorbell makes its own P-256 key with `openssl`, readable by the
`porchlight` user alone, and asks the server to sign it, with its credential:

```
POST /api/devices/<deviceId>/iot-certificate
Authorization: Bearer <device credential>

{ "csr": "-----BEGIN CERTIFICATE REQUEST-----\n..." }
```

| answer | meaning | what the bridge does |
|---|---|---|
| 200 `{certificate, endpoint}` | issued | keeps both, and replaces the old key and certificate only now |
| 401 | the credential is gone: deleted or re-minted | **permanent** — `fatal: credential-rejected` |
| 429 with `Retry-After` | one was issued less than ten minutes ago | waits that long |
| anything else | — | tries again later; a failed request changes nothing on the doorbell |

**The key never leaves the doorbell.** The server keeps one live certificate per
doorbell: a new one retires the last, and deleting the doorbell or re-minting it
retires its certificate and its IoT Core thing.

The files are `private.key`, `certificate.pem` and `endpoint` in
`/etc/porchlight/iot` — on `/data` through the link, so an update keeps them,
in a directory `porchlight-data` makes the `porchlight` user's own, 0700.

**Without a certificate there is no link at all**, so a doorbell that has none
asks at every attempt, with the ordinary backoff, held only to the server's 429.

**A certificate that stops working does not say so.** IoT Core refuses it in the
TLS handshake, and the connection drops before any CONNACK. After three of those
in a row, or one "not authorized", the bridge asks for a new certificate — at
most once in fifteen minutes — and the server's answer decides: a new
certificate, or 401 because the credential itself is gone.

## Connecting for the first time

Three questions, in the order they fail, each isolating a different half. In
any other order a connection that will not open is indistinguishable from a
credential that is refused:

```bash
server-bridge.py --url URL --device-id ID --credential-file F --check
server-bridge.py --url URL --device-id ID --credential-file F --iot-certificate   # if it has none
server-bridge.py --url URL --device-id ID --credential-file F --probe
webrtc-video.py  --url URL --device-id ID --credential-file F --check
```

`--check` is one HTTPS request against `/api/devices/<id>/self`: it proves the
credential, the URL and the route, and touches no MQTT. `--probe` makes the
connection the daemon actually depends on, once, as far as the subscription,
and needs a certificate — `--iot-certificate` asks for one, as the bridge would
at start. **A network can carry the first and drop the second** — a proxy that
opens TLS and breaks MQTT's ALPN on port 443 is otherwise diagnosed as "the
daemon just sits there". The last proves the two LiveKit token endpoints with
no camera involved.

**`--probe` takes over a running daemon's connection** — IoT Core allows one
per doorbell. The bridge is back within seconds.

`pi/provision.sh` runs them at the end of an install and refuses to enable the
unit until the first two pass.

## When the link ends

| what happened | what the bridge does |
|---|---|
| "not authorized" at CONNACK or SUBACK | asks for a new certificate, then reconnects |
| dropped before any CONNACK, three times in a row | the same — that is how a retired certificate looks |
| the certificate request answered 401 | **permanent** — `fatal: credential-rejected` |
| `removed` on `down/removed`: the doorbell was deleted | **permanent** — `fatal: removed` |
| taken over by another connection as this doorbell | reconnects, like any drop — see below |
| anything else | reconnects with backoff and jitter |

**An unanswered connection is its own failure.** IoT Core has ten seconds to
answer with CONNACK and then SUBACK, or the bridge starts again: an open TCP
connection that nothing is reading looks exactly like a working one, and
without this the daemon waits on it forever.

### Backoff

**Reconnecting waits one second, doubling to sixty, times a random 0.5–1.5**, so
a street's power cut does not come back in the same second. **The wait goes
back to one second only once a connection has lasted a minute**
(`STABLE_AFTER`): a connection the server drops sooner counts as a failure.
That is what stops two connections with one identity — a copied card, a second
bridge — from knocking each other off every second. They trade places about
once a minute instead, and the server's presence, which lets a disconnect
settle for five seconds, mostly never sees it.

It is decided by time rather than by the reason code because **paho 2.1.0, the
image's, cannot read IoT Core's "session taken over"**: it parses a
DISCONNECT's reason only from a packet longer than two bytes, and IoT Core's is
one or two, so paho reports a normal disconnection. Being taken over is
therefore not fatal — which also means a `--probe` by hand costs a working
doorbell a second rather than a site visit.

### What stops the device

**`credential-rejected` and `removed` stop the device until a person arrives.**
Both set the LED to the fault pattern — lit with two short gaps, the exact
negative of the ordinary offline blink — because the difference between them and
a flat router is whether waiting helps. That makes the server's answers
load-bearing: the certificate endpoint may answer 401 only when the credential
is truly gone, and anything transient must be a 5xx, or a doorbell needs a site
visit to come back.

**The bridge is restarted with a backoff**, `server.restart_backoff_*`, two
seconds doubling to sixty and reset by the bridge's `online` — MQTT's SUBACK.
The bridge reconnects by itself, so it exiting never means the network went
away — it means the bridge could not run, and that class of fault recurs
instantly.

## Alerts

Device to server, on `up/event`:

```json
{
  "type": "event",
  "deviceId": "porch-1",
  "eventId": "0f4b9c2e-8a21-4f6d-9c3a-2b7e5d1a6f80",
  "kind": "motion",
  "at": "2026-09-20T17:05:31.412Z"
}
```

`kind` is `motion` or `ring`. `at` is when the sensor fired, **not** when the
message was sent — a queued alert keeps its original timestamp, so a delivery
after ten minutes offline still says when the motion happened.

The server replies, and the daemon retries until it gets one:

```json
{ "type": "event-ack", "eventId": "0f4b...", "kind": "motion", "ok": true }
```

`ok: false` means the server understood the message and rejected it (unknown
device, bad credential). The daemon drops that alert rather than retrying — a
retry would fail the same way forever. A missing ack is the retryable case.

**The bridge passes the daemon only the ack for the alert in flight, and only
once.** The daemon sends one alert at a time but does not check which alert an
ack is for, and a late one is ordinary: QoS 1 can deliver twice, and
an ack sent while the doorbell was away waits in the session. Dropping it is
safe — an alert never acknowledged is sent again, and acknowledged again.

### Dedupe, and the ring upgrade

The server keys on **`(eventId, kind)`**, not on `eventId` alone. A repeated
`(eventId, kind)` is ignored, which is what makes the daemon's retries safe.

A button pressed during a motion recording upgrades that event. The daemon sends
a second `event` with the **same `eventId`** and `kind: "ring"`, and the server
raises the stored kind:

- `motion` then `ring` → the event becomes a ring
- `ring` then `motion` → ignored, never a downgrade

One event, one clip, one row — notified as a ring, because someone was at the
door. The two alerts may arrive in either order after an outage, so the rule is
written as a maximum rather than a sequence.

## Viewer requests

Server to device, unchanged in spirit from today's `request-offer`:

```json
{ "type": "viewer-requested", "peer": 7 }
```

It arrives on `down/viewer-requested`, and lives thirty seconds: a doorbell
reconnecting when Watch is pressed still gets it if it is back in time.

The daemon does not answer this at all, and there is nothing it could answer
with: there is no offer here and no SDP anywhere on this link.

It stops any recording — the camera and the sound card go to one process at a
time, and the recorder has both — and once the recorder has flushed its EOS it
runs `webrtc-video.py`, which fetches its own LiveKit tokens and joins the
room. `peer` is never passed on; the script joins a room, not a peer. It is
kept only so the daemon can tell the core which viewer a `CallEnded` belongs
to.

**Nothing comes back on this link when the call ends.** The script is the
half that can see who is in the room, so it decides when the call is over and
exits; the daemon learns that from a pidfd. A second `viewer-requested` while
a call is running is nothing to act on — the Pi publishes one stream and
LiveKit copies it out to as many viewers as there are.

### Through Amazon KVS

A doorbell whose hello said `kvsCall` gets its calls through KVS WebRTC in
Multi-viewer mode, and then `viewer-requested` names where:

```json
{ "type": "viewer-requested", "peer": "kvs",
  "video": { "channel": "porchlight-porch-2", "region": "eu-west-1",
             "credentialsEndpoint": "<account>.credentials.iot.eu-west-1.amazonaws.com",
             "roleAlias": "porchlight-doorbell-video" } }
```

All four or the message is ignored. The daemon runs `porchlight-call` to that
channel as this doorbell's thing, with credentials from its IoT certificate
through the role alias, which reaches `channel/` and `stream/porchlight-<thing>`
alone. Nothing account-specific is in the image. `peer` names the call, not a
person.

The call's only peer is AWS's storage session, which copies the picture to up
to three viewers and mixes their voices back — so **nothing on the doorbell can
see who is watching, and the server decides when the call ends**:

- **`viewer-requested` again every minute** while anyone is watching. The core
  stops the call **150 seconds after the last one** (`Policy::call_keepalive`),
  so two can be lost, and a server that has gone stops the call anyway.
- **`call-end`**, ten seconds after the last viewer has gone: the call stops at
  once. A call still waiting for the recorder is not started.
- **A request while it is stopping** starts it again once it has let go of the
  camera, rather than waiting for the next minute.

The doorbell says how the call stands on `up/call-status`, which the server
needs because a viewer joined to a doorbell that is not live yet is dropped:

```json
{ "type": "call-status", "state": "live", "session": "31926.1" }
```

`live` once a storage session is up, with a `session` naming that join
(`porchlight-call`'s pid and which of its joins) — a new one means every viewer
must join again; `down` while it rejoins; `ended` when the process has exited.
**Every `viewer-requested` while it is live is answered with `live` again**, so
a server that restarted learns the session from its next keepalive, not from a
change that may never come. Best-effort: a state that cannot be sent now is not
kept, because it would be stale by the time it could be.

`porchlight-call` writes `live <session>` and `down` on a pipe of its own (fd 3,
`--status-fd`), so its stdout stays the journal's; see `call/README.md`.

## Clip upload

Three steps. Any failure restarts from the first — the device never resumes a
sequence from the middle.

### 1 — ask for somewhere to put it

```
POST /api/clips/<eventId>/upload-url
Authorization: Bearer <device credential>

{ "bytes": 3481920 }
```

`bytes` is the clip's size, and it is required. The server signs it into the
URL as `Content-Length`, so the bucket accepts a PUT of exactly that many bytes
and no other — that is the only way a presigned PUT can carry a size limit.
Missing, or over 100MB, is a 400: keep the clip.

```json
{
  "url": "https://<bucket>/<opaque path>?<signature>",
  "method": "PUT",
  "headers": { "Content-Type": "video/mp4" },
  "expiresAt": "2026-09-20T17:20:31.412Z"
}
```

**A fresh URL is requested on every attempt.** The device never stores one and
never reuses one — signed URLs expire, so a retry an hour later needs its own.

### 2 — send the bytes, and only the bytes

```
PUT <url>
Content-Type: video/mp4
```

Exactly the headers step 1 handed back, and nothing else. The signature covers
the headers, so an extra `X-Porchlight-*` here does not add metadata — it makes
the upload fail. That is why the metadata lives in step 3.

No device credential travels here either: the URL carries its own
authorisation, and may point somewhere that has never heard of this device.

### 3 — confirm

```
POST /api/clips/<eventId>/confirm
Authorization: Bearer <device credential>
Content-Type: application/json
```

```json
{
  "deviceId": "porch-1",
  "kind": "ring",
  "at": "2026-09-20T17:05:31.412Z",
  "durationMs": 15000,
  "partial": true,
  "bytes": 2310584
}
```

`partial` is set when a viewer arrived and cut the recording short. The clip is
playable either way — the recorder always finishes with EOS — but it is not the
length that was asked for, and a UI should say so.

**The confirm is what makes a clip real.** A bucket PUT that succeeds and is
never confirmed is a clip the server does not know exists — treat it as absent
and sweep it on a timer, because the device is probably about to send the same
bytes again under a new URL.

Steps 1 and 3 are both idempotent per `eventId`. Re-confirming is exactly how a
device that died between the PUT and the confirm recovers.

Because the body carries everything about the event, an upload still does not
depend on its alert having arrived first.

## What the device keeps, and until when

That confirm body is exactly the `<eventId>.json` sidecar written beside the
MP4 in the spool. The sidecar is the source of truth; the request is a copy of
it. It is also what lets a restart re-queue a clip it has never seen before.

**The MP4 and its sidecar are deleted on a `2xx` from step 3 — never from step
2.** Anything else, at any step, keeps both, and the next attempt starts again
at step 1. `UploadFinished{ok}` inside the daemon means *the confirm
succeeded*, not that the bytes were sent.

The cost of that rule is re-uploading a file whose PUT already worked. The
alternative is deleting a clip the server never recorded, which is
unrecoverable, so the trade is not close.

## Uploads wait for a live call to end

The device does not **begin** an upload while someone is watching. A home
connection has one upstream link, and the live stream is what a person is
waiting on — spending it on a clip from ten minutes ago would degrade the call
they opened to look at.

An upload already in flight when a call starts is left to finish; there is no
way to unsend it, and one clip's remainder is a bounded cost.

## When the server is unreachable

Alerts are held in memory, in a bounded queue:

- **Bounded** — at the limit the **oldest** is dropped. A doorbell that has been
  offline for an hour should deliver the last few events, not the first few.
- **Aged out** — an alert older than the configured limit is dropped unsent. An
  alert about motion from yesterday is noise, and the clip still uploads.
- **Backoff** — exponential from an initial delay to a cap, reset by a success.

Clips are not queued in memory. They are already on disk in the spool, and the
spool is scanned at startup, so an upload retry survives a restart while a
pending alert does not. That asymmetry is deliberate: an undelivered alert has a
short useful life, and an undelivered clip does not.

The chime never waits for any of this. It is a local effect and plays on a
button press whether or not the server has ever been reachable.
