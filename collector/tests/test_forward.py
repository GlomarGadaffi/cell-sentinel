# SPDX-License-Identifier: AGPL-3.0-or-later
import socket
import threading
import unittest
from unittest import mock

from collector.forward import Forwarder
from collector.health import Counters
from collector.ingest import IngestServer
from collector.keys import NodeKey
from collector.record import cr
from collector.store import Store

from .support import (GOLDEN_COVERAGE, GOLDEN_EVENT, GOLDEN_HEARTBEAT, GOLDEN_OBS, KEY, Clock, frame,
                      header, heartbeat, temp_dir)

GOLDEN = (GOLDEN_OBS, GOLDEN_COVERAGE, GOLDEN_HEARTBEAT, GOLDEN_EVENT)


def line(data):
    return ("CSF " + data.hex() + "\n").encode()


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Base(unittest.TestCase):
    def setUp(self):
        self.store = Store(temp_dir(self) / "c.db", clock=Clock())
        self.addCleanup(self.store.close)
        self.keys = {7: NodeKey(7, "window", KEY)}
        self.counters = Counters()

    def serve(self, port=0):
        server = IngestServer(("127.0.0.1", port), self.store, self.keys, self.counters)
        server.start()
        self.addCleanup(server.stop)
        return server.address

    def forwarder(self, address, **kw):
        kw.setdefault("ack_timeout", 2.0)
        kw.setdefault("retry_min", 0.02)
        kw.setdefault("retry_max", 0.1)
        fwd = Forwarder(address, **kw)
        self.addCleanup(fwd.close)
        return fwd


class Forwarding(Base):
    def test_only_good_csf_lines_are_sent(self):
        fwd = self.forwarder(self.serve(), keys=self.keys)
        noise = (b"I (123) main: hello\n", b'CSJ {"t":"obs"}\n', b"CSF zz\n", b"CSF 00\n", b"\xff\xfe\n",
                 b"CSF " + b"0" * 5000 + b"\n")
        for item in noise:
            fwd.feed_line(item)
        for data in GOLDEN:
            fwd.feed_line(line(data))
        self.assertEqual(fwd.queued, 4)
        self.assertTrue(fwd.drain(5))
        self.assertEqual(self.store.count("records"), 4)
        for data in GOLDEN:
            fwd.feed_line(line(data))
        self.assertTrue(fwd.drain(5))
        self.assertEqual(self.store.count("records"), 4)

    def test_corrupt_frame_is_dropped_locally_with_keys(self):
        fwd = self.forwarder(self.serve(), keys=self.keys)
        fwd.feed_line(line(GOLDEN_OBS[:-1] + b"\x00"))
        self.assertEqual((fwd.queued, fwd.bad), (0, 1))

    def test_header_the_codec_refuses_is_counted_not_queued(self):
        fwd = self.forwarder(self.serve())
        bad = bytearray(GOLDEN_OBS)
        bad[26] = 1  # reserved header byte
        self.assertFalse(fwd.feed_line(line(bytes(bad))))
        self.assertEqual((fwd.queued, fwd.bad), (0, 1))

    def test_nothing_is_sent_to_an_address_outside_the_lan(self):
        address = self.serve()
        with mock.patch("collector.forward.on_lan", return_value=False):
            fwd = self.forwarder(address, keys=self.keys)
            fwd.feed_line(line(GOLDEN_OBS))
            self.assertFalse(fwd.drain(0.4))
        self.assertEqual(self.store.count("records"), 0)

    def test_without_keys(self):
        fwd = self.forwarder(self.serve())
        for data in GOLDEN:
            fwd.feed_line(line(data))
        self.assertTrue(fwd.drain(5))
        self.assertEqual(self.store.count("records"), 4)

    def test_frames_are_held_until_the_collector_is_up(self):
        port = free_port()
        fwd = self.forwarder(("127.0.0.1", port))
        for data in GOLDEN:
            fwd.feed_line(line(data))
        self.assertFalse(fwd.drain(0.3))
        self.assertEqual(fwd.queued, 4)
        self.serve(port)
        self.assertTrue(fwd.drain(5))
        self.assertEqual(self.store.count("records"), 4)

    def test_queue_is_bounded_and_drops_oldest(self):
        fwd = self.forwarder(("127.0.0.1", free_port()), capacity=3)
        for data in GOLDEN:
            fwd.feed_line(line(data))
        self.assertEqual((fwd.queued, fwd.dropped), (3, 1))
        self.serve(fwd.address[1])
        self.assertTrue(fwd.drain(5))
        self.assertEqual(self.store.count("records"), 3)

    def test_forged_ack_does_not_release(self):
        listener = socket.create_server(("127.0.0.1", 0))
        self.addCleanup(listener.close)
        forged = frame(header(5, boot=0, seq=0, uptime=0), cr.Ack(boot_id=99, seq=0), key=bytes(32))

        def fake():
            try:
                conn, _ = listener.accept()
                with conn:
                    conn.recv(4096)
                    conn.sendall(forged)
            except OSError:
                pass

        threading.Thread(target=fake, daemon=True).start()
        fwd = self.forwarder(listener.getsockname(), keys=self.keys, ack_timeout=0.3)
        fwd.feed_line(line(frame(header(3), heartbeat())))
        self.assertFalse(fwd.drain(0.6))
        self.assertEqual(fwd.queued, 1)


if __name__ == "__main__":
    unittest.main()
