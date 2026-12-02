#!/usr/bin/env python3
"""The daemon's link to the app server, as a child process.

porchlightd is C++ and has no WebSocket and no MQTT, so the link lives here,
in Python, instead of becoming a TLS dependency in the daemon.

It is deliberately stupid. Every rule about when to alert, what to retry and
what to drop is in the daemon's core, which is tested. This connects, says
hello, and relays JSON lines both ways.

    daemon --> stdin    {"type":"event","eventId":...,"kind":...,"at":...}
    stdout --> daemon   {"type":"online"}
                        {"type":"offline","reason":...}
                        {"type":"fatal","reason":...}
                        {"type":"event-ack","eventId":...,"kind":...,"ok":...}
                        {"type":"viewer-requested","peer":7}

    bridge --> server   {"type":"link","rssi":-61,"ssid":"HomeNet"}
    server --> bridge   {"type":"update","version":...,"url":...,"bytes":...,"sha256":...}
    bridge --> server   {"type":"update-status","version":...,"state":...,"progress":...}
    server --> bridge   {"type":"wifi-scan"}  {"type":"wifi-join","id":...,"ssid":...,"psk":...}
    bridge --> server   {"type":"wifi-networks",...}  {"type":"wifi-status","id":...,"state":...}
    server --> bridge   {"type":"faces-sync","revision":8,"people":[{"id":...,"photos":[...]}]}
    bridge --> server   {"type":"faces-status","revision":8,"photos":[{"id":...,"ok":...}]}
    server --> bridge   {"type":"removed","reason":...}

Those are the bridge's own and never pass through the daemon. The first is the
Wi-Fi signal and network, for the app to show (see read_rssi). Updates and
networks are things only root can do, so the bridge, which runs as
`porchlight`, hands each to a root helper through a directory on /data and
relays what it reports. See start_update and start_wifi. The people this
doorbell knows need no root: porchlight-faces.py runs as this same user, and
start_faces runs it directly.

TWO WAYS TO THE SERVER, while doorbells move from one to the other:

  MQTT through AWS IoT Core, when this doorbell has a certificate in
  /etc/porchlight/iot. It sends on porchlight/<id>/up/<type> and listens on
  porchlight/<id>/down/<type>, with the same JSON as above; the certificate
  is who it is, so there is no token in its hello. It asks the server for
  that certificate itself, with its credential, for a key it makes here -
  the key never leaves the doorbell. See request_certificate.

  The signaling WebSocket, as before, when it has none - and, for now, as a
  fallback when MQTT has not connected for ten minutes, so a doorbell that
  cannot reach IoT Core can still be reached to be fixed. That fallback goes
  with the server's WebSocket.

There is no enrolment. The credential is written onto the SD card when the
device is built; this only ever reads it. The certificate is derived from it.

By hand, against a live server and with no daemon involved. --check and
--probe are the two halves of a first connection and they fail differently:
--check is one HTTPS request and proves the credential, the URL and the
route; --probe makes the connection the daemon depends on - MQTT if this
doorbell has a certificate, the WebSocket if not - and proves the handshake.
A device that passes the first and fails the second has a network in the way
that allows HTTPS and not the other - otherwise diagnosed as "the daemon just
sits there". --iot-certificate asks for a certificate now, as the bridge
would at start.

    ./server-bridge.py --url http://host:4000 --device-id porch-1 \\
        --credential-file /etc/porchlight/credential --check
    ./server-bridge.py --url http://host:4000 --device-id porch-1 \\
        --credential-file /etc/porchlight/credential --iot-certificate
    ./server-bridge.py --url http://host:4000 --device-id porch-1 \\
        --credential-file /etc/porchlight/credential --probe
    ./server-bridge.py --url http://host:4000 --device-id porch-1 \\
        --credential-file /etc/porchlight/credential
    {"type":"event","eventId":"test-1","kind":"ring","at":"2026-09-21T10:00:00.000Z"}
"""

import argparse
import configparser
import importlib.util
import json
import os
import random
import re
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

try:
    import websocket  # python3-websocket
except ImportError:  # --check is pure stdlib and must work without it
    websocket = None

try:
    import paho.mqtt.client as mqtt  # python3-paho-mqtt
    from paho.mqtt.packettypes import PacketTypes
    from paho.mqtt.properties import Properties
except ImportError:  # an image from before IoT Core: the WebSocket only
    mqtt = None

# Three roles share this socket and replacement is scoped per role, so the
# daemon claiming "pi" would close the media script's socket on every
# reconnect - which looks like video randomly failing, not like an auth bug.
HELLO_ROLE = "device"

# Reconnect delays. A doorbell that has been offline for an hour should come
# back promptly, but a street of them must not return in the same second.
RECONNECT_INITIAL = 1.0
RECONNECT_MAX = 60.0

# A connection counts as working - and the delay goes back to the start -
# only once it has lasted this long. One the server drops sooner is a failure
# like any other, and the delay keeps doubling: two connections with the same
# identity (a copied card, a second bridge) then trade places about once a
# minute rather than every second, and neither floods the server with
# presence. Decided by time, not by the server's reason: paho 2.1.0, the
# image's, cannot read IoT Core's "session taken over" (MqttLink.on_disconnect).
STABLE_AFTER = 60.0

# How long the server has to answer our hello before we assume the socket is
# no longer a socket. The server drops anything that has not said hello within
# ten seconds; this is the mirror of that rule, and it exists because a TCP
# connection that is open but dead looks exactly like one that is working. A
# transparent proxy that accepts the upgrade and forwards nothing is the usual
# cause, and without this the daemon waits for it forever. MQTT's CONNACK and
# SUBACK are held to the same ten seconds, for the same reason.
HELLO_TIMEOUT = 10.0

CLOSE_REPLACED = 4001
CLOSE_BAD_CREDENTIAL = 4002
CLOSE_NO_HELLO = 4003

# The Wi-Fi signal, for the app. Read every half minute and sent only when it
# has moved by a few dB - a signal wanders by one or two from second to second,
# and every frame fans out to every phone watching this doorbell. The server
# ignores anything faster than every five seconds.
LINK_SAMPLE_INTERVAL = 30.0
LINK_REPORT_STEP = 3
WIRELESS_STATS = "/proc/net/wireless"

# "Not yet reported on this connection", which is not the same as None: None
# is a report, and means "not on Wi-Fi".
_UNSENT = object()


# Software updates. The request and status files are the whole interface to
# the root updater - see porchlight-update.py for the other side.
UPDATE_DIR = "/data/update"
UPDATE_REQUEST = os.path.join(UPDATE_DIR, "request.json")
UPDATE_STATUS = os.path.join(UPDATE_DIR, "status.json")
UPDATER = "/usr/local/lib/porchlight/porchlight-update.py"
RAUC_STATUS = "/data/rauc/central.raucs"
RAUC_SECTIONS = {"A": "slot.rootfs.0", "B": "slot.rootfs.1"}

# Changing wi-fi from the app - porchlight-wifi.py is the other side.
WIFI_DIR = "/data/wifi"
WIFI_REQUEST = os.path.join(WIFI_DIR, "request.json")
WIFI_STATUS = os.path.join(WIFI_DIR, "status.json")
WIFI_NETWORKS = os.path.join(WIFI_DIR, "networks.json")
WIFI_HELPER = "/usr/local/lib/porchlight/porchlight-wifi.py"
SETUP_SSID = os.path.join(WIFI_DIR, "setup-ssid")

# A scan takes a few seconds; a change can take minutes - three join attempts
# fifteen seconds apart, the staged check, and a fall back if it fails - and
# its result has to wait for this socket to come back on whichever network won.
WIFI_SCAN_LIMIT = 60
WIFI_JOIN_LIMIT = 8 * 60

# How often the updater's status file is read while an update runs, and how
# long before the bridge stops watching one that never finishes. The server
# gives up on its own after 45 minutes of silence.
UPDATE_POLL = 2.0
UPDATE_WATCH_LIMIT = 60 * 60

