# SPDX-License-Identifier: AGPL-3.0-or-later
"""Tests for tools/cell_record.py.

Expected bytes are the "Golden vectors" of docs/ARCHITECTURE.md section 7, expected field values are the
prose beside them, and every rejected value is taken from the rules in cell_record.h. Wire offsets are
payload offsets from cell_record.h plus the 28-byte header.
"""
import dataclasses
import hashlib
import hmac
import pathlib
import random
import re
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import cell_record as cr  # noqa: E402

KEY = bytes(range(32))

GOLDEN_HEX = {
    "observation": (
        "4353010107000000030000002900000040e20100000000005000000005000000"
        "209a1d002500010007003202280254edc0030000ddffffffa4250000e1100100"
        "0166000000000000010001000200000000000000000000000000000000000000"
        "000000000000000000000000e3cfabaf3c1e9d2d778e3975e3086b1c"),
    "coverage": (
        "4353010207000000030000002a0000006ce20100000000003000000005000000"
        "e803000000000000c4090000a4250000020000000000010001042802209a1d00"
        "209a1d0060a7200060a720009fdd86b9318be67422a5ecbc0082b68d"),
    "heartbeat": (
        "4353010307000000030000002b00000020bf0200000000003400000001060000"
        "a4250000a086010000080000000000000c000000000000000300600000000000"
        "302e312e30000000000000000000000042e5d37a2e7b5dc0af983350c63ae112"),
    "event": (
        "4353010407000000030000002c000000400d0300000000004800000006000000"
        "60a72000650001010600030007000000611ee70363000200f401000060f00000"
        "0102000060f0ffff0000000002020000507398000000000003020000611e0000"
        "000000008d6cf6781aa85d83b52553bcc3559dd3"),
    "ack": (
        "4353010507000000000000000000000000000000000000000800000003000000"
        "29000000190ea59c1e6524b887333879c56234f7"),
}
GOLDEN = {name: bytes.fromhex(text) for name, text in GOLDEN_HEX.items()}


def golden_records():
    """The five records as the prose describes them: name -> (header, body)."""
    return {
        "observation": (
            cr.Header(cr.OBSERVATION, 7, 3, 41, 123456),
            cr.Observation(
                scan_id=5, freq_khz=1940000, pci=37, rat=1, layout=0, flags=0x0001 | 0x0002 | 0x0004,
                nprb=50, ports=2, rx_gain=40, sib_band=2, signal_cdb=-4780, snr_cdb=960, cfo_hz=-35,
                xtal_ppb=9636, tac=4321, cell_id=26113, plmn=[cr.Plmn(1, 1, 2)])),
        "coverage": (
            cr.Header(cr.COVERAGE, 7, 3, 42, 123500),
            cr.Coverage(
                scan_id=5, start_uptime_ms=1000, duration_ms=2500, xtal_ppb=9636, points=2, not_tunable=0,
                no_capture=0, cells=1, rat=1, flags=0x04, rx_gain=40,
                ranges=[(1940000, 1940000), (2140000, 2140000)])),
        "heartbeat": (
            cr.Header(cr.HEARTBEAT, 7, 3, 43, 180000),
            cr.Heartbeat(
                reset_reason=1, flags=0x02 | 0x04, xtal_ppb=9636, free_heap=100000, min_free_stack=2048,
                ring_dropped=0, scans=12, capture_failures=0, rules_cells=3, rules_cells_max=96,
                events_dropped=0, fw_build="0.1.0")),
        "event": (
            cr.Header(cr.EVENT, 7, 3, 44, 200000),
            cr.Event(
                scan_id=6, freq_khz=2140000, pci=101, rat=1, flags=0x01, score=6, reason_mask=0x7, tac=7777,
                plmn=cr.Plmn(999, 99, 2), cell_id=500, signal_cdb=-4000,
                reasons=[cr.Reason(1, 2, -4000, 0), cr.Reason(2, 2, 9990992, 0), cr.Reason(3, 2, 7777, 0)])),
        "ack": (cr.Header(cr.ACK, 7, 0, 0, 0), cr.Ack(3, 41)),
    }


def reseal(frame):
    body = bytes(frame[:-16])
    return body + hmac.new(KEY, body, hashlib.sha256).digest()[:16]


def patch(name, offset, value, width):
    frame = bytearray(GOLDEN[name])
    frame[offset:offset + width] = value.to_bytes(width, "little")
    return reseal(frame)


