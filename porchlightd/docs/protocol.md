# Device protocol

What `porchlightd` needs from the app server, and what it now speaks to a real
one. The LAN development stub, `server.js`, was never that server — it had no
event message and no upload endpoint — and it was deleted on 2026-09-25. The
real app server implements everything below.

Two channels, because they have different failure modes:

| | carries | transport |
|---|---|---|
| `BridgeServerLink` | alerts out, viewer requests in | MQTT through AWS IoT Core, or the signaling WebSocket — `pi/server-bridge.py` holds either |
| `ScriptUploader` | the MP4 | a separate HTTPS request per clip |

An alert must arrive in under a second and is small. A clip is megabytes and can
wait. Putting them on one channel would let an upload delay a doorbell.

## The role split, and what became of it

| role | who | what it does |
|---|---|---|
| `device` | `porchlightd` | sends alerts, receives viewer requests |
| ~~`pi`~~ | ~~`webrtc-video.py`~~ | **nothing — the media script has no socket now** |
| `browser` | a viewer | watches |

**The device holds exactly one socket, and the daemon holds it.** When the call
moved to LiveKit, `webrtc-video.py` stopped exchanging SDP with anybody: it
POSTs for a token with the device credential and negotiates with LiveKit
directly. So the `pi` role has no client on this device any more, and the trap
the rest of this section described — a reconnecting daemon claiming `'pi'` and
silently closing the media script's socket — can no longer happen because there
is no second socket to close.

It is still worth the server keeping the roles apart. **Only `device` may send
events**, and from any other role they are *silently ignored*; silence is also
how the server signals a transient failure, so a misconfigured role means
retrying forever and never succeeding. That is the same failure it always was.

`pi/server-bridge.py` sends `'device'`, which is the only `hello` this device
sends at all. On MQTT there are no roles: the certificate a connection was made
with says which doorbell it is, and IoT Core's policy lets it use that
doorbell's own topics and nothing else.

## The credential

Written onto the card when the device is built. There is no enrolment call and
no way to read it back, so a lost credential means the device is re-minted and
re-flashed. The device only ever reads it — as `Authorization: Bearer` on HTTP,
including the request for its IoT Core certificate, and as `token` in the
WebSocket's `hello`.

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

## Two ways to the server

The bridge has two, while doorbells move from the WebSocket to MQTT:

| | when | who it is |
|---|---|---|
| MQTT 5 to AWS IoT Core | the doorbell has a certificate in `/etc/porchlight/iot` | the certificate |
| the signaling WebSocket | it has none yet, or MQTT has not connected for ten minutes | the credential, in `hello` |

The messages are the same JSON either way. On MQTT the type is in the topic as
well as in the body, and the topic is what counts:

```
porchlight/<deviceId>/up/<type>     doorbell → server: event, hello, link, update-status, wifi-*, faces-status
porchlight/<deviceId>/down/<type>   server → doorbell: event-ack, viewer-requested, update, wifi-*, faces-sync, removed
```

### MQTT

- **Port 443, with the ALPN name `x-amzn-mqtt-ca`**, not 8883: to a firewall it
  is the HTTPS the doorbell already makes. IoT Core's certificate is checked
  against the system's own trust store, so there is no CA file to ship.
- **A persistent session.** Never a clean start, and the session outlives the
  connection by an hour, so the subscription to `down/#` survives a reconnect,
  and so does a command sent meanwhile — unless it expired first. The server
  gives each command its own expiry: `viewer-requested` 30 s, `wifi-*` 60 s,
  `update` and `faces-sync` ten minutes, `event-ack` and `removed` none.
- **Keepalive 30 s**, so IoT Core declares a doorbell that lost power gone
  within 45 s. Presence comes from IoT Core's connect and disconnect events,
  not from anything the doorbell says.
- **Subscribe, then hello.** The hello can make the server send the list of
  people at once, and on a first connection an answer that raced the
  subscription would be lost. The MQTT hello has no token, role or deviceId —
  only what the device runs and can do, as on the WebSocket.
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

**A certificate that stops working does not say so.** IoT Core refuses it in the
TLS handshake, and the connection drops before any CONNACK. After three of those
in a row, or one "not authorized", the bridge asks for a new certificate — at
most once in fifteen minutes — and the server's answer decides: a new
certificate, or 401 because the credential itself is gone.

### Which one, and when

- **No certificate:** the bridge asks for one at start, then connects over MQTT.
  If the server cannot be asked, the WebSocket meanwhile.
- **MQTT that has not connected for ten minutes gives way to the WebSocket**,
  and is tried again after thirty. A doorbell that cannot be reached cannot be
  sent the update that would fix it, and RAUC would not roll back for this,
  because the daemon is still steady.
- **A working WebSocket is left for MQTT** once a certificate is ready and MQTT
  is due, looked at every five minutes.
- The fallback goes when the server's WebSocket does.

## Connecting for the first time

