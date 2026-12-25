# SPDX-License-Identifier: AGPL-3.0-or-later
"""Incident grouping: docs/ARCHITECTURE.md section 6.5. Report contents: section 6.6."""
import io
import json
import pathlib
import shutil
import tempfile
import unittest
from contextlib import redirect_stderr
from unittest import mock

from sim import run, score

H = 3600000
MIN = 60000


def ev(ms, node=1, pci=1, freq=1940000, rat="lte", reasons=(1,)):
    return {"ms": ms, "node": node, "rat": rat, "freq_khz": freq, "pci": pci, "unusual": True,
            "reasons": list(reasons)}


def change(cid="c1", pci=1, freq=1940000, on=10 * H, off=200 * H, rogue=True, nodes=(1,)):
    return {"id": cid, "kind": "x", "rogue": rogue, "rat": "lte", "freq_khz": freq, "pci": pci,
            "on_ms": on, "off_ms": off, "audible_nodes": list(nodes)}


class Incidents(unittest.TestCase):
    def test_same_cell_within_the_window_is_one(self):
        inc = score.form_incidents([ev(0), ev(23 * H, node=2, freq=1940300, reasons=(2,))])
        self.assertEqual(len(inc), 1)
        self.assertEqual(inc[0]["nodes"], [1, 2])
        self.assertEqual(inc[0]["reasons"], [1, 2])
        self.assertEqual(inc[0]["first_ms"], 0)

    def test_apart_in_time_frequency_pci_or_rat(self):
        self.assertEqual(len(score.form_incidents([ev(0), ev(48 * H + 1)])), 2)
        self.assertEqual(len(score.form_incidents([ev(0), ev(48 * H)])), 1)
        self.assertEqual(len(score.form_incidents([ev(0), ev(1, freq=1940400)])), 2)
        self.assertEqual(len(score.form_incidents([ev(0), ev(1, pci=2)])), 2)
        self.assertEqual(len(score.form_incidents([ev(0), ev(1, rat="nr")])), 2)

    def test_events_not_unusual_are_ignored(self):
        e = ev(0)
        e["unusual"] = False
        self.assertEqual(score.form_incidents([e]), [])

    def test_five_cells_of_one_node_in_ten_minutes_are_one(self):
        inc = score.form_incidents([ev(i * MIN, pci=i) for i in range(1, 6)])
        self.assertEqual(len(inc), 1)
        self.assertTrue(inc[0]["many"])
        self.assertEqual(len(inc[0]["cells"]), 5)

    def test_the_group_takes_further_cells_that_follow_within_ten_minutes(self):
        # collector/store.py, _many_incident: any event of that node within 10 min of one already in the group.
        events = [ev(i * MIN, pci=i) for i in range(1, 6)] + [ev(13 * MIN, pci=6), ev(30 * MIN, pci=7)]
        inc = score.form_incidents(events)
        self.assertEqual([len(n["cells"]) for n in inc], [6, 1])

    def test_four_cells_or_two_nodes_are_not_grouped(self):
        self.assertEqual(len(score.form_incidents([ev(i * MIN, pci=i) for i in range(1, 5)])), 4)
        events = [ev(i * MIN, pci=i, node=1 + i % 2) for i in range(1, 7)]
        self.assertEqual(len(score.form_incidents(events)), 6)
        self.assertEqual(len(score.form_incidents([ev(i * 3 * MIN, pci=i) for i in range(1, 6)])), 5)