class Base(unittest.TestCase):
    def assertStatus(self, status, function, *args):
        with self.assertRaises(cr.CellRecordError) as caught:
            function(*args)
        self.assertEqual(caught.exception.status, status)
        self.assertIsInstance(caught.exception, ValueError)


class Golden(Base):
    def test_constants(self):
        self.assertEqual(
            (cr.VERSION, cr.HEADER_LEN, cr.TAG_LEN, cr.KEY_LEN, cr.FRAME_MAX), (1, 28, 16, 32, 204))
        self.assertEqual((cr.OBSERVATION, cr.COVERAGE, cr.HEARTBEAT, cr.EVENT, cr.ACK), (1, 2, 3, 4, 5))

    def test_vectors_here_are_those_in_the_document(self):
        text = (ROOT / "docs" / "ARCHITECTURE.md").read_text(encoding="utf-8")
        section = text[text.index("### Golden vectors"):text.index("## 8. Rules")]
        blocks = re.findall(r"```\n(.*?)```", section, re.S)
        self.assertEqual(["".join(b.split()) for b in blocks], list(GOLDEN_HEX.values()))

    def test_encode(self):
        for name, (header, body) in golden_records().items():
            with self.subTest(name):
                self.assertEqual(cr.encode(header, body, KEY).hex(), GOLDEN_HEX[name])

    def test_decode_and_peek(self):
        for name, (header, body) in golden_records().items():
            with self.subTest(name):
                self.assertEqual(cr.peek(GOLDEN[name]), (header, len(GOLDEN[name])))
                got_header, got_body = cr.decode(GOLDEN[name], KEY)
                self.assertEqual(got_header, header)
                self.assertIs(type(got_body), type(body))
                self.assertEqual(got_body, body)

    def test_field_names_and_counts(self):
        def names(cls):
            return [f.name for f in dataclasses.fields(cls)]

        self.assertEqual(names(cr.Header), ["type", "node_id", "boot_id", "seq", "uptime_ms"])
        self.assertEqual(names(cr.Plmn), ["mcc", "mnc", "mnc_digits"])
        self.assertEqual(names(cr.Reason), ["code", "points", "observed", "expected"])
        self.assertEqual(names(cr.Ack), ["boot_id", "seq"])
        records = golden_records()
        self.assertEqual(records["observation"][1].nplmn, 1)
        self.assertEqual(records["coverage"][1].nranges, 2)
        self.assertEqual(records["event"][1].nreasons, 3)
        self.assertEqual(cr.Event().plmn, cr.Plmn(0, 0, 0))


def obs(**changes):
    return dataclasses.replace(golden_records()["observation"][1], **changes)


def no_mib(**changes):
    values = dict(flags=0, nprb=0, ports=0, xtal_ppb=0, sib_band=0, tac=0, cell_id=0, plmn=[])
    values.update(changes)
    return obs(**values)


def nr(**changes):
    values = dict(rat=2, pci=1007, flags=0x0001 | 0x0008, nr_scs_khz=30, nr_kssb=31, nr_coreset0=15,
                  nr_ss0=15, nr_ssb=63)
    values.update(changes)
    return no_mib(**values)


def no_sib(**changes):
    values = dict(flags=0x0001 | 0x0004, sib_band=0, tac=0, cell_id=0, plmn=[])
    values.update(changes)
    return obs(**values)


def cov(**changes):
    return dataclasses.replace(golden_records()["coverage"][1], **changes)


def hb(**changes):
    return dataclasses.replace(golden_records()["heartbeat"][1], **changes)


def evt(**changes):
    return dataclasses.replace(golden_records()["event"][1], **changes)


def reasons(*codes):
    return [cr.Reason(c, 1, 0, 0) for c in codes]


class TableFullFlag(Base):
    def test_the_table_full_heartbeat_flag_round_trips(self):
        header_, _ = golden_records()["heartbeat"]
        body = hb(flags=0x08)
        self.assertEqual(cr.decode(cr.encode(header_, body, KEY), KEY)[1].flags, 0x08)