# The people this doorbell knows - porchlight-faces.py is the other side, and
# runs as this same user: nothing in it needs root, unlike an update or a
# change of network. The list arrives here and goes to it as a file; its
# answer comes back on its stdout.
FACES_DIR = "/data/faces"
FACES_STORE = os.path.join(FACES_DIR, "faces.json")
FACES_REQUEST = os.path.join(FACES_DIR, "sync.json")
FACES_HELPER = "/usr/local/lib/porchlight/porchlight-faces.py"
FACES_MODELS = ("/usr/local/share/porchlight/face_detection_full_range.tflite",
                "/usr/local/share/porchlight/face_code.tflite")
FACES_MODEL_ID = "/usr/local/share/porchlight/face_code.id"
# Downloading and coding up to 200 photos at a few hundred milliseconds each,
# on a doorbell that may be recording at the same time.
FACES_LIMIT = 15 * 60

# Over MQTT a list of people comes one person per message (a whole list can
# pass MQTT's 128 KB). Parts still missing after this long are given up, and
# the list asked for again with a hello - at most this many times for one
# revision, so a part that can never arrive is not asked for forever.
FACES_PARTS_TIMEOUT = 120.0
FACES_PARTS_RETRIES = 3
# Ten people is the server's limit; this only stops a malformed `parts` from
# making the bridge wait for thousands.
FACES_PARTS_MAX = 50

# This doorbell's identity at AWS IoT Core: its own key, the certificate the
# server issued for it, and where to connect. On /data, via the link
# /etc/porchlight, so an update keeps it; porchlight-data makes the directory
# the porchlight user's own, because the key is as secret as the credential.
IOT_DIR = "/etc/porchlight/iot"
IOT_CERT = "certificate.pem"
IOT_KEY = "private.key"
IOT_ENDPOINT = "endpoint"

# MQTT over port 443, told apart from HTTPS by this ALPN name, rather than
# over 8883: to a firewall it is the HTTPS this doorbell already makes, so a
# network that blocks unusual ports cannot block it.
IOT_PORT = 443
IOT_ALPN = "x-amzn-mqtt-ca"

# IoT Core declares a client gone after 1.5 times this with nothing heard -
# so a doorbell that loses power shows offline within 45 seconds.
IOT_KEEPALIVE = 30

# The session outlives the connection by this long, and with it the
# subscription and any command sent meanwhile: a viewer's cue that arrives
# while the doorbell is reconnecting is delivered when it is back (unless
# it expired first - the server gives each command its own expiry).
IOT_SESSION_EXPIRY = 3600

# QoS 1 for everything but the signal reading: a lost reading is replaced by
# the next one.
UP_QOS = {"link": 0}

OPENSSL = "openssl"

# A certificate that stops working does not say so: IoT Core refuses it in
# the TLS handshake, and the connection just drops before any CONNACK. After
# this many of those in a row - or one plain "not authorized" - the bridge
# asks the server for a new one, at most once in RENEW_EVERY. The server's
# answer decides: a new certificate, or 401 because the credential itself is
# gone, which is as permanent as close code 4002 ever was.
RENEW_AFTER_DROPS = 3
RENEW_EVERY = 15 * 60

# MQTT that has not connected for this long gives way to the WebSocket, and
# is tried again after the second. A doorbell that cannot be reached cannot
# be sent the update that would fix it - and RAUC would not roll back for
# this, because the daemon is still steady. Goes with the server's WebSocket.
FALLBACK_AFTER = 10 * 60
MQTT_RETRY_AFTER = 30 * 60

# How often the bridge looks up from a working WebSocket to see whether it
# could be on MQTT instead - a certificate that has come, a fallback that has
# run its course. Cheap: asking for a certificate has its own limit.
SWITCH_CHECK = 5 * 60
HOUSEKEEPING_TICK = 15.0

# MQTT reason codes this cares about.
RC_NOT_AUTHORIZED = 0x87
RC_BAD_CREDENTIALS = 0x86
RC_BANNED = 0x8A
RC_SESSION_TAKEN_OVER = 0x8E


def booted_slot():
    """A or B, from the kernel command line U-Boot wrote, or None off our image."""
    try:
        with open("/proc/cmdline") as handle:
            found = re.search(r"\brauc\.slot=([AB])\b", handle.read())
    except OSError:
        return None
    return found.group(1) if found else None


def installed_version():
    """The version of the release this system came from, as RAUC recorded it
    when it installed the bundle - the `version=` in the bundle's manifest.

    None for the system flashed at the factory, which RAUC never installed and
    so has no record of, and for any device not on our image. The server
    treats None as "behind", so a factory doorbell is brought to the latest
    release like any other."""
    slot = booted_slot()
    if slot is None:
        return None
    status = configparser.ConfigParser(interpolation=None)
    try:
        status.read(RAUC_STATUS)
    except (OSError, configparser.Error):
        return None
    return status.get(RAUC_SECTIONS[slot], "bundle.version", fallback=None) or None


def can_update():
    """Whether this device can take an update: our image (RAUC slots), the
    updater installed, and the request directory writable by us. A Raspberry
    Pi OS unit set up by provision.sh has none of these, and says so."""
    return (booted_slot() is not None and os.path.exists(UPDATER)
            and os.access(UPDATE_DIR, os.W_OK))


def can_change_wifi():
    """Whether this device has the wi-fi helper, and we can ask it things."""
    return os.path.exists(WIFI_HELPER) and os.access(WIFI_DIR, os.W_OK)


def setup_ssid():
    """The name of the network this doorbell raises when it has none, so the
    app can say which one to join - the one time it is needed, the doorbell
    is offline and cannot be asked. Copied out of the identity at boot."""
    try:
        with open(SETUP_SSID) as handle:
            return handle.read().strip() or None
    except OSError:
        return None


def current_ssid():
    """The network the doorbell is on, from NetworkManager's own list - which
    an unprivileged user may read. None off wi-fi, or with no nmcli."""
    try:
        done = subprocess.run(["nmcli", "-t", "-f", "ACTIVE,SSID", "device", "wifi"],
                              capture_output=True, text=True, timeout=10)
    except (OSError, subprocess.TimeoutExpired):
        return None
    for row in done.stdout.splitlines():
        active, _, ssid = row.partition(":")
        if active == "yes" and ssid:
            return ssid.replace("\\:", ":")
    return None


def faces_hello():
    """{"model", "revision"} when this doorbell can recognise faces, else None.

    Can means: the helper and both models installed, Pillow to read the
    photos, and the store's directory ours to write. A doorbell missing any of
    them says nothing, and is never sent the list it could not use.

    `revision` is the list last applied - but only if the store was made by
    the model installed now. After an update that changed the model its codes
    compare with nothing, so it reports None and is sent every photo again."""
    try:
        with open(FACES_MODEL_ID) as handle:
            model = handle.read().strip()
    except OSError:
        return None
    if not (model and os.path.exists(FACES_HELPER) and all(map(os.path.exists, FACES_MODELS))
            and importlib.util.find_spec("PIL") is not None and os.access(FACES_DIR, os.W_OK)):
        return None
    revision = None
    try:
        with open(FACES_STORE) as handle:
            store = json.load(handle)
        if store.get("model") == model and isinstance(store.get("revision"), int):
            revision = store["revision"]
    except (OSError, ValueError, AttributeError):
        pass
    return {"model": model, "revision": revision}


def capabilities():
    """What this device is running and what it can do - every hello carries
    it, so the server learns how an update went from the hello after the
    restart, including a rollback, which nothing on the device ever reports in
    so many words."""
    frame = {
        "version": installed_version(),
        "updater": can_update(),
        "wifi": can_change_wifi(),
        "setupSsid": setup_ssid(),
    }
    faces = faces_hello()
    if faces is not None:
        frame["faces"] = faces
    return frame