class Report(unittest.TestCase):
    truth = {"scenario": "x", "seed": 1, "learn_ms": 24 * H, "duration_ms": 192 * H, "nodes": [1, 2],
             "changes": [change(on=30 * H), change("c2", pci=50, on=40 * H, off=50 * H, rogue=False)]}

    def test_detection_delay_false_and_node_weeks(self):
        events = [ev(29 * H, pci=1),                  # before the change is on: false
                  ev(80 * H, pci=1),                  # detects c1, 50 h after it came on
                  ev(100 * H, pci=77, node=2)]        # matches nothing: false
        rep = score.make_report(self.truth, events)
        c1, c2 = rep["changes"]
        self.assertEqual((c1["id"], c1["detected"], c1["delay_ms"]), ("c1", True, 50 * H))
        self.assertEqual((c2["id"], c2["detected"], c2["delay_ms"]), ("c2", False, None))
        self.assertEqual(rep["false_incidents"], 2)
        # two nodes, 168 h monitored after learning = 2 node-weeks; 192 h simulated each
        self.assertAlmostEqual(rep["node_weeks_monitored"], 2.0)
        self.assertAlmostEqual(rep["node_weeks_simulated"], 2 * 192 / 168)
        self.assertAlmostEqual(rep["false_per_node_week"], 1.0)

    def test_benign_change_incidents_are_counted_apart(self):
        rep = score.make_report(self.truth, [ev(41 * H, pci=50)])
        self.assertEqual(rep["false_incidents"], 0)
        self.assertEqual(rep["benign_incidents"], 1)
        self.assertEqual(rep["rogue_incidents"], 0)

    def test_change_the_node_cannot_hear_does_not_match(self):
        rep = score.make_report(self.truth, [ev(60 * H, node=2)])
        self.assertFalse(rep["changes"][0]["detected"])
        self.assertEqual(rep["false_incidents"], 1)


class WholeDirectory(unittest.TestCase):
    """score_dir with a stand-in for the replay tool: it reports the changed cell once, 1 ms after it is heard."""

    def test_frames_in_events_out(self):
        codec = score.load_codec()
        streams, truth = run.simulate("strong_unknown", seed=2, pass_s=600, learn_h=1.0, days=0.2, nodes=2)
        change = truth["changes"][0]
        key_of = (score.RAT_CODE[change["rat"]], change["freq_khz"], change["pci"])

        def stand_in(tool, frames, key, learn_ms, freq_check, work):
            self.assertEqual(learn_ms, truth["learn_ms"])
            off = last = 0
            out = []
            while off < len(frames):
                _, length = codec.peek(frames[off:off + codec.FRAME_MAX])
                header, body = codec.decode(frames[off:off + length], key)
                off += length
                self.assertGreaterEqual(header.uptime_ms, last)
                last = header.uptime_ms
                if (not out and header.type == codec.OBSERVATION and header.uptime_ms >= change["on_ms"]
                        and (body.rat, body.freq_khz, body.pci) == key_of):
                    reason = score._make(codec.Reason, code=1, points=2, observed=0, expected=0)
                    event = score._make(codec.Event, scan_id=body.scan_id, freq_khz=body.freq_khz, pci=body.pci,
                                        rat=body.rat, flags=score.EVT_UNUSUAL, score=2, nreasons=1, reason_mask=1,
                                        tac=0, plmn=score._make(codec.Plmn, mcc=0, mnc=0, mnc_digits=0), cell_id=0,
                                        signal_cdb=body.signal_cdb, reasons=[reason])
                    head = score._make(codec.Header, type=codec.EVENT, node_id=header.node_id, boot_id=1,
                                       seq=len(out), uptime_ms=header.uptime_ms + 1)
                    out.append(codec.encode(head, event, key))
            return b"".join(out)

        tmp = pathlib.Path(tempfile.mkdtemp())
        try:
            run.write(tmp, streams, truth)
            with mock.patch.object(score, "run_replay", stand_in):
                report = score.score_dir(tmp, "unused", codec=codec)
        finally:
            shutil.rmtree(tmp)
        self.assertTrue(report["changes"][0]["detected"])
        self.assertGreaterEqual(report["changes"][0]["delay_ms"], 1)
        self.assertEqual(report["rogue_incidents"], 1)
        self.assertEqual(report["false_incidents"], 0)
        self.assertGreater(report["observations_per_node_week"], 0)
        json.dumps(report)

    def test_missing_tool_is_a_failure_not_a_crash(self):
        tmp = pathlib.Path(tempfile.mkdtemp())
        try:
            run.write(tmp, *run.simulate("stable", seed=2, pass_s=600, learn_h=1.0, days=0.2, nodes=1))
            with redirect_stderr(io.StringIO()):
                self.assertEqual(score.main([str(tmp), "--replay", str(tmp / "no_such_tool.exe")]), 1)
        finally:
            shutil.rmtree(tmp)


if __name__ == "__main__":
    unittest.main()
