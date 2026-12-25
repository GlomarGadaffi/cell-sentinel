# SPDX-License-Identifier: AGPL-3.0-or-later
import hashlib
import hmac
import json
import sqlite3
import struct
import threading
import unittest

from collector.health import Counters
from collector.ingest import IngestServer
from collector.keys import KeysError, NodeKey, load_keys
from collector.store import Store

from .support import (GOLDEN_ACK, GOLDEN_COVERAGE, GOLDEN_EVENT, GOLDEN_HEARTBEAT, GOLDEN_OBS, KEY,
                      Clock, connect, frame, header, heartbeat, recv_exact, temp_dir, wait_for)

ACK_LEN = 52


class Base(unittest.TestCase):
    idle = 5.0
    max_connections = 8

    def setUp(self):
        self.dir = temp_dir(self)
        self.db = self.dir / "c.db"
        self.store = Store(self.db, clock=Clock())
        self.addCleanup(self.store.close)
        self.counters = Counters()
        self.keys = {7: NodeKey(7, "window", KEY)}
        self.server = IngestServer(("127.0.0.1", 0), self.store, self.keys, self.counters,
                                   idle_timeout=self.idle, max_connections=self.max_connections)
        self.server.start()
        self.addCleanup(self.server.stop)

    def rows(self, sql):
        db = sqlite3.connect(self.db)
        try:
            return db.execute(sql).fetchall()
        finally:
            db.close()

    def raw(self):
        return self.rows("SELECT COUNT(*) FROM records")[0][0]

    def send(self, data):
        with connect(self.server.address) as s:
            s.sendall(data)
            return recv_exact(s, ACK_LEN)

    def assert_closed(self, data):
        with connect(self.server.address) as s:
            s.sendall(data)
            try:
                self.assertEqual(s.recv(64), b"")
            except ConnectionError:
                pass


def ack_value(ack):
    return struct.unpack("<II", ack[28:36])


class Protocol(Base):
    def test_golden_observation_gets_golden_ack(self):
        self.assertEqual(self.send(GOLDEN_OBS), GOLDEN_ACK)
        self.assertEqual(self.raw(), 1)

    def test_all_golden_records_on_one_connection(self):
        with connect(self.server.address) as s:
            for seq, data in ((41, GOLDEN_OBS), (42, GOLDEN_COVERAGE), (43, GOLDEN_HEARTBEAT),
                              (44, GOLDEN_EVENT)):
                s.sendall(data)
                self.assertEqual(ack_value(recv_exact(s, ACK_LEN)), (3, seq))
        self.assertEqual(self.raw(), 4)

    def test_split_reads(self):
        with connect(self.server.address) as s:
            for i in range(len(GOLDEN_OBS)):
                s.sendall(GOLDEN_OBS[i:i + 1])
            self.assertEqual(recv_exact(s, ACK_LEN), GOLDEN_ACK)

    def test_duplicate_is_acknowledged_not_stored(self):
        self.send(GOLDEN_OBS)
        self.send(GOLDEN_EVENT)
        self.assertEqual(ack_value(self.send(GOLDEN_OBS)), (3, 44))
        self.assertEqual(self.raw(), 2)
        self.assertEqual(self.counters.get("replayed", 7), 1)

    def test_replay_state_survives_restart(self):
        self.send(GOLDEN_EVENT)
        self.server.stop()
        self.store.close()
        self.store = Store(self.db, clock=Clock())
        self.addCleanup(self.store.close)
        self.server = IngestServer(("127.0.0.1", 0), self.store, self.keys, self.counters)
        self.server.start()
        self.addCleanup(self.server.stop)
        self.assertEqual(ack_value(self.send(GOLDEN_OBS)), (3, 44))
        self.assertEqual(self.raw(), 1)

    def test_lower_boot_refused_until_node_is_reset(self):
        self.send(GOLDEN_OBS)
        low = frame(header(3, boot=1, seq=0), heartbeat())
        self.assertEqual(ack_value(self.send(low)), (3, 41))
        self.assertEqual(self.raw(), 1)
        self.assertEqual(self.counters.get("boot_went_back", 7), 1)
        self.assertTrue(self.store.reset_node(7))
        self.assertEqual(ack_value(self.send(low)), (1, 0))
        self.assertEqual(self.raw(), 2)