def hello_frame(device_id, credential):
    """Said first on every WebSocket connection, by the bridge and by --probe
    alike. On the WebSocket the hello is also the sign-in, so it carries the
    credential."""
    return {"type": "hello", "role": HELLO_ROLE, "deviceId": device_id,
            "token": credential, **capabilities()}


def iot_hello():
    """The hello on MQTT. No role, name or token: the certificate the
    connection was made with already said who this is."""
    return {"type": "hello", **capabilities()}


def close_meaning(code):
    """What a close code means to this device, in the words the docs use."""
    if code == CLOSE_BAD_CREDENTIAL:
        return ("the credential was refused. This is permanent: re-mint the device "
                "on the server and write the new credential onto the card.")
    if code == CLOSE_REPLACED:
        return ("another connection signed in as this device. Something else is "
                "already running - a second porchlightd, or a stale one.")
    if code == CLOSE_NO_HELLO:
        return "the server says we never said hello, which would be a bug in here."
    if code == 1013:
        return "the server is temporarily unable to take us. It is worth retrying."
    return "no reason given; the daemon would retry with backoff."


def read_rssi(path=WIRELESS_STATS):
    """The Wi-Fi signal in dBm, or None when there is no Wi-Fi to report.

    /proc/net/wireless rather than nmcli or iw: it is one read of a file with
    no process to start, it is there on Raspberry Pi OS and on our own image
    (CONFIG_CFG80211_WEXT), and it does not need NetworkManager to be the one
    managing the link. Two header lines, then one line per interface:

        wlan0: 0000   58.  -52.  -256   0  0  0  0  0   0

    The third number is the level. brcmfmac reports it in dBm; some drivers
    report it unsigned, which is the same number plus 256.

    None for a doorbell on a cable, or one whose driver reports nothing - the
    app then shows no signal rather than a made-up one.
    """
    try:
        with open(path) as handle:
            lines = handle.read().splitlines()[2:]
    except OSError:
        return None

    readings = {}
    for line in lines:
        name, _, rest = line.partition(":")
        fields = rest.split()
        if len(fields) < 3:
            continue
        try:
            level = float(fields[2].rstrip("."))
        except ValueError:
            continue
        if level > 0:
            level -= 256
        # Zero is what an interface with no association reports.
        if level == 0 or level < -120:
            continue
        readings[name.strip()] = round(level)

    if not readings:
        return None
    # wlan0 is the one that faces the house. The setup access point, when it
    # is up, is a second interface on the same radio and says nothing about
    # the home network.
    return readings.get("wlan0", next(iter(readings.values())))


# Several threads emit - the link's, stdin's, the watchers' - and two lines
# written at once must not interleave into one the daemon cannot parse.
_emitting = threading.Lock()


def emit(message):
    """One JSON object per line on stdout, flushed: it is an event stream."""
    with _emitting:
        sys.stdout.write(json.dumps(message) + "\n")
        sys.stdout.flush()


def note(text):
    """Human-readable output goes to stderr so it cannot corrupt the stream."""
    sys.stderr.write(f"bridge: {text}\n")
    sys.stderr.flush()


def signal_url(base_url):
    if base_url.startswith("https://"):
        return "wss://" + base_url[len("https://"):].rstrip("/") + "/signal"
    if base_url.startswith("http://"):
        return "ws://" + base_url[len("http://"):].rstrip("/") + "/signal"
    raise SystemExit(f"--url must start with http:// or https://, got {base_url!r}")


def read_credential(path):
    try:
        with open(path) as handle:
            credential = handle.read().strip()
    except OSError as error:
        raise SystemExit(
            f"cannot read credential {path}: {error}\n"
            "It is written onto the card when the device is built. There is no\n"
            "enrolment call - if it is missing, the device must be re-minted.")
    if not credential:
        raise SystemExit(f"{path} is empty; the device must be re-minted.")
    return credential


def check(base_url, device_id, credential):
    """Does this credential work? Answers without touching the socket."""
    request = urllib.request.Request(
        base_url.rstrip("/") + f"/api/devices/{device_id}/self",
        headers={"Authorization": f"Bearer {credential}"},
    )
    try:
        with urllib.request.urlopen(request, timeout=15) as response:
            answer = json.loads(response.read())
    except urllib.error.HTTPError as error:
        raise SystemExit(
            f"credential rejected: HTTP {error.code} "
            f"{error.read().decode(errors='replace')}")
    except urllib.error.URLError as error:
        raise SystemExit(f"cannot reach {base_url}: {error.reason}")

    device = answer.get("device", answer)
    note(f"credential works. deviceId={device.get('deviceId')} "
         f"name={device.get('name')} location={device.get('location')}")


# --- This doorbell's certificate for IoT Core -------------------------------

def iot_path(iot_dir, name):
    return os.path.join(iot_dir, name)


def iot_ready(iot_dir):
    """Whether this doorbell has all three: its key, its certificate, and
    where to connect."""
    return all(os.path.isfile(iot_path(iot_dir, name)) and os.path.getsize(iot_path(iot_dir, name)) > 0
               for name in (IOT_KEY, IOT_CERT, IOT_ENDPOINT))


def read_endpoint(iot_dir):
    with open(iot_path(iot_dir, IOT_ENDPOINT)) as handle:
        return handle.read().strip()


def make_key_and_csr(device_id, key_path):
    """A new P-256 key, readable by this user alone, and a signing request
    for it. The request is what leaves the doorbell; the key never does.

    The request's settings come from a file of our own rather than from the
    system's openssl.cnf, which an image may not have, or may have changed."""
    with tempfile.NamedTemporaryFile("w", suffix=".cnf", delete=False) as handle:
        handle.write(f"[req]\nprompt = no\ndistinguished_name = dn\n[dn]\nCN = {device_id}\n")
        config = handle.name
    old_umask = os.umask(0o077)
    try:
        subprocess.run([OPENSSL, "genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256",
                        "-out", key_path], check=True, capture_output=True, timeout=60)
        done = subprocess.run([OPENSSL, "req", "-new", "-key", key_path, "-config", config],
                              check=True, capture_output=True, text=True, timeout=60)
    finally:
        os.umask(old_umask)
        os.unlink(config)
    return done.stdout


def request_certificate(base_url, device_id, credential, iot_dir):
    """Asks the server for this doorbell's IoT Core certificate, for a key
    made here, and keeps it. Returns (outcome, detail):

        ("issued", endpoint)   kept: connect with it
        ("refused", why)       401 - the credential itself is gone. Permanent.
        ("wait", seconds)      one was issued moments ago
        ("failed", why)        anything that may pass, or our own bug

    The current key and certificate are replaced only once a new pair has
    arrived, so a request that fails leaves the doorbell as it was."""
    try:
        os.makedirs(iot_dir, exist_ok=True)
    except OSError as error:
        return "failed", f"cannot use {iot_dir}: {error}"
    new_key = iot_path(iot_dir, IOT_KEY + ".new")

    def discard():
        try:
            os.unlink(new_key)
        except OSError:
            pass

    try:
        csr = make_key_and_csr(device_id, new_key)
    except (OSError, subprocess.SubprocessError) as error:
        discard()
        return "failed", f"could not make a key: {error}"

    request = urllib.request.Request(
        base_url.rstrip("/") + f"/api/devices/{device_id}/iot-certificate",
        data=json.dumps({"csr": csr}).encode(),
        headers={"Authorization": f"Bearer {credential}", "Content-Type": "application/json"},
        method="POST",
    )
    try:
        with urllib.request.urlopen(request, timeout=30) as response:
            answer = json.loads(response.read())
    except urllib.error.HTTPError as error:
        discard()
        body = error.read().decode(errors="replace")[:200]
        if error.code == 401:
            return "refused", body
        if error.code == 429:
            try:
                return "wait", max(1, int(error.headers.get("Retry-After") or 600))
            except ValueError:
                return "wait", 600
        return "failed", f"HTTP {error.code} {body}"
    except (urllib.error.URLError, OSError, ValueError) as error:
        discard()
        return "failed", f"cannot reach {base_url}: {error}"

    certificate = answer.get("certificate") if isinstance(answer, dict) else None
    endpoint = answer.get("endpoint") if isinstance(answer, dict) else None
    if (not isinstance(certificate, str) or "BEGIN CERTIFICATE" not in certificate
            or not isinstance(endpoint, str) or not re.fullmatch(r"[A-Za-z0-9.-]+", endpoint)):
        discard()
        return "failed", "the answer was not a certificate and an endpoint"

    try:
        for name, text in ((IOT_CERT, certificate), (IOT_ENDPOINT, endpoint + "\n")):
            with open(iot_path(iot_dir, name + ".new"), "w") as handle:
                handle.write(text)
        # The key first: a crash between these leaves a key and certificate
        # that do not match, which fails at the next connection and is
        # renewed like any certificate that stopped working.
        os.replace(new_key, iot_path(iot_dir, IOT_KEY))
        os.replace(iot_path(iot_dir, IOT_CERT + ".new"), iot_path(iot_dir, IOT_CERT))
        os.replace(iot_path(iot_dir, IOT_ENDPOINT + ".new"), iot_path(iot_dir, IOT_ENDPOINT))
    except OSError as error:
        discard()
        return "failed", f"could not keep the certificate: {error}"
    return "issued", endpoint


