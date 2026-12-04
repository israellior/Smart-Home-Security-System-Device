#!/usr/bin/env python3
"""The parts of server-bridge.py that decide things without a network.

    python3 -m unittest discover -s pi/tests -p 'test_*.py' -v

No framework: unittest is in the standard library, and so is everything this
needs. paho is not imported for these - the bridge treats it as optional, so
--check works without it - and so they run anywhere Python does.
"""

import importlib.util
import json
import os
import types
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("server_bridge", os.path.join(HERE, "..", "server-bridge.py"))
bridge_module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bridge_module)

AckFilter = bridge_module.AckFilter
FacesParts = bridge_module.FacesParts
MqttLink = bridge_module.MqttLink
Bridge = bridge_module.Bridge


class FakeClock:
    def __init__(self):
        self.now = 1000.0

    def __call__(self):
        return self.now


class AckFilterTest(unittest.TestCase):
    def test_the_ack_for_the_alert_in_flight_passes_once(self):
        acks = AckFilter()
        acks.sent({"eventId": "e1", "kind": "ring"})
        self.assertTrue(acks.admit({"eventId": "e1", "kind": "ring", "ok": True}))
        self.assertFalse(acks.admit({"eventId": "e1", "kind": "ring", "ok": True}), "a repeat")

    def test_a_late_ack_for_an_earlier_alert_is_dropped(self):
        acks = AckFilter()
        acks.sent({"eventId": "e1", "kind": "ring"})
        acks.sent({"eventId": "e2", "kind": "motion"})
        self.assertFalse(acks.admit({"eventId": "e1", "kind": "ring", "ok": True}))
        self.assertTrue(acks.admit({"eventId": "e2", "kind": "motion", "ok": True}))

    def test_the_kind_must_match_too(self):
        # The server acknowledges the kind that was sent; the daemon dedupes on
        # (eventId, kind), so a motion acked as a ring must not pass for it.
        acks = AckFilter()
        acks.sent({"eventId": "e1", "kind": "motion"})
        self.assertFalse(acks.admit({"eventId": "e1", "kind": "ring", "ok": True}))

    def test_nothing_in_flight_lets_nothing_through(self):
        self.assertFalse(AckFilter().admit({"eventId": "e1", "kind": "ring"}))


def part(revision, n, of, *ids):
    return {"type": "faces-sync", "revision": revision, "part": n, "parts": of,
            "people": [{"id": i, "photos": []} for i in ids]}


class FacesPartsTest(unittest.TestCase):
    def setUp(self):
        self.clock = FakeClock()
        self.parts = FacesParts(timeout=120, retries=3, clock=self.clock)

    def test_parts_in_any_order_make_the_list_in_part_order(self):
        self.assertIsNone(self.parts.add(part(7, 3, 3, "p3")))
        self.assertIsNone(self.parts.add(part(7, 1, 3, "p1")))
        whole = self.parts.add(part(7, 2, 3, "p2"))
        self.assertEqual(whole["type"], "faces-sync")
        self.assertEqual(whole["revision"], 7)
        self.assertEqual([p["id"] for p in whole["people"]], ["p1", "p2", "p3"])
        self.assertNotIn("part", whole)

    def test_a_repeated_part_counts_once(self):
        self.assertIsNone(self.parts.add(part(7, 1, 2, "p1")))
        self.assertIsNone(self.parts.add(part(7, 1, 2, "p1")))
        self.assertIsNotNone(self.parts.add(part(7, 2, 2, "p2")))

    def test_an_empty_list_is_one_part(self):
        whole = self.parts.add(part(9, 1, 1))
        self.assertEqual(whole["people"], [])

    def test_a_newer_revision_replaces_an_unfinished_older_one(self):
        self.parts.add(part(7, 1, 2, "old"))
        self.assertIsNone(self.parts.add(part(8, 1, 2, "a")))
        whole = self.parts.add(part(8, 2, 2, "b"))
        self.assertEqual([p["id"] for p in whole["people"]], ["a", "b"])

    def test_an_older_revision_is_ignored_while_a_newer_is_put_together(self):
        self.parts.add(part(8, 1, 2, "a"))
        self.assertIsNone(self.parts.add(part(7, 1, 1, "stale")))
        self.assertIsNotNone(self.parts.add(part(8, 2, 2, "b")))

    def test_malformed_parts_are_ignored(self):
        for bad in ({"revision": 1, "part": 0, "parts": 1, "people": []},
                    {"revision": 1, "part": 2, "parts": 1, "people": []},
                    {"revision": 1, "part": 1, "parts": 1, "people": "x"},
                    {"revision": "1", "part": 1, "parts": 1, "people": []},
                    {"revision": 1, "part": 1, "parts": 10_000, "people": []}):
            self.assertIsNone(self.parts.add(bad), bad)

    def test_incomplete_after_the_timeout_is_asked_for_again_a_few_times_only(self):
        asked = []
        for _ in range(5):
            self.parts.add(part(7, 1, 2, "p1"))
            self.clock.now += 121
            asked.append(self.parts.overdue())
        self.assertEqual(asked, [7, 7, 7, None, None])

    def test_not_overdue_before_the_timeout(self):
        self.parts.add(part(7, 1, 2, "p1"))
        self.clock.now += 60
        self.assertIsNone(self.parts.overdue())
        self.assertIsNotNone(self.parts.add(part(7, 2, 2, "p2")))