class Rejection(Base):
    def rejected(self, data, name, node):
        self.assert_closed(data)
        self.assertTrue(wait_for(lambda: self.counters.get(name, node) == 1),
                        self.counters.snapshot())
        self.assertEqual(self.raw(), 0)

    def test_forged_tag(self):
        self.rejected(GOLDEN_OBS[:-1] + bytes([GOLDEN_OBS[-1] ^ 1]), "bad_tag", 7)

    def test_flipped_payload_bit(self):
        data = bytearray(GOLDEN_OBS)
        data[40] ^= 4
        self.rejected(bytes(data), "bad_tag", 7)

    def test_wrong_key(self):
        self.rejected(frame(header(3), heartbeat(), key=bytes(32)), "bad_tag", 7)

    def test_unknown_node(self):
        self.rejected(frame(header(3, node=8), heartbeat()), "unknown_node", 0)

    def test_bad_magic(self):
        self.rejected(b"XX" + GOLDEN_OBS[2:], "bad_frame", 0)

    def test_oversized_length(self):
        data = bytearray(GOLDEN_OBS[:28])
        data[24:26] = struct.pack("<H", 60000)
        self.rejected(bytes(data), "bad_frame", 0)

    def test_ack_frame_sent_to_collector(self):
        self.rejected(GOLDEN_ACK, "bad_frame", 0)


class BootZero(Base):
    def test_authentic_frame_with_boot_zero_is_refused_without_an_ack(self):
        # The header comment in cell_record.h: boot_id is at least 1 outside ACK frames. Sealed by hand.
        data = bytearray(GOLDEN_OBS[:-16])
        data[8:12] = bytes(4)
        data += hmac.new(KEY, data, hashlib.sha256).digest()[:16]
        crashed = []
        self.addCleanup(setattr, threading, "excepthook", threading.excepthook)
        threading.excepthook = crashed.append
        self.assert_closed(bytes(data))
        self.assertTrue(wait_for(lambda: self.counters.get("bad_value", 7) == 1))
        self.assertEqual(self.raw(), 0)
        self.assertEqual(self.send(GOLDEN_OBS), GOLDEN_ACK)
        self.assertEqual(crashed, [])


class Commit(Base):
    def test_no_ack_when_the_store_fails(self):
        def fail(*_args, **_kw):
            raise sqlite3.OperationalError("database or disk is full")

        self.store.ingest = fail
        self.assert_closed(GOLDEN_OBS)
        self.assertTrue(wait_for(lambda: self.counters.get("store_error", 0) == 1))

    def test_row_is_committed_when_the_ack_arrives(self):
        self.send(GOLDEN_OBS)
        self.assertEqual(self.raw(), 1)

    def test_journal_mode_and_sync(self):
        self.assertEqual(self.store.pragma("journal_mode"), "wal")
        self.assertEqual(self.store.pragma("synchronous"), 2)


class Limits(Base):
    idle = 0.3
    max_connections = 2

    def test_idle_connection_is_closed(self):
        self.assert_closed(GOLDEN_OBS[:10])
        self.assertTrue(wait_for(lambda: self.counters.get("timeout", 0) == 1))

    def test_connection_limit(self):
        a, b = connect(self.server.address), connect(self.server.address)
        self.addCleanup(a.close)
        self.addCleanup(b.close)
        self.assert_closed(GOLDEN_OBS)
        self.assertTrue(wait_for(lambda: self.counters.get("too_many", 0) >= 1))


class Keys(unittest.TestCase):
    def write(self, obj):
        path = temp_dir(self) / "keys.json"
        path.write_text(json.dumps(obj), encoding="utf-8")
        return path

    def test_load(self):
        keys = load_keys(self.write({"nodes": [{"node_id": 7, "name": "window", "key_hex": KEY.hex()}]}))
        self.assertEqual((keys[7].name, keys[7].key), ("window", KEY))

    def test_refused(self):
        good = {"node_id": 7, "name": "w", "key_hex": KEY.hex()}
        for nodes in ([], [dict(good, node_id=0)], [dict(good, key_hex="00")], [good, good],
                      [dict(good, key_hex="zz" * 32)], [dict(good, node_id="7")]):
            with self.assertRaises(KeysError, msg=nodes):
                load_keys(self.write({"nodes": nodes}))


if __name__ == "__main__":
    unittest.main()