def iot_tls_context(iot_dir):
    """TLS for IoT Core: this doorbell's certificate and key, the system's own
    trust store for the server - Amazon's roots are in it, so there is no CA
    file to ship and nothing to change if Amazon rotates - and the ALPN name
    that lets MQTT through on port 443."""
    context = ssl.create_default_context()
    context.load_cert_chain(iot_path(iot_dir, IOT_CERT), iot_path(iot_dir, IOT_KEY))
    context.set_alpn_protocols([IOT_ALPN])
    return context


# --- Pure logic, kept apart so it can be tested without a network -----------

class AckFilter:
    """Lets through only the acknowledgement for the alert in flight, once.

    The daemon sends one alert at a time and waits for its ack - but it does
    not check that an ack is for that alert. Over MQTT a late one is ordinary:
    QoS 1 can deliver twice, and an ack the server sent while we were away
    waits in the session and arrives after we reconnect. An ack for an
    earlier alert, landing while the daemon waits for this one, would end its
    wait for the wrong alert. Dropping it is safe: an alert that is never
    acknowledged is sent again, the server knows it already, and acks again.
    """

    def __init__(self):
        self.lock = threading.Lock()
        self.pending = None

    def sent(self, event):
        with self.lock:
            self.pending = (event.get("eventId"), event.get("kind"))

    def admit(self, ack):
        with self.lock:
            if self.pending is None or (ack.get("eventId"), ack.get("kind")) != self.pending:
                return False
            self.pending = None
            return True


class FacesParts:
    """Puts a list of people back together from the one-person parts IoT Core
    delivers it in: {revision, part, parts, people: [one person]}.

    By revision: the list is always whole, so a part of a newer one throws
    away whatever is left of an older one, and a part of an older one than
    the one being put together is ignored. By part: a repeat is ignored. IoT
    Core does not promise order, so nothing here assumes one."""

    def __init__(self, timeout=FACES_PARTS_TIMEOUT, retries=FACES_PARTS_RETRIES, clock=time.monotonic):
        self.timeout = timeout
        self.retries = retries
        self.clock = clock
        self.lock = threading.Lock()
        self.asked = {}  # revision -> times asked for again
        self._reset()

    def _reset(self):
        self.revision = None
        self.total = 0
        self.parts = {}
        self.started = 0.0

    def add(self, message):
        """Returns the whole list, as one faces-sync message, when this part
        completes it - otherwise None."""
        revision, part, total = message.get("revision"), message.get("part"), message.get("parts")
        people = message.get("people")
        if not (isinstance(revision, int) and isinstance(part, int) and isinstance(total, int)
                and 1 <= part <= total <= FACES_PARTS_MAX and isinstance(people, list)):
            return None
        with self.lock:
            if self.revision is not None and revision != self.revision:
                if revision < self.revision:
                    return None
                self._reset()
            if self.revision is None or total != self.total:
                self._reset()
                self.revision, self.total, self.started = revision, total, self.clock()
            self.parts.setdefault(part, people)
            if len(self.parts) < self.total:
                return None
            whole = {"type": "faces-sync", "revision": revision,
                     "people": [person for i in range(1, total + 1) for person in self.parts[i]]}
            self._reset()
            self.asked.pop(revision, None)
            return whole

    def overdue(self):
        """The revision of a list still incomplete after the timeout - given
        up here, to be asked for again - or None. None too once it has been
        asked for `retries` times."""
        with self.lock:
            if self.revision is None or self.clock() - self.started < self.timeout:
                return None
            revision = self.revision
            self._reset()
            times = self.asked.get(revision, 0)
            if times >= self.retries:
                return None
            self.asked[revision] = times + 1
            return revision


class Outcome:
    """How one connection ended, for the loop to decide what comes next."""

    def __init__(self, ready=False, fatal=None, refused=False, before_connack=False,
                 network=False, reason="closed"):
        self.ready = ready                    # it got as far as working
        self.fatal = fatal                    # a reason the device needs a person
        self.refused = refused                # the server said "not authorized"
        self.before_connack = before_connack  # connected, then dropped or silent before any answer
        self.network = network                # never got as far as the server
        self.reason = reason


# --- The two ways to the server ---------------------------------------------

class WebSocketLink:
    """The signaling WebSocket, as it has always been."""

    kind = "websocket"

    def __init__(self, bridge):
        self.bridge = bridge
        self.socket = None
        self.ready = False
        self.reached = False
        self.fatal = None
        self.reason = "closed"
        # Armed when the socket opens, cancelled by hello-ok. See HELLO_TIMEOUT.
        self.hello_timer = None
        # stdin is read on its own thread, and the signal on another, so
        # several threads can reach the socket. websocket-client does not
        # serialise writes, and interleaved frames would corrupt the stream
        # rather than merely reorder it.
        self.sending = threading.Lock()

    def run_once(self):
        self.socket = websocket.WebSocketApp(
            self.bridge.ws_url,
            on_open=self.on_open,
            on_message=self.on_message,
            on_close=self.on_close,
            on_error=lambda _socket, error: note(f"socket error: {error}"),
        )
        # run_forever owns this thread and does nothing else, which is what
        # keeps the automatic pong answering the server's 30s pings. Anything
        # that blocks in here shows up as a flaky network.
        self.socket.run_forever(ping_interval=20, ping_timeout=10)
        self.cancel_hello_timer()
        self.ready = False
        return Outcome(ready=self.reached, fatal=self.fatal, reason=self.reason)

    def on_open(self, socket):
        # The server closes anything that has not said hello within ten
        # seconds, so this is the first thing that happens.
        with self.sending:
            socket.send(json.dumps(hello_frame(self.bridge.device_id, self.bridge.credential)))

        def unanswered():
            if self.ready:
                return
            note(f"no answer to hello in {HELLO_TIMEOUT:.0f}s; starting again")
            # Not a graceful close: a peer that never answered the handshake
            # will not complete a closing one either, and waiting for it is
            # the stall this timer exists to end.
            socket.close()

        self.hello_timer = threading.Timer(HELLO_TIMEOUT, unanswered)
        self.hello_timer.daemon = True
        self.hello_timer.start()

    def cancel_hello_timer(self):
        if self.hello_timer is not None:
            self.hello_timer.cancel()
            self.hello_timer = None

    def on_message(self, _socket, raw):
        try:
            message = json.loads(raw)
        except ValueError:
            note(f"ignoring unparseable frame: {raw[:120]}")
            return
        if not isinstance(message, dict):
            return

        kind = message.get("type")
        if kind == "hello-ok":
            self.cancel_hello_timer()
            self.ready = True
            self.reached = True
            note(f"connected over the WebSocket as role={HELLO_ROLE} deviceId={self.bridge.device_id}")
            self.bridge.on_ready(self)
        elif kind == "hello-error":
            # The server should close after this, and this one does. Closing it
            # ourselves covers the server that does not: a socket left open
            # after a refused hello is one nothing will ever arrive on, and
            # waiting out HELLO_TIMEOUT for it only delays the retry.
            note(f"hello refused: {message.get('error')}")
            self.cancel_hello_timer()
            _socket.close()
        elif kind == "ping":
            self.send({"type": "pong"})
        elif kind == "replaced":
            note("another connection with our role took over")
        else:
            self.bridge.on_message(self, kind, message)

    def on_close(self, _socket, code, reason):
        self.cancel_hello_timer()
        self.ready = False
        self.reason = f"closed {code}"
        if code == CLOSE_BAD_CREDENTIAL:
            note("credential rejected. This is permanent - the device must be "
                 "re-minted and re-flashed. Not reconnecting.")
            self.fatal = "credential-rejected"
        elif code == CLOSE_REPLACED:
            # Reconnecting would fight whatever displaced us, most likely a
            # second copy of the daemon.
            note("replaced by another connection of our role; not reconnecting")
            self.fatal = "replaced"
        elif code == CLOSE_NO_HELLO:
            note("server says we never sent hello - that is a bug here")
        else:
            note(f"disconnected: {code} {reason} - {close_meaning(code)}")

    def send(self, message):
        if not self.ready:
            return False
        try:
            with self.sending:
                self.socket.send(json.dumps(message))
            return True
        except Exception as error:  # the socket can die between check and send
            note(f"send failed: {error}")
            return False

    def close(self):
        if self.socket is not None:
            self.socket.close()