class Message:
    def __init__(self, topic, payload):
        self.topic = topic
        self.payload = payload if isinstance(payload, bytes) else json.dumps(payload).encode()


class Recorder:
    """Stands in for the bridge, to see what a link hands it."""

    def __init__(self):
        self.device_id = "porch-9"
        self.iot_dir = "/nonexistent"
        self.got = []

    def on_message(self, link, kind, message):
        self.got.append((kind, message))


class MqttTopicTest(unittest.TestCase):
    def setUp(self):
        self.bridge = Recorder()
        self.link = MqttLink(self.bridge)

    def test_the_topic_decides_the_type(self):
        self.link.on_message(None, None, Message("porchlight/porch-9/down/viewer-requested",
                                                 {"type": "something-else", "peer": 3}))
        self.assertEqual(self.bridge.got, [("viewer-requested", {"type": "viewer-requested", "peer": 3})])

    def test_another_doorbells_topic_is_ignored(self):
        self.link.on_message(None, None, Message("porchlight/porch-1/down/removed", {}))
        self.assertEqual(self.bridge.got, [])

    def test_a_payload_that_is_not_a_json_object_is_ignored(self):
        self.link.on_message(None, None, Message("porchlight/porch-9/down/update", b"not json"))
        self.link.on_message(None, None, Message("porchlight/porch-9/down/update", [1, 2]))
        self.assertEqual(self.bridge.got, [])

    def test_up_topics_are_the_doorbells_own(self):
        self.assertEqual(self.link.up, "porchlight/porch-9/up/")
        self.assertEqual(self.link.down, "porchlight/porch-9/down/")


class FakeReason:
    """paho's ReasonCode, as far as on_disconnect looks at one."""

    def __init__(self, value, name):
        self.value = value
        self.name = name

    def __str__(self):
        return self.name


class TakeoverTest(unittest.TestCase):
    def test_being_taken_over_is_not_fatal(self):
        link = MqttLink(Recorder())
        link.on_disconnect(None, None, None, FakeReason(0x8E, "Session taken over"), None)
        self.assertIsNone(link.fatal)
        self.assertTrue(link.ended.is_set())
        self.assertIn("taken over", link.reason)

    def test_paho_2_1_reports_a_takeover_as_a_normal_disconnection(self):
        # What the laptop test against IoT Core saw: paho 2.1.0 drops the
        # one-byte reason. It must end the same way as above.
        link = MqttLink(Recorder())
        link.on_disconnect(None, None, None, FakeReason(0, "Normal disconnection"), None)
        self.assertIsNone(link.fatal)
        self.assertTrue(link.ended.is_set())


class BackoffTest(unittest.TestCase):
    """How long the bridge waits before connecting again, jitter pinned at 1x."""

    def setUp(self):
        self.clock = FakeClock()
        self.bridge = Bridge("https://example.invalid", "porch-9", "pl_porch-9_x", iot_dir="/nonexistent")
        self.link = types.SimpleNamespace(kind="mqtt")
        self.came_up = bridge_module.Outcome(ready=True, reason="disconnected: Normal disconnection")
        for patch in (mock.patch.object(bridge_module.time, "monotonic", self.clock),
                      mock.patch.object(bridge_module.random, "random", lambda: 0.5),
                      mock.patch.object(bridge_module, "emit", lambda message: None)):
            patch.start()
            self.addCleanup(patch.stop)

    def connection(self, lasted):
        """One connection that came up, stayed up this long, and dropped."""
        self.bridge.on_ready(self.link)
        self.clock.now += lasted
        return self.bridge.next_wait(self.came_up)

    def test_connections_dropped_at_once_back_off_like_failures(self):
        # Two connections with one identity, each knocking the other off.
        waits = [self.connection(lasted=1) for _ in range(8)]
        self.assertEqual(waits, [1, 2, 4, 8, 16, 32, 60, 60])

    def test_a_connection_that_lasted_starts_the_delay_again(self):
        for _ in range(6):
            self.connection(lasted=1)
        self.assertEqual(self.connection(lasted=61), 1)
        self.assertEqual(self.connection(lasted=1), 2)