Three questions, in the order they fail, each isolating a different half. In
any other order a socket that will not open is indistinguishable from a
credential that is refused:

```bash
server-bridge.py --url URL --device-id ID --credential-file F --check
server-bridge.py --url URL --device-id ID --credential-file F --probe
webrtc-video.py  --url URL --device-id ID --credential-file F --check
```

`--check` is one HTTPS request against `/api/devices/<id>/self`: it proves the
credential, the URL and the route, and touches no socket. `--probe` makes the
connection the daemon actually depends on, once: MQTT to IoT Core as far as the
subscription when the doorbell has a certificate, otherwise the signaling
socket as far as `hello-ok`. **A network can carry the first and drop the
second** — a proxy that allows HTTPS and not a WebSocket upgrade, or one that
opens TLS and breaks MQTT's ALPN, is otherwise diagnosed as "the daemon just
sits there". The third proves the two LiveKit token endpoints with no camera
involved. `--iot-certificate` asks for a certificate now, as the bridge would
at start.

**`--probe` takes over a running daemon's connection** — IoT Core and the server
each allow one per doorbell. On MQTT the bridge is back within seconds; on the
WebSocket, close 4001 stops it until it is restarted.

`pi/provision.sh` runs all three at the end of an install and refuses to enable
the unit until the first two pass.

## When the link ends

### The WebSocket's close codes

| code | meaning | what the device does |
|---|---|---|
| 4001 | replaced by another connection of your role | stop; looping would fight a duplicate |
| 4002 | credential rejected | **permanent** — stop, log loudly, re-mint |
| 4003 | no hello within 10 s | our bug; reconnect |
| 1013 | transient server failure | reconnect with backoff |
| other | — | reconnect with backoff and jitter |

The server pings at the protocol level every 30 s and drops anything that
missed the previous one. The library answers those automatically **from inside
its read loop**, so nothing else may block that loop — if it does, the symptom
is a flaky network rather than a stuck reader.

The bridge pings the other way every 20 s with a 10 s timeout, so it notices a
dead link before the server does.

### MQTT

| what happened | what the bridge does |
|---|---|
| "not authorized" at CONNACK or SUBACK | asks for a new certificate, then reconnects |
| dropped before any CONNACK, three times in a row | the same — that is how a retired certificate looks |
| the certificate request answered 401 | **permanent** — `fatal: credential-rejected` |
| `removed` on `down/removed`: the doorbell was deleted | **permanent** — `fatal: removed` |
| taken over by another connection as this doorbell | reconnects, like any drop — see below |
| anything else | reconnects with backoff and jitter |

MQTT's CONNACK and SUBACK are held to the same ten seconds as the WebSocket's
hello, for the same reason.

### Backoff, on either link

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
therefore not fatal on MQTT, unlike close 4001 — which also means a `--probe`
by hand costs a working doorbell a second rather than a site visit.

### What stops the device

**4001, 4002, `credential-rejected` and `removed` stop the device until a person
arrives.** All set the LED to the fault pattern — lit with two short gaps, the exact negative of the ordinary
offline blink — because the difference between them and a flat router is whether
waiting helps. That makes the codes load-bearing on the server side too:
anything transient must be 1013, never 4002, or a doorbell needs a site visit
to come back. See [app-server-changes.md](../../docs/app-server-changes.md).

**A hello that is never answered is its own failure.** The server closes a
socket that has not said hello within ten seconds; the bridge closes one whose
hello has not been answered within ten. An open TCP connection that nothing is
reading looks exactly like a working one, and without the second rule the
daemon waits on it forever.

**The bridge is restarted with a backoff**, `server.restart_backoff_*`, two
seconds doubling to sixty and reset by the bridge's `online` — `hello-ok`, or
MQTT's SUBACK.
The bridge reconnects by itself, so it exiting never means the network went
away — it means the bridge could not run, and that class of fault recurs
instantly.

## Alerts

Device to server, on the WebSocket or on `up/event`:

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
ack is for, and over MQTT a late one is ordinary: QoS 1 can deliver twice, and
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

On MQTT it is `down/viewer-requested`, and lives thirty seconds: a doorbell
reconnecting when Watch is pressed still gets it if it is back in time.

The daemon does not answer this at all, and there is nothing it could answer
with: there is no offer here and no SDP anywhere on this socket.

It stops any recording — the camera and the sound card go to one process at a
time, and the recorder has both — and once the recorder has flushed its EOS it
runs `webrtc-video.py`, which fetches its own LiveKit tokens and joins the
room. `peer` is never passed on; the script joins a room, not a peer. It is
kept only so the daemon can tell the core which viewer a `CallEnded` belongs
to.

**Nothing comes back on this socket when the call ends.** The script is the
half that can see who is in the room, so it decides when the call is over and
exits; the daemon learns that from a pidfd. A second `viewer-requested` while
a call is running is nothing to act on — the Pi publishes one stream and
LiveKit copies it out to as many viewers as there are.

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