class MqttLink:
    """MQTT 5 to AWS IoT Core, with this doorbell's certificate.

    One connection per run_once, like the WebSocket: the bridge's own loop
    reconnects, with jitter, and decides between the two. paho runs the
    connection on its own thread (loop_start), which is what makes publishing
    from the bridge's other threads safe; its callbacks run there, and must
    never wait on anything, for the reason the WebSocket's run_forever must
    not - and because paho sends a message's PUBACK only when its callback
    returns."""

    kind = "mqtt"

    def __init__(self, bridge):
        self.bridge = bridge
        self.client = None
        self.connack = None        # True, False (refused), or None (none came)
        self.ready = False
        self.reached = False
        self.refused = False
        self.fatal = None
        self.reason = None
        self.server_keepalive = None
        self.answered = threading.Event()  # CONNACK and SUBACK, or a refusal
        self.ended = threading.Event()
        prefix = f"porchlight/{bridge.device_id}"
        self.up = f"{prefix}/up/"
        self.down = f"{prefix}/down/"

    def run_once(self):
        iot_dir = self.bridge.iot_dir
        try:
            endpoint = read_endpoint(iot_dir)
            context = iot_tls_context(iot_dir)
        except (OSError, ssl.SSLError) as error:
            return Outcome(before_connack=True, reason=f"cannot use the certificate: {error}")

        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=self.bridge.device_id,
                             protocol=mqtt.MQTTv5)
        client.tls_set_context(context)
        # paho's own reconnect never gets the chance: run_once stops paho's
        # loop as soon as a connection ends, and the bridge reconnects - with
        # jitter, which paho's has none of.
        client.reconnect_delay_set(min_delay=int(RECONNECT_MAX), max_delay=int(RECONNECT_MAX))
        client.on_connect = self.on_connect
        client.on_subscribe = self.on_subscribe
        client.on_message = self.on_message
        client.on_disconnect = self.on_disconnect

        properties = Properties(PacketTypes.CONNECT)
        properties.SessionExpiryInterval = IOT_SESSION_EXPIRY
        try:
            # Never a clean start, the first connection included: paho's
            # default throws the session away on every first connection - so
            # on every restart of the bridge - and with it whatever IoT Core
            # was holding for us.
            client.connect(endpoint, IOT_PORT, keepalive=IOT_KEEPALIVE, clean_start=False,
                           properties=properties)
        except ssl.SSLError as error:
            return Outcome(before_connack=True, reason=f"TLS refused: {error}")
        except OSError as error:
            return Outcome(network=True, reason=f"cannot reach {endpoint}: {error}")

        self.client = client
        client.loop_start()
        try:
            if not self.answered.wait(HELLO_TIMEOUT) and not self.ended.is_set():
                self.reason = f"no answer to the connection in {HELLO_TIMEOUT:.0f}s"
            elif self.ready:
                self.ended.wait()
        finally:
            self.ready = False
            try:
                client.disconnect()
            except Exception:
                pass
            client.loop_stop()
            self.client = None

        return Outcome(
            ready=self.reached,
            fatal=self.fatal,
            refused=self.refused,
            # Connected, then nothing: a certificate that no longer works is
            # refused in the TLS handshake, which surfaces here, as a
            # connection that drops before any CONNACK.
            before_connack=self.connack is None,
            reason=self.reason or "closed",
        )

    def on_connect(self, client, _userdata, _flags, reason_code, properties):
        if reason_code.is_failure:
            self.connack = False
            self.refused = reason_code.value in (RC_NOT_AUTHORIZED, RC_BAD_CREDENTIALS, RC_BANNED)
            self.reason = f"connection refused: {reason_code}"
            self.answered.set()
            self.ended.set()
            return
        self.connack = True
        self.server_keepalive = getattr(properties, "ServerKeepAlive", None) if properties else None
        # The subscription first, and the hello only once it is in place: the
        # hello can make the server send the list of people at once, and on a
        # first connection, before there is a session, an answer that raced
        # the subscription would be lost.
        client.subscribe(self.down + "#", qos=1)

    def on_subscribe(self, client, _userdata, _mid, reason_codes, _properties):
        code = reason_codes[0] if reason_codes else None
        if code is None or code.is_failure:
            self.refused = code is not None and code.value == RC_NOT_AUTHORIZED
            self.reason = f"subscription refused: {code}"
            self.answered.set()
            client.disconnect()
            return
        self.ready = True
        self.reached = True
        note(f"connected over MQTT as {self.bridge.device_id}")
        client.publish(self.up + "hello", json.dumps(iot_hello()), qos=1)
        self.bridge.on_ready(self)
        self.answered.set()

    def on_message(self, _client, _userdata, msg):
        if not msg.topic.startswith(self.down):
            return
        kind = msg.topic[len(self.down):]
        try:
            message = json.loads(msg.payload)
        except ValueError:
            note(f"ignoring an unparseable {kind}")
            return
        if not isinstance(message, dict):
            return
        # The topic says what it is, as it does on the server's side.
        message["type"] = kind
        self.bridge.on_message(self, kind, message)

    def on_disconnect(self, _client, _userdata, _flags, reason_code, _properties):
        if getattr(reason_code, "value", None) == RC_SESSION_TAKEN_OVER:
            # Another connection with our name - a --probe by hand, most
            # likely, or a second bridge. Not fatal, unlike close 4001: a
            # probe is over in a second, and STABLE_AFTER keeps a real second
            # one from fighting us every second. paho 2.1.0, the image's,
            # never gets here: it reads a DISCONNECT's reason only from a
            # packet longer than two bytes, and IoT Core's is one or two - so
            # it reports "Normal disconnection", which ends up the same.
            note("another connection as this device took over")
            self.reason = self.reason or "taken over by another connection as this device"
        self.reason = self.reason or f"disconnected: {reason_code}"
        self.ready = False
        self.answered.set()
        self.ended.set()

    def send(self, message):
        client = self.client
        if not self.ready or client is None:
            return False
        kind = message.get("type")
        info = client.publish(self.up + kind, json.dumps(message), qos=UP_QOS.get(kind, 1))
        return info.rc == mqtt.MQTT_ERR_SUCCESS

    def close(self):
        client = self.client
        if client is not None:
            try:
                client.disconnect()
            except Exception:
                pass
        self.answered.set()
        self.ended.set()