class CertificateTest(unittest.TestCase):
    """When the bridge asks the server for a certificate - with no WebSocket to
    fall back on, a doorbell without one has no link at all."""

    def setUp(self):
        self.clock = FakeClock()
        self.bridge = Bridge("https://example.invalid", "porch-9", "pl_porch-9_x", iot_dir="/nonexistent")
        self.answer = ("failed", "cannot reach the server")
        self.asked = 0
        self.emitted = []

        def request_certificate(*_args):
            self.asked += 1
            return self.answer

        for patch in (mock.patch.object(bridge_module.time, "monotonic", self.clock),
                      mock.patch.object(bridge_module.random, "random", lambda: 0.5),
                      mock.patch.object(bridge_module, "request_certificate", request_certificate),
                      mock.patch.object(bridge_module, "emit", self.emitted.append)):
            patch.start()
            self.addCleanup(patch.stop)

    def test_a_first_certificate_is_asked_for_at_every_attempt(self):
        for _ in range(3):
            self.bridge.ask_certificate("none yet")
            self.clock.now += 2
        self.assertEqual(self.asked, 3)

    def test_a_renewal_at_most_every_fifteen_minutes(self):
        self.bridge.ask_certificate("not authorized", renewal=True)
        self.clock.now += 14 * 60
        self.bridge.ask_certificate("not authorized", renewal=True)
        self.assertEqual(self.asked, 1)
        self.clock.now += 61
        self.bridge.ask_certificate("not authorized", renewal=True)
        self.assertEqual(self.asked, 2)

    def test_the_servers_wait_holds_for_a_first_certificate_too(self):
        self.answer = ("wait", 600)
        self.bridge.ask_certificate("none yet")
        self.clock.now += 599
        self.bridge.ask_certificate("none yet")
        self.assertEqual(self.asked, 1)
        self.clock.now += 2
        self.bridge.ask_certificate("none yet")
        self.assertEqual(self.asked, 2)

    def test_a_refused_credential_is_fatal(self):
        self.answer = ("refused", '{"error":"Invalid device credential"}')
        self.assertFalse(self.bridge.ask_certificate("none yet"))
        self.assertTrue(self.bridge.stop)
        self.assertEqual(self.emitted, [{"type": "fatal", "reason": "credential-rejected"}])

    def test_three_drops_before_connack_ask_for_a_new_one(self):
        dropped = bridge_module.Outcome(before_connack=True, reason="disconnected: Unspecified error")
        for _ in range(2):
            self.bridge.next_wait(dropped)
        self.assertEqual(self.asked, 0)
        self.bridge.next_wait(dropped)
        self.assertEqual(self.asked, 1)

    def test_not_authorized_asks_at_once_and_waits_long_if_none_comes(self):
        refused = bridge_module.Outcome(refused=True, reason="connection refused: Not authorized")
        self.assertEqual(self.bridge.next_wait(refused), 60)
        self.assertEqual(self.asked, 1)

    def test_a_new_certificate_reconnects_at_once(self):
        self.answer = ("issued", "a1b2c3-ats.iot.eu-west-1.amazonaws.com")
        refused = bridge_module.Outcome(refused=True, reason="connection refused: Not authorized")
        self.bridge.delay = 32
        self.assertEqual(self.bridge.next_wait(refused), 1)