class EncodeRules(Base):
    BAD = [
        obs(rat=0), obs(rat=3), obs(freq_khz=0), obs(freq_khz=6000001), obs(pci=504), obs(flags=0x0047),
        obs(layout=4), obs(sib_band=64), obs(xtal_ppb=50001), obs(xtal_ppb=-50001), obs(nr_scs_khz=15),
        obs(nr_kssb=1), obs(nr_coreset0=1), obs(nr_ss0=1), obs(nr_ssb=1), obs(nprb=0), obs(nprb=7),
        obs(ports=0), obs(ports=3), obs(plmn=[]), obs(plmn=[cr.Plmn(1, 1, 2)] * 7), obs(cell_id=0x10000000),
        obs(plmn=[cr.Plmn(1000, 1, 2)]), obs(plmn=[cr.Plmn(1, 1000, 3)]), obs(plmn=[cr.Plmn(1, 100, 2)]),
        obs(plmn=[cr.Plmn(1, 1, 0)]), obs(plmn=[cr.Plmn(1, 1, 4)]),
        no_sib(sib_band=1), no_sib(tac=1), no_sib(cell_id=1), no_sib(plmn=[cr.Plmn(1, 1, 2)]),
        no_sib(flags=0x0001 | 0x0008),
        no_mib(nprb=6), no_mib(ports=1), no_mib(xtal_ppb=1), no_mib(flags=0x0004),
        no_mib(flags=0x0002, plmn=[cr.Plmn(1, 1, 2)]), no_mib(flags=0x0008),
        nr(pci=1008), nr(layout=1), nr(nprb=6), nr(ports=1), nr(xtal_ppb=1), nr(sib_band=1), nr(tac=1),
        nr(plmn=[cr.Plmn(1, 1, 2)]), nr(cell_id=1), nr(flags=0x0003), nr(flags=0x0005), nr(flags=0x0021),
        nr(nr_scs_khz=60), nr(nr_kssb=32), nr(nr_coreset0=16), nr(nr_ss0=16), nr(nr_ssb=64), nr(flags=0),
        nr(flags=0x0008, nr_scs_khz=0, nr_kssb=0, nr_coreset0=0, nr_ss0=0, nr_ssb=0),
        cov(rat=0), cov(flags=8), cov(ranges=[]), cov(ranges=[(1, 1)] * 17), cov(ranges=[(0, 5)]),
        cov(ranges=[(6, 5)]), cov(ranges=[(1, 6000001)]), cov(not_tunable=1, no_capture=2),
        cov(points=100, not_tunable=0xFFFF, no_capture=2), cov(xtal_ppb=-50001),
        hb(flags=0x10), hb(rules_cells=97), hb(xtal_ppb=50001), hb(fw_build="a\0b"), hb(fw_build="a\x1fb"),
        hb(fw_build="a\x7f"), hb(fw_build="\u00e9"), hb(fw_build="x" * 17), hb(fw_build="ab\0"),
        evt(rat=3), evt(freq_khz=0), evt(pci=504), evt(flags=2), evt(reason_mask=0, reasons=[]),
        evt(reason_mask=0x80007), evt(reasons=reasons(1, 2)), evt(reasons=reasons(1, 2, 3, 4)),
        evt(reasons=reasons(0, 2, 3)), evt(reasons=reasons(1, 2, 20)), evt(reasons=reasons(1, 1, 3)),
        evt(reasons=reasons(2, 1, 3)), evt(reasons=reasons(1, 2, 4)),
        evt(plmn=cr.Plmn(0, 0, 0), cell_id=0), evt(plmn=cr.Plmn(999, 0, 0), tac=0, cell_id=0),
        evt(plmn=cr.Plmn(0, 99, 0), tac=0, cell_id=0), evt(plmn=cr.Plmn(0, 0, 0), tac=0),
        evt(plmn=cr.Plmn(999, 99, 1)), evt(plmn=cr.Plmn(1000, 99, 2)), evt(plmn=cr.Plmn(999, 100, 2)),
        evt(cell_id=0x10000000),
        cr.Ack(0, 41),
    ]

    # Values that do not fit their wire field.
    TOO_WIDE = [
        obs(scan_id=1 << 32), obs(scan_id=-1), obs(signal_cdb=32768), obs(snr_cdb=-32769),
        obs(cfo_hz=1 << 31), obs(rx_gain=256), no_sib(tac=65536), obs(tac=65536),
        cov(start_uptime_ms=1 << 64), cov(cells=65536), hb(free_heap=1 << 32), hb(reset_reason=-1),
        evt(score=65536), evt(reasons=[cr.Reason(1, 256, 0, 0)] + reasons(2, 3)),
        evt(reasons=[cr.Reason(1, 1, 1 << 31, 0)] + reasons(2, 3)), cr.Ack(1, 1 << 32),
        obs(scan_id=1.0), obs(scan_id=None),
    ]

    def header_for(self, body):
        kinds = {cr.Observation: cr.OBSERVATION, cr.Coverage: cr.COVERAGE, cr.Heartbeat: cr.HEARTBEAT,
                 cr.Event: cr.EVENT, cr.Ack: cr.ACK}
        kind = kinds[type(body)]
        return cr.Header(kind, 7, 0, 0, 0) if kind == cr.ACK else cr.Header(kind, 7, 3, 1, 1)

    def test_bad_values(self):
        for body in self.BAD + self.TOO_WIDE:
            with self.subTest(body=body):
                self.assertStatus("value", cr.encode, self.header_for(body), body, KEY)

    def test_bad_headers(self):
        body = obs()
        for header in [cr.Header(1, 0, 3, 1, 1), cr.Header(1, 7, 0, 1, 1), cr.Header(1, 1 << 32, 3, 1, 1),
                       cr.Header(1, 7, 3, 1 << 32, 1), cr.Header(1, 7, 3, 1, 1 << 64),
                       cr.Header(1, 7, 3, -1, 1)]:
            with self.subTest(header=header):
                self.assertStatus("value", cr.encode, header, body, KEY)
        for header in [cr.Header(5, 7, 1, 0, 0), cr.Header(5, 7, 0, 1, 0), cr.Header(5, 7, 0, 0, 1)]:
            with self.subTest(header=header):
                self.assertStatus("value", cr.encode, header, cr.Ack(1, 1), KEY)
        self.assertStatus("type", cr.encode, cr.Header(0, 7, 3, 1, 1), body, KEY)
        self.assertStatus("type", cr.encode, cr.Header(6, 7, 3, 1, 1), body, KEY)
        self.assertStatus("arg", cr.encode, cr.Header(cr.COVERAGE, 7, 3, 1, 1), body, KEY)
        self.assertStatus("arg", cr.encode, cr.Header(cr.OBSERVATION, 7, 3, 1, 1), None, KEY)
        self.assertStatus("arg", cr.encode, None, body, KEY)
        for key in [b"", KEY[:31], KEY + b"x", None, "k" * 32]:
            with self.subTest(key=key):
                self.assertStatus("arg", cr.encode, self.header_for(body), body, key)
                self.assertStatus("arg", cr.decode, GOLDEN["observation"], key)

    def test_edges(self):
        good = [
            obs(freq_khz=1, pci=503, layout=3, sib_band=63, xtal_ppb=50000, cell_id=0x0FFFFFFF, tac=65535,
                signal_cdb=-32768, snr_cdb=32767, cfo_hz=-(1 << 31), rx_gain=255, flags=0x003F,
                plmn=[cr.Plmn(999, 999 - i, 3) for i in range(6)]),
            obs(freq_khz=6000000, xtal_ppb=-50000, cfo_hz=(1 << 31) - 1),
            no_mib(flags=0x0010 | 0x0020), nr(), nr(flags=0x0010, nr_scs_khz=0, nr_kssb=0, nr_coreset0=0,
                                                   nr_ss0=0, nr_ssb=0),
            cov(ranges=[(1 + i, 6000000) for i in range(16)], points=65535, not_tunable=65520,
                no_capture=15, flags=7, start_uptime_ms=(1 << 64) - 1),
            hb(fw_build=" ~23456789abcdef", rules_cells=96, flags=7), hb(fw_build="", rules_cells=0,
                                                                         rules_cells_max=0),
            evt(reason_mask=0x7FFFF, reasons=reasons(*range(12, 20)), score=65535),
            evt(flags=0, tac=0, cell_id=0, plmn=cr.Plmn(0, 0, 0), reason_mask=1 << 18, reasons=reasons(19)),
            cr.Ack((1 << 32) - 1, 0),
        ]
        for body in good:
            with self.subTest(body=body):
                header = self.header_for(body)
                self.assertEqual(cr.decode(cr.encode(header, body, KEY), KEY), (header, body))