def probe(base_url, device_id, credential, timeout=HELLO_TIMEOUT * 2):
    """Open the real socket, say hello, and report what came back.

    The last step of provisioning, and the first thing to run when a device
    that used to work has stopped. It answers a question --check cannot: the
    daemon speaks WebSocket, and a network can carry the HTTPS request that
    proves the credential while dropping the upgrade that carries everything
    else. It connects once and never retries - this is a verdict, not a link.

    Exits non-zero on anything but hello-ok, so a provisioning script can stop.
    """
    outcome = {"ok": False, "why": "no answer at all", "hello": {}}
    done = threading.Event()

    def on_open(socket):
        note(f"socket open, saying hello as role={HELLO_ROLE} deviceId={device_id}")
        socket.send(json.dumps(hello_frame(device_id, credential)))

    def on_message(socket, raw):
        try:
            message = json.loads(raw)
        except ValueError:
            return
        kind = message.get("type")
        if kind == "hello-ok":
            outcome["ok"] = True
            outcome["hello"] = message
            socket.close()
        elif kind == "hello-error":
            outcome["why"] = f"the server refused the hello: {message.get('error')}"
            socket.close()

    def on_close(_socket, code, reason):
        if not outcome["ok"] and code is not None:
            outcome["why"] = f"closed {code} {reason or ''} - {close_meaning(code)}"
        done.set()

    socket = websocket.WebSocketApp(
        signal_url(base_url),
        on_open=on_open,
        on_message=on_message,
        on_close=on_close,
        on_error=lambda _socket, error: outcome.update(why=f"socket error: {error}"),
    )
    threading.Thread(target=socket.run_forever, daemon=True).start()

    if not done.wait(timeout):
        # Nothing came back and nothing closed. The connection is open and
        # dead, which is the one case this probe exists to be able to name.
        note(f"nothing in {timeout:.0f}s. The socket is open and silent, which is a "
             "proxy or a middlebox rather than the server.")
        socket.close()
        return 1

    if not outcome["ok"]:
        note(f"the socket did not come up: {outcome['why']}")
        return 1

    answer = outcome["hello"]
    note(f"connected. The server knows this device as {answer.get('deviceId')} "
         f"(record {answer.get('device')}). This is what porchlightd does at boot.")
    return 0


class _ProbeTarget:
    """Stands in for the bridge for one MQTT connection: --probe's."""

    def __init__(self, device_id, iot_dir):
        self.device_id = device_id
        self.iot_dir = iot_dir

    def on_ready(self, link):
        link.close()

    def on_message(self, _link, _kind, _message):
        pass


def probe_mqtt(device_id, iot_dir):
    """--probe for a doorbell with a certificate: one MQTT connection, as far
    as the subscription, then a verdict. It needs nothing but the network and
    the three files - not the credential, not the server."""
    link = MqttLink(_ProbeTarget(device_id, iot_dir))
    outcome = link.run_once()
    if outcome.ready:
        note(f"connected to {read_endpoint(iot_dir)}:{IOT_PORT} as {device_id}, and subscribed. "
             f"Server keepalive {link.server_keepalive or IOT_KEEPALIVE}s; the system's trust "
             "store accepted IoT Core. This is what porchlightd does at boot.")
        return 0
    if outcome.network:
        note(f"could not reach IoT Core: {outcome.reason}")
    elif outcome.refused or outcome.before_connack:
        note(f"IoT Core would not take this certificate: {outcome.reason}. The bridge asks "
             "the server for a new one by itself; --iot-certificate does it now.")
    else:
        note(f"the connection did not come up: {outcome.reason}")
    return 1


# --- The bridge -------------------------------------------------------------