class BridgeDispatchTest(unittest.TestCase):
    """What the bridge does with a command, whichever link brought it."""

    def setUp(self):
        self.bridge = Bridge("https://example.invalid", "porch-9", "pl_porch-9_x", iot_dir="/nonexistent")
        self.emitted = []
        self.started = []
        bridge_module.emit = self.emitted.append
        self.bridge.start_wifi = lambda request: self.started.append(("wifi", request))
        self.bridge.start_faces = lambda message: self.started.append(("faces", message))
        self.bridge.start_update = lambda message: self.started.append(("update", message))

    def tearDown(self):
        bridge_module.emit = original_emit

    def test_a_repeated_wifi_join_is_handled_once(self):
        join = {"type": "wifi-join", "id": "j1", "ssid": "Net", "psk": "secret12"}
        self.bridge.on_message(None, "wifi-join", dict(join))
        self.bridge.on_message(None, "wifi-join", dict(join))
        self.assertEqual(len(self.started), 1)
        self.bridge.on_message(None, "wifi-join", dict(join, id="j2"))
        self.assertEqual(len(self.started), 2)

    def test_faces_parts_go_on_only_when_whole_and_a_whole_list_at_once(self):
        self.bridge.on_message(None, "faces-sync", part(4, 1, 2, "a"))
        self.assertEqual(self.started, [])
        self.bridge.on_message(None, "faces-sync", part(4, 2, 2, "b"))
        self.assertEqual(self.started[0][0], "faces")
        self.assertEqual([p["id"] for p in self.started[0][1]["people"]], ["a", "b"])
        # The WebSocket's form: the whole list in one message.
        self.bridge.on_message(None, "faces-sync", {"type": "faces-sync", "revision": 5, "people": []})
        self.assertEqual(self.started[1], ("faces", {"type": "faces-sync", "revision": 5, "people": []}))

    def test_only_the_ack_for_the_alert_in_flight_reaches_the_daemon(self):
        self.bridge.acks.sent({"eventId": "e2", "kind": "ring"})
        self.bridge.on_message(None, "event-ack", {"type": "event-ack", "eventId": "e1", "kind": "ring", "ok": True})
        self.bridge.on_message(None, "event-ack", {"type": "event-ack", "eventId": "e2", "kind": "ring", "ok": True})
        self.assertEqual([m["eventId"] for m in self.emitted], ["e2"])

    def test_removed_is_fatal(self):
        self.bridge.on_message(None, "removed", {"type": "removed", "reason": "deleted"})
        self.assertTrue(self.bridge.stop)
        self.assertEqual(self.emitted, [{"type": "fatal", "reason": "removed"}])

    def test_the_viewer_cue_goes_to_the_daemon(self):
        self.bridge.on_message(None, "viewer-requested", {"type": "viewer-requested", "peer": 7})
        self.assertEqual(self.emitted, [{"type": "viewer-requested", "peer": 7}])

    def test_a_kvs_cue_reaches_the_daemon_with_its_channel_whole(self):
        video = {"channel": "porchlight-porch-9", "region": "eu-west-1",
                 "credentialsEndpoint": "abc.credentials.iot.eu-west-1.amazonaws.com",
                 "roleAlias": "porchlight-doorbell-video"}
        self.bridge.on_message(None, "viewer-requested", {"type": "viewer-requested", "peer": "kvs", "video": video})
        self.assertEqual(self.emitted, [{"type": "viewer-requested", "peer": "kvs", "video": video}])

    def test_call_end_goes_to_the_daemon(self):
        self.bridge.on_message(None, "call-end", {"type": "call-end"})
        self.assertEqual(self.emitted, [{"type": "call-end"}])


class FromDaemonTest(unittest.TestCase):
    """What the bridge does with a line from the daemon."""

    def setUp(self):
        self.bridge = Bridge("https://example.invalid", "porch-9", "pl_porch-9_x", iot_dir="/nonexistent")
        self.sent = []
        self.up = True
        self.bridge.send = lambda message: self.up and (self.sent.append(message) or True)

    def test_the_calls_state_goes_to_the_server_as_it_is(self):
        self.bridge.from_daemon({"type": "call-status", "state": "live", "session": "412.1"})
        self.assertEqual(self.sent, [{"type": "call-status", "state": "live", "session": "412.1"}])

    def test_a_state_that_could_not_be_said_is_not_kept(self):
        self.up = False
        self.bridge.from_daemon({"type": "call-status", "state": "live", "session": "412.1"})
        self.up = True
        self.bridge.from_daemon({"type": "call-status", "state": "down"})
        self.assertEqual(self.sent, [{"type": "call-status", "state": "down"}])

    def test_an_alert_carries_the_device_id_and_is_awaited(self):
        self.bridge.from_daemon({"type": "event", "eventId": "e1", "kind": "ring"})
        self.assertEqual(self.sent[0]["deviceId"], "porch-9")
        self.assertTrue(self.bridge.acks.admit({"eventId": "e1", "kind": "ring", "ok": True}))

    def test_anything_else_stays_here(self):
        self.bridge.from_daemon({"type": "reboot"})
        self.assertEqual(self.sent, [])


class HelloTest(unittest.TestCase):
    def tearDown(self):
        bridge_module.KVS_CALL = False

    def test_kvs_calls_are_offered_only_when_the_daemon_says_the_program_is_there(self):
        self.assertFalse(bridge_module.capabilities()["kvsCall"])
        bridge_module.KVS_CALL = True
        self.assertTrue(bridge_module.capabilities()["kvsCall"])
        self.assertEqual(bridge_module.iot_hello()["type"], "hello")


original_emit = bridge_module.emit

if __name__ == "__main__":
    unittest.main()