class DecodeRules(Base):
    # (vector, payload offset, value, width): the same table as the C test.
    BAD = {
        "observation": [
            (4, 0, 4), (4, 6000001, 4), (8, 504, 2), (10, 0, 1), (10, 3, 1), (11, 4, 1), (12, 0x47, 2),
            (12, 0x8007, 2), (12, 0x05, 2), (12, 0x02, 2), (14, 0, 1), (14, 7, 1), (15, 3, 1), (17, 64, 1),
            (22, 1, 1), (23, 1, 1), (28, 50001, 4), (28, 0xFFFF3CAF, 4), (34, 0, 1), (34, 7, 1),
            (34, 255, 1), (35, 15, 1), (36, 0x10000000, 4), (40, 1, 1), (41, 1, 1), (42, 1, 1), (43, 1, 1),
            (44, 1000, 2), (46, 100, 2), (48, 4, 1), (48, 0, 1), (49, 1, 1), (50, 1, 2), (52, 1, 2),
            (54, 2, 1), (55, 1, 1), (79, 1, 1)],
        "coverage": [
            (16, 50001, 4), (22, 3, 2), (24, 3, 2), (28, 3, 1), (29, 8, 1), (31, 0, 1), (31, 1, 1),
            (31, 3, 1), (31, 17, 1), (31, 255, 1), (32, 0, 4), (32, 1940001, 4), (44, 6000001, 4)],
        "heartbeat": [
            (1, 16, 1), (2, 1, 1), (3, 1, 1), (4, 50001, 4), (28, 97, 2), (36, 0x1F, 1), (36, 0x7F, 1),
            (36, 0x80, 1), (42, ord("x"), 1), (51, ord("x"), 1)],
        "event": [
            (4, 0, 4), (8, 504, 2), (10, 0, 1), (11, 2, 1), (14, 2, 1), (14, 4, 1), (14, 255, 1), (15, 1, 1),
            (16, 0, 4), (16, 0x80007, 4), (16, 0x80000007, 4), (16, 0x3, 4), (22, 1000, 2), (24, 100, 2),
            (26, 0, 1), (26, 1, 1), (27, 1, 1), (28, 0x10000000, 4), (34, 1, 1), (35, 1, 1), (36, 0, 1),
            (60, 20, 1), (60, 40, 1), (48, 1, 1), (60, 4, 1), (38, 1, 1), (63, 1, 1)],
        "ack": [(0, 0, 4)],
    }

    def test_bad_values(self):
        for name, cases in self.BAD.items():
            for offset, value, width in cases:
                with self.subTest(name=name, offset=offset, value=value):
                    frame = patch(name, 28 + offset, value, width)
                    self.assertNotEqual(frame, GOLDEN[name])
                    self.assertStatus("value", cr.decode, frame, KEY)
                    # The tag is checked before the payload rules.
                    wrong_tag = frame[:-1] + bytes([frame[-1] ^ 1])
                    self.assertStatus("auth", cr.decode, wrong_tag, KEY)

    def test_a_spare_zero_entry_beyond_the_count_is_rejected(self):
        coverage = bytearray(GOLDEN["coverage"])
        coverage[28 + 31] = 1
        coverage[28 + 40:28 + 48] = bytes(8)
        event = bytearray(GOLDEN["event"])
        event[28 + 14] = 2
        event[28 + 16] = 0x3
        event[28 + 60:28 + 72] = bytes(12)
        for frame in (coverage, event):
            self.assertStatus("value", cr.decode, reseal(frame), KEY)

    def test_header_rules_that_need_authentication(self):
        for name, offset, value, width in [("observation", 8, 0, 4), ("ack", 8, 1, 1), ("ack", 12, 1, 1),
                                           ("ack", 23, 1, 1)]:
            with self.subTest(name=name, offset=offset):
                self.assertStatus("value", cr.decode, patch(name, offset, value, width), KEY)

    def test_header_errors(self):
        cases = [("magic", "observation", 0, 0x54, 1), ("magic", "observation", 1, 0x52, 1),
                 ("version", "observation", 2, 0, 1), ("version", "observation", 2, 2, 1),
                 ("type", "observation", 3, 0, 1), ("type", "observation", 3, 6, 1),
                 ("value", "observation", 26, 1, 1), ("value", "observation", 27, 1, 1),
                 ("value", "observation", 4, 0, 4)]
        for name, sizes in [("observation", [0, 79, 81, 65535]), ("coverage", [32, 33, 47, 168, 24]),
                            ("heartbeat", [51, 53]), ("event", [36, 37, 144, 24]), ("ack", [0, 7, 9])]:
            cases += [("length", name, 24, size, 2) for size in sizes]
        for status, name, offset, value, width in cases:
            with self.subTest(status=status, name=name, offset=offset, value=value):
                frame = patch(name, offset, value, width)
                self.assertStatus(status, cr.peek, frame)
                self.assertStatus(status, cr.decode, frame, KEY)

    def test_every_truncation_and_one_extra_byte(self):
        for name, frame in GOLDEN.items():
            for size in range(len(frame)):
                with self.subTest(name=name, size=size):
                    if size < 28:
                        self.assertStatus("truncated", cr.peek, frame[:size])
                        self.assertStatus("truncated", cr.decode, frame[:size], KEY)
                    else:
                        self.assertEqual(cr.peek(frame[:size])[1], len(frame))
                        self.assertStatus("length", cr.decode, frame[:size], KEY)
            self.assertStatus("length", cr.decode, frame + b"\0", KEY)

    def test_every_bit_flip_is_rejected(self):
        for name, frame in GOLDEN.items():
            for bit in range(8 * len(frame)):
                changed = bytearray(frame)
                changed[bit // 8] ^= 1 << (bit % 8)
                with self.assertRaises(cr.CellRecordError) as caught:
                    cr.decode(bytes(changed), KEY)
                if bit // 8 >= 28:
                    self.assertEqual(caught.exception.status, "auth", (name, bit))

    def test_wrong_key_and_types(self):
        other = KEY[:31] + bytes([KEY[31] ^ 0x80])
        for frame in GOLDEN.values():
            self.assertStatus("auth", cr.decode, frame, other)
        self.assertStatus("arg", cr.decode, None, KEY)
        self.assertStatus("arg", cr.peek, "CSF 00")
        self.assertEqual(cr.decode(bytearray(GOLDEN["ack"]), bytearray(KEY))[1], cr.Ack(3, 41))
        self.assertEqual(cr.decode(memoryview(GOLDEN["ack"]), KEY)[1], cr.Ack(3, 41))

    def test_random_buffers_are_never_accepted(self):
        rng = random.Random(0x1D2C3B4A)
        names = list(GOLDEN)
        for i in range(100000):
            if i % 2:
                golden = GOLDEN[names[(i // 2) % len(names)]]
                frame = golden[:8] + rng.randbytes(16) + golden[24:28] + rng.randbytes(len(golden) - 28)
            else:
                frame = rng.randbytes(rng.randrange(cr.FRAME_MAX + 9))
            try:
                cr.decode(frame, KEY)
            except cr.CellRecordError:
                continue
            self.fail("accepted " + frame.hex())

    def test_whatever_is_accepted_encodes_to_the_same_bytes(self):
        rng = random.Random(20261224)
        names = list(GOLDEN)
        accepted = rejected = 0
        for i in range(30000):
            frame = bytearray(GOLDEN[names[i % len(names)]])
            for _ in range(rng.randrange(1, 5)):
                at = rng.randrange(28, len(frame) - 16)
                frame[at] = rng.choice([rng.randrange(256), frame[at] ^ (1 << rng.randrange(8)),
                                        rng.randrange(5)])
            frame = reseal(frame)
            try:
                header, body = cr.decode(frame, KEY)
            except cr.CellRecordError as error:
                self.assertEqual(error.status, "value")
                rejected += 1
                continue
            accepted += 1
            self.assertEqual(cr.encode(header, body, KEY), frame)
        self.assertGreater(accepted, 300)
        self.assertGreater(rejected, 300)


class Lines(Base):
    def test_to_line(self):
        self.assertEqual(cr.to_line(bytes([0, 9, 10, 0xF0, 0xFF])), "CSF 00090af0ff\n")
        self.assertEqual(len(cr.to_line(bytes(204))), 413)
        for bad in [b"", bytes(205), None, "00"]:
            with self.subTest(bad=bad):
                self.assertStatus("arg", cr.to_line, bad)

    def test_from_line(self):
        for frame in list(GOLDEN.values()) + [b"\0", bytes(204)]:
            line = cr.to_line(frame)
            for form in [line, line[:-1], line[:-1] + "\r\n"]:
                self.assertEqual(cr.from_line(form), frame)

    def test_from_line_refuses_everything_else(self):
        for text in ["", "\n", "CSF \n", "CSF\n", "CSF 0\n", "CSF 0AB0\n", "CSF 0g\n", "CSF 00 11\n",
                     "CSF  0011\n", " CSF 00\n", "csf 00\n", "CSJ {}\n", "I (12) boot: CSF 00\n",
                     "CSF 00\n\n", "CSF 00\nCSF 00\n", "CSF " + "00" * 205 + "\n"]:
            with self.subTest(text=text):
                self.assertIsNone(cr.from_line(text))


if __name__ == "__main__":
    unittest.main()