class Bridge:
    def __init__(self, base_url, device_id, credential, iot_dir=IOT_DIR):
        self.base_url = base_url
        self.ws_url = signal_url(base_url)
        self.device_id = device_id
        self.credential = credential
        self.iot_dir = iot_dir
        self.link = None
        self.ready = False
        self.stop = False
        self.delay = RECONNECT_INITIAL
        # What the server was last told the signal is, on this connection.
        self.link_sent = _UNSENT
        # Set when a connection comes up, so it reports at once instead of up
        # to half a minute later.
        self.link_wake = threading.Event()
        self.acks = AckFilter()
        # The update being watched, if any. One at a time: the server never
        # offers a second while one is in flight, and this holds to it too.
        self.update_watch = None
        self.wifi_watch = None
        # A command can arrive twice over MQTT. A second scan is harmless; a
        # second move to another network is not.
        self.last_wifi_join = None
        # The people this doorbell knows. One sync at a time, on its own
        # thread; a list that arrives while one runs waits here, and only the
        # newest waits - it is the whole list, so an older one is out of date.
        self.faces_lock = threading.Lock()
        self.faces_running = False
        self.faces_waiting = None
        self.faces_parts = FacesParts()
        # The answer to the last sync, until it has reached the server: the
        # socket may well be down when a long sync ends, and the hello after
        # it reports the new revision, so nothing would make it be asked again.
        self.faces_unsent = None
        # MQTT's troubles: drops before any answer, since the last connection
        # that worked; when they began; until when the WebSocket stands in.
        self.drops = 0
        self.mqtt_trouble_since = None
        self.fallback_until = 0.0
        self.in_fallback = False
        self.next_ask = 0.0
        # When the current connection came up. See STABLE_AFTER.
        self.ready_at = 0.0

    # --- choosing, and reconnecting ---

    def run(self):
        for target in (self.read_stdin, self.report_link, self.housekeeping):
            threading.Thread(target=target, daemon=True).start()
        while not self.stop:
            link = self.choose_link()
            if self.stop:
                break
            self.link = link
            outcome = link.run_once()
            self.link = None
            if self.ready:
                emit({"type": "offline", "reason": outcome.reason})
            self.ready = False
            if self.stop:
                break
            if outcome.fatal:
                self.give_up(outcome.fatal)
                break
            wait = self.next_wait(link, outcome)
            if self.stop:
                break
            # Jittered, so a power cut on a street does not return as a
            # thundering herd.
            note(f"{link.kind}: {outcome.reason}; reconnecting in {wait:.1f}s")
            time.sleep(wait)

    def mqtt_wanted(self):
        """MQTT if this doorbell can have it now: paho installed, a
        certificate - asked for here if there is none - and no fallback in
        force."""
        if mqtt is None or time.monotonic() < self.fallback_until:
            return False
        if not iot_ready(self.iot_dir):
            self.ask_certificate("this doorbell has none yet")
        return iot_ready(self.iot_dir)

    def choose_link(self):
        if self.mqtt_wanted() or websocket is None:
            return MqttLink(self)
        return WebSocketLink(self)

    def next_wait(self, link, outcome):
        now = time.monotonic()
        if outcome.ready:
            # It came up; whether that resets the delay depends on how long
            # it stayed up. See STABLE_AFTER.
            if now - self.ready_at >= STABLE_AFTER:
                self.delay = RECONNECT_INITIAL
            if link.kind == "mqtt":
                self.drops = 0
                self.mqtt_trouble_since = None
                self.in_fallback = False
        elif link.kind == "mqtt":
            if outcome.refused or outcome.before_connack:
                self.drops += 1
            if (outcome.refused or self.drops >= RENEW_AFTER_DROPS) and \
                    self.ask_certificate(outcome.reason):
                self.drops = 0
                self.delay = RECONNECT_INITIAL
            if self.mqtt_trouble_since is None:
                self.mqtt_trouble_since = now
            if not self.stop and websocket is not None and \
                    (self.in_fallback or now - self.mqtt_trouble_since >= FALLBACK_AFTER):
                self.fallback_until = now + MQTT_RETRY_AFTER
                self.in_fallback = True
                self.mqtt_trouble_since = None
                note(f"MQTT has not connected for {FALLBACK_AFTER // 60} minutes; using the "
                     f"WebSocket, and trying MQTT again in {MQTT_RETRY_AFTER // 60}")
            elif outcome.refused:
                # Refused and not renewed: nothing will change in a second.
                self.delay = RECONNECT_MAX
        wait = min(self.delay, RECONNECT_MAX) * (0.5 + random.random())
        self.delay = min(self.delay * 2, RECONNECT_MAX)
        return wait

    def ask_certificate(self, why):
        """Asks the server for a certificate, at most once in RENEW_EVERY.
        Returns whether a new one arrived."""
        now = time.monotonic()
        if now < self.next_ask or self.stop:
            return False
        self.next_ask = now + RENEW_EVERY
        note(f"asking the server for an IoT Core certificate ({why})")
        result, detail = request_certificate(self.base_url, self.device_id, self.credential, self.iot_dir)
        if result == "issued":
            note(f"certificate issued; connecting to {detail}")
            return True
        if result == "refused":
            # The credential is gone - the doorbell was deleted, or re-minted.
            # The same news close 4002 always was, and as permanent.
            note(f"the server refused the credential ({detail}). This is permanent - the device "
                 "must be re-minted and re-flashed.")
            self.give_up("credential-rejected")
        elif result == "wait":
            self.next_ask = now + detail
            note(f"the server issued one moments ago; asking again in {detail}s")
        else:
            note(f"no certificate this time: {detail}")
        return False

    def give_up(self, reason):
        if self.stop:
            return
        emit({"type": "fatal", "reason": reason})
        self.stop = True
        link = self.link
        if link is not None:
            link.close()

    def housekeeping(self):
        """Every few seconds, the things nothing else wakes for: a list of
        people whose parts stopped coming, and a WebSocket that could be MQTT
        by now."""
        last_switch_check = time.monotonic()
        while not self.stop:
            time.sleep(HOUSEKEEPING_TICK)
            revision = self.faces_parts.overdue()
            if revision is not None:
                note(f"faces-sync {revision} incomplete after {FACES_PARTS_TIMEOUT:.0f}s; asking again")
                if not self.send(iot_hello()):
                    note("not connected; the next connection's hello asks for it")
            link = self.link
            if isinstance(link, WebSocketLink) and time.monotonic() - last_switch_check >= SWITCH_CHECK:
                last_switch_check = time.monotonic()
                if self.mqtt_wanted():
                    note("a certificate is ready and MQTT is due; moving off the WebSocket")
                    link.close()

    # --- what the links report ---

    def on_ready(self, link):
        """A connection that works. On the link's own thread: quick."""
        self.ready = True
        # Not the backoff's reset yet: that waits to see the connection last.
        self.ready_at = time.monotonic()
        emit({"type": "online"})
        # The server forgets the signal with the connection.
        self.link_sent = _UNSENT
        self.link_wake.set()
        self.send_faces_status()

    def on_message(self, link, kind, message):
        """A message from the server, whichever way it came. On the link's
        own thread: everything here hands its work on and returns."""
        if kind == "event-ack":
            if self.acks.admit(message):
                emit(message)
            else:
                note(f"dropped an ack that is not for the alert in flight: {message.get('eventId')}")
        elif kind == "viewer-requested":
            # Safe twice: a second while a call runs changes nothing, and the
            # server gives it thirty seconds to live.
            emit(message)
        elif kind == "update":
            self.start_update(message)
        elif kind == "wifi-scan":
            self.start_wifi({"action": "scan"})
        elif kind == "wifi-join":
            if message.get("id") is not None and message.get("id") == self.last_wifi_join:
                note(f"wi-fi join {message.get('id')} again; already handled")
                return
            self.last_wifi_join = message.get("id")
            self.start_wifi({"action": "join", "id": message.get("id"),
                             "ssid": message.get("ssid"), "psk": message.get("psk")})
        elif kind == "faces-sync":
            if "part" in message:
                whole = self.faces_parts.add(message)
                if whole is not None:
                    self.start_faces(whole)
            else:
                self.start_faces(message)
        elif kind == "removed":
            # The doorbell was deleted. Permanent: the credential is gone too.
            note(f"the server removed this doorbell: {message.get('reason')}. Not reconnecting.")
            self.give_up("removed")
        else:
            note(f"ignoring {kind}")

    def send(self, message):
        link = self.link
        if not self.ready or link is None:
            return False
        return link.send(message)

    # --- the bridge's own work ---

    def report_link(self):
        """Tells the server how good the Wi-Fi is, when that changes.

        On its own thread rather than in the link's, because that thread
        answers the server's pings and must never wait on anything. Reading a
        /proc file does not block in practice, but the rule is simpler kept
        without exceptions.
        """
        while not self.stop:
            if self.ready:
                rssi = read_rssi()
                ssid = current_ssid()
                last = self.link_sent
                last_rssi, last_ssid = (None, None) if last is _UNSENT else last
                moved = (
                    last is _UNSENT
                    or ssid != last_ssid
                    or (rssi is None) != (last_rssi is None)
                    or (rssi is not None and abs(rssi - last_rssi) >= LINK_REPORT_STEP)
                )
                if moved and self.send({"type": "link", "rssi": rssi, "ssid": ssid}):
                    self.link_sent = (rssi, ssid)
            self.link_wake.wait(LINK_SAMPLE_INTERVAL)
            self.link_wake.clear()

    def start_update(self, message):
        """Hands an update request to the root updater, and watches it.

        Written atomically - a temporary name, then a rename - because the
        path unit fires the moment request.json exists, and must never see
        half of one."""
        version = message.get("version")
        if not isinstance(version, str):
            return
        if version == installed_version():
            # A repeat of the update this system already came from - MQTT
            # can deliver one twice, and the second after the restart.
            note(f"update to {version} asked for, but this is {version} already; ignored")
            return
        if not can_update():
            self.send({"type": "update-status", "version": version, "state": "failed",
                       "error": "This doorbell cannot install updates"})
            return
        if self.update_watch is not None and self.update_watch.is_alive():
            note(f"update to {version} asked for while one is running; ignored")
            return

        request = {key: message.get(key) for key in ("version", "url", "bytes", "sha256")}
        tmp = UPDATE_REQUEST + ".tmp"
        try:
            with open(tmp, "w") as handle:
                json.dump(request, handle)
            os.replace(tmp, UPDATE_REQUEST)
        except OSError as error:
            note(f"could not hand over the update: {error}")
            self.send({"type": "update-status", "version": version, "state": "failed",
                       "error": "The doorbell could not start the update"})
            return

        note(f"update to {version} handed to the updater")
        self.update_watch = threading.Thread(target=self.watch_update, args=(version, time.time()),
                                             daemon=True)
        self.update_watch.start()

    def watch_update(self, version, since):
        """Relays the updater's status file until it ends: failed, or about to
        restart. Only statuses for this version written after the request
        count - the file still holds the last update's ending until the new
        one starts."""
        last = None
        deadline = time.time() + UPDATE_WATCH_LIMIT
        while time.time() < deadline and not self.stop:
            time.sleep(UPDATE_POLL)
            try:
                with open(UPDATE_STATUS) as handle:
                    status = json.load(handle)
            except (OSError, ValueError):
                continue
            if status.get("version") != version or status.get("at", 0) < since:
                continue
            state = status.get("state")
            frame = {"type": "update-status", "version": version, "state": state}
            if isinstance(status.get("progress"), (int, float)):
                frame["progress"] = status["progress"]
            if status.get("error"):
                frame["error"] = status["error"]
            key = (state, frame.get("progress"))
            if key != last and self.send(frame):
                last = key
            if state in ("failed", "rebooting") and last == key:
                return

    def start_wifi(self, request):
        """Hands a scan or a change to the root wi-fi helper, and watches it.

        The request can carry a wi-fi password, so it is written for its
        owner's group alone and the helper deletes it as it reads it."""
        action = request["action"]
        if not can_change_wifi():
            if action == "join":
                self.send({"type": "wifi-status", "id": request.get("id"), "state": "failed",
                           "error": "This doorbell needs an update before it can change networks."})
            return
        if self.wifi_watch is not None and self.wifi_watch.is_alive():
            note(f"wi-fi {action} asked for while one is running; ignored")
            return

        since = time.time()
        tmp = WIFI_REQUEST + ".tmp"
        try:
            fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o640)
            with os.fdopen(fd, "w") as handle:
                json.dump(request, handle)
            os.replace(tmp, WIFI_REQUEST)
        except OSError as error:
            note(f"could not hand over the wi-fi {action}: {error}")
            if action == "join":
                self.send({"type": "wifi-status", "id": request.get("id"), "state": "failed",
                           "error": "The doorbell could not start the change."})
            return

        note(f"wi-fi {action} handed to the helper")
        target = self.watch_wifi_scan if action == "scan" else self.watch_wifi_join
        args = (since,) if action == "scan" else (request.get("id"), since)
        self.wifi_watch = threading.Thread(target=target, args=args, daemon=True)
        self.wifi_watch.start()

    def watch_wifi_scan(self, since):
        deadline = time.time() + WIFI_SCAN_LIMIT
        while time.time() < deadline and not self.stop:
            time.sleep(UPDATE_POLL)
            try:
                with open(WIFI_NETWORKS) as handle:
                    found = json.load(handle)
            except (OSError, ValueError):
                continue
            if found.get("at", 0) < since:
                continue
            self.send({"type": "wifi-networks", "networks": found.get("networks", []),
                       "current": found.get("current")})
            return

    def watch_wifi_join(self, request_id, since):
        """Relays joining, then the outcome. The outcome is sent until it lands:
        by then the connection has dropped with the old network and come back
        on whichever one won, and an outcome nobody hears leaves the app
        waiting."""
        last = None
        deadline = time.time() + WIFI_JOIN_LIMIT
        while time.time() < deadline and not self.stop:
            time.sleep(UPDATE_POLL)
            try:
                with open(WIFI_STATUS) as handle:
                    status = json.load(handle)
            except (OSError, ValueError):
                continue
            if status.get("id") != request_id or status.get("at", 0) < since:
                continue
            state = status.get("state")
            frame = {"type": "wifi-status", "id": request_id, "state": state,
                     "ssid": status.get("ssid"), "previous": status.get("previous")}
            if status.get("error"):
                frame["error"] = status["error"]
            if state != last and self.send(frame):
                last = state
            if state in ("connected", "failed") and last == state:
                return

    def start_faces(self, message):
        """Hands the server's list of people to porchlight-faces.py.

        Not done here: coding a photo needs numpy and two models, and the
        link's thread answers the server's pings and must never wait on
        anything. The helper runs as this same user, on its own thread, and
        the list reaches it as a file - it can carry a few hundred signed
        URLs, which is more than belongs on a command line."""
        if not isinstance(message.get("people"), list) or faces_hello() is None:
            note("faces-sync ignored: not a list, or this doorbell cannot recognise faces")
            return
        with self.faces_lock:
            if self.faces_running:
                self.faces_waiting = message
                note(f"faces-sync {message.get('revision')} waiting for the one running")
                return
            self.faces_running = True
        threading.Thread(target=self.run_faces, args=(message,), daemon=True).start()

    def run_faces(self, message):
        while message is not None and not self.stop:
            self.faces_once(message)
            with self.faces_lock:
                message, self.faces_waiting = self.faces_waiting, None
                if message is None:
                    self.faces_running = False

    def faces_once(self, message):
        revision = message.get("revision")
        tmp = FACES_REQUEST + ".tmp"
        try:
            fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            with os.fdopen(fd, "w") as handle:
                json.dump(message, handle)
            os.replace(tmp, FACES_REQUEST)
        except OSError as error:
            note(f"faces-sync {revision}: could not hand it over: {error}")
            return
        began = time.monotonic()
        try:
            done = subprocess.run(
                [sys.executable, FACES_HELPER, "sync", "--request", FACES_REQUEST,
                 "--store", FACES_STORE],
                stdout=subprocess.PIPE, text=True, timeout=FACES_LIMIT)
            answer = json.loads(done.stdout.strip().splitlines()[-1])
        except (OSError, subprocess.TimeoutExpired, ValueError, IndexError) as error:
            # Nothing is sent: the store is as it was, the next hello reports
            # its old revision, and the server sends the list again.
            note(f"faces-sync {revision} failed: {error!r}")
            return
        finally:
            try:
                os.unlink(FACES_REQUEST)  # signed URLs, no use to anyone afterwards
            except OSError:
                pass
        ok = sum(1 for p in answer.get("photos", []) if p.get("ok"))
        note(f"faces-sync {revision}: {ok} of {len(answer.get('photos', []))} photos usable, "
             f"{time.monotonic() - began:.0f}s")
        self.faces_unsent = {"type": "faces-status", "revision": answer.get("revision"),
                             "photos": answer.get("photos", [])}
        self.send_faces_status()

    def send_faces_status(self):
        frame = self.faces_unsent
        if frame is not None and self.send(frame):
            self.faces_unsent = None

    def read_stdin(self):
        """Lines from the daemon. EOF means the daemon is gone; so are we."""
        for line in sys.stdin:
            line = line.strip()
            if not line:
                continue
            try:
                message = json.loads(line)
            except ValueError:
                note(f"ignoring unparseable line: {line[:120]}")
                continue

            if message.get("type") == "event":
                # The connection is authoritative about who we are, but
                # sending it keeps the logs readable on both ends.
                message["deviceId"] = self.device_id
                # Before sending: the ack can come back before send returns.
                self.acks.sent(message)
                if not self.send(message):
                    # No ack will ever arrive for this one, and the core treats
                    # silence as retryable. That is exactly right.
                    note(f"not sent, link is down: {message.get('eventId')}")
            else:
                note(f"ignoring command {message.get('type')}")

        note("stdin closed; exiting")
        self.stop = True
        link = self.link
        if link is not None:
            link.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--url", required=True, help="e.g. http://192.168.0.219:4000")
    parser.add_argument("--device-id", required=True)
    parser.add_argument("--credential-file", required=True)
    parser.add_argument("--iot-dir", default=IOT_DIR,
                        help=f"this doorbell's IoT Core key and certificate (default {IOT_DIR})")
    parser.add_argument("--check", action="store_true",
                        help="verify the credential over HTTP and exit")
    parser.add_argument("--probe", action="store_true",
                        help="make the connection once - MQTT if there is a certificate, "
                             "else the WebSocket - report, and exit")
    parser.add_argument("--iot-certificate", action="store_true",
                        help="ask the server for an IoT Core certificate now, keep it, and exit")
    options = parser.parse_args()

    credential = read_credential(options.credential_file)

    if options.check:
        check(options.url, options.device_id, credential)
        return

    if options.iot_certificate:
        result, detail = request_certificate(options.url, options.device_id, credential, options.iot_dir)
        if result == "issued":
            note(f"certificate kept in {options.iot_dir}; connect to {detail}")
            return
        raise SystemExit(f"no certificate: {result} {detail}")

    if websocket is None and mqtt is None:
        raise SystemExit(
            "neither python3-websocket nor python3-paho-mqtt is installed - there is no way "
            "to the server")

    if options.probe:
        if mqtt is not None and iot_ready(options.iot_dir):
            raise SystemExit(probe_mqtt(options.device_id, options.iot_dir))
        if websocket is None:
            raise SystemExit("no certificate yet, and no python3-websocket to probe instead")
        raise SystemExit(probe(options.url, options.device_id, credential))

    Bridge(options.url, options.device_id, credential, options.iot_dir).run()


if __name__ == "__main__":
    main()
