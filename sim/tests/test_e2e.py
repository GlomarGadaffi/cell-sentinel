# SPDX-License-Identifier: AGPL-3.0-or-later
"""The whole chain: records -> tools/cell_record.py -> the C rule engine -> collector.

Needs the built replay tool; CS_REPLAY names it. Without CS_REPLAY these tests are skipped, and they say so.

The expected reasons, scores and incident counts below are worked out by hand from docs/ARCHITECTURE.md,
section 8. All identities are made up.
"""
import json
import os
import pathlib
import re
import subprocess
import sys
import tempfile
import threading
import unittest
import urllib.request

from collector.keys import NodeKey
from collector.web import WebServer
from sim import e2e, score

REPLAY = os.environ.get("CS_REPLAY", "")
ROOT = pathlib.Path(__file__).resolve().parents[2]
NODE = 7
STEP_MS = 30000
LEARN_MS = 3600000
SCANS = 140                     # 120 while learning, 20 after
NEW_FROM = 125                  # first scan that hears the new cell
RANGES = [[1940000, 1940000], [2120000, 2120000]]


def obs(k, freq, pci, cell_id, tac, signal, step_ms):
    return {"t": "obs", "ms": k * step_ms, "scan_id": k + 1, "rat": "lte", "freq_khz": freq, "pci": pci,
            "layout": 0, "mib": True, "sib1": True, "precise": False, "barred": False, "weak": False,
            "sib1_no_mem": False, "nprb": 50, "ports": 2, "rx_gain": 40, "sib_band": 2, "signal_cdb": signal,
            "snr_cdb": 1000, "cfo_hz": 0, "xtal_ppb": 0, "tac": tac, "cell_id": cell_id, "plmns": [[1, 1, 2]],
            "nr_scs_khz": 0, "nr_kssb": 0, "nr_coreset0": 0, "nr_ss0": 0, "nr_ssb": 0}


def stream(scans=SCANS, new_from=NEW_FROM, step_ms=STEP_MS):
    """Two cells, one scan every step_ms; from scan new_from a third one: same PLMN and frequency as the first,
    a TAC of its own and 21 dB above the median (-4100) of the learned cells."""
    records = []
    for k in range(scans):
        seen = [obs(k, 1940000, 1, 256, 100, -4000, step_ms), obs(k, 2120000, 2, 257, 100, -4200, step_ms)]
        if k >= new_from:
            seen.append(obs(k, 1940000, 7, 9000, 999, -2000, step_ms))
        records.extend(seen)
        records.append({"t": "cov", "ms": k * step_ms, "scan_id": k + 1, "rat": "lte", "ranges": RANGES,
                        "start_ms": max(k * step_ms - 1000, 0), "duration_ms": 1000, "points": 2,
                        "not_tunable": 0, "no_capture": 0, "cells": len(seen), "xtal_ppb": 0, "rx_gain": 40,
                        "stopped_early": False, "table_full": False, "xtal_known": True})
    return records


@unittest.skipUnless(REPLAY, "CS_REPLAY is not set: the chain through the C rule engine is NOT tested")
class Chain(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tool = pathlib.Path(REPLAY).resolve()
        if not cls.tool.is_file():
            raise AssertionError(f"CS_REPLAY names no file: {cls.tool}")
        cls.codec = score.load_codec()

    def replay(self, records, node=NODE):
        """The sealed event frames of the C tool."""
        with tempfile.TemporaryDirectory() as work:
            frames = score.frames_from_records(self.codec, records, node, score.KEY)
            out = score.run_replay(self.tool, frames, score.KEY, LEARN_MS, False, pathlib.Path(work))
        return e2e.split_frames(self.codec, out)

    def node_stream(self):
        """What a node would send: observations, coverage, a heartbeat and the C tool's events, sealed again with
        one sequence counter, each event after the record that raised it (firmware/sentinel/main/sn_out.c)."""
        codec = self.codec
        records = stream()
        items = []
        for _, frame in e2e.split_frames(codec, score.frames_from_records(codec, records, NODE, score.KEY)):
            header, body = codec.decode(frame, score.KEY)
            items.append((header.uptime_ms, 0, header.type, body))
        for _, frame in self.replay(records):
            header, body = codec.decode(frame, score.KEY)
            items.append((header.uptime_ms, 1, header.type, body))
        beat = codec.Heartbeat(reset_reason=1, flags=0, xtal_ppb=0, free_heap=100000, min_free_stack=2048,
                               ring_dropped=0, scans=SCANS, capture_failures=0, rules_cells=3,
                               rules_cells_max=128, events_dropped=0, fw_build="test")
        items.append(((SCANS - 1) * STEP_MS, 2, codec.HEARTBEAT, beat))
        items.sort(key=lambda i: (i[0], i[1]))
        return [codec.encode(codec.Header(type=kind, node_id=NODE, boot_id=1, seq=seq, uptime_ms=ms), body,
                             score.KEY) for seq, (ms, _, kind, body) in enumerate(items)]

    def test_the_c_engine_reports_the_new_cell_once_with_the_reasons_of_section_8(self):
        events = [e for _, f in self.replay(stream()) for e in score.events_from_frames(self.codec, f, score.KEY)]
        self.assertEqual(len(events), 1, events)
        event = events[0]
        # Second sighting of the new cell (new_confirm 2); NEW_CELL 2 + NEW_TAC 2 + STRONG_NEW 2.
        self.assertEqual((event["ms"], event["pci"], event["freq_khz"]), ((NEW_FROM + 1) * STEP_MS, 7, 1940000))
        self.assertEqual((event["reasons"], event["score"], event["unusual"]), ([1, 3, 4], 6, True))

    def test_sealed_events_become_one_incident_and_a_replay_adds_nothing(self):
        frames = self.replay(stream())
        with e2e.Collector(self.codec, [NODE]) as collector:
            for header, frame in frames + frames:
                collector.send(header, frame)
            self.assertEqual(collector.store.count("events"), len(frames))
            incidents = collector.incidents()
        self.assertEqual(len(incidents), 1)
        self.assertEqual([e["reasons"] for e in incidents[0]["events"]], [[1, 3, 4]])
        self.assertEqual(incidents[0]["nodes"], [NODE])

    def test_a_cell_that_stays_is_one_incident_however_often_the_node_repeats_it(self):
        # One scan every 7 minutes for 3 days. The node repeats the event at the first sighting after its 24 h
        # cooldown, which is 206 scans (24 h 2 min) later: scans 16, 222 and 428.
        step = 420000
        frames = self.replay(stream(scans=617, new_from=15, step_ms=step))
        self.assertEqual([h.uptime_ms // step for h, _ in frames], [16, 222, 428])
        with e2e.Collector(self.codec, [NODE]) as collector:
            for header, frame in frames:
                collector.send(header, frame)
            self.assertEqual(len(collector.incidents()), 1)

    def test_a_node_stream_through_the_forwarder_reaches_the_dashboard(self):
        codec = self.codec
        frames = self.node_stream()
        lines = "boot noise\n" + "".join(codec.to_line(f) for f in frames)
        with tempfile.TemporaryDirectory() as work, e2e.Collector(codec, [NODE]) as collector:
            keys = pathlib.Path(work) / "keys.json"
            keys.write_text(json.dumps({"nodes": [{"node_id": NODE, "name": "bench", "key_hex": score.KEY.hex()}]}),
                            encoding="utf-8")
            collector.now_ms = e2e.BASE_MS + SCANS * STEP_MS
            host, port = collector.server.address
            args = [sys.executable, "-m", "collector.forward", "--to", f"{host}:{port}", "--keys", str(keys)]
            for _ in range(2):          # the second run is a replay of the first
                done = subprocess.run(args, cwd=ROOT, input=lines, capture_output=True, text=True, timeout=300)
                self.assertEqual(done.returncode, 0, done.stderr)
                self.assertIn(f"acknowledged {len(frames)}, unsent 0, bad 0", done.stderr)
            self.assertEqual(collector.store.count("records"), len(frames))
            self.assertEqual(collector.store.count("incidents"), 1)
            web = WebServer(("127.0.0.1", 0), collector.store,
                            {NODE: NodeKey(NODE, "bench", score.KEY)}, collector.counters)
            web.start()
            try:
                opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

                def page(path):
                    with opener.open(f"http://{web.authority}{path}", timeout=30) as r:
                        return r.read().decode("utf-8")

                overview, detail = page("/"), page("/incident/1")
            finally:
                web.stop()
        self.assertIn("Incident 1", overview)
        self.assertNotIn("Incident 2", overview)
        for words in ("New cell", "TAC not seen before for this PLMN", "Strong new cell",
                      "tracking area replanning", "001-01"):
            self.assertIn(words, detail)
        self.assertIsNone(re.search("IMSI catcher detected", overview + detail, re.IGNORECASE))

    def test_a_simulated_rogue_is_detected_and_both_incident_groupings_agree(self):
        # Seed 1 is a tuning seed. Short run: 6 h learning, 1 day, 2 nodes.
        opts = {"replay": str(self.tool), "pass_s": 600, "learn_h": 6.0, "days": 1.0, "nodes": 2,
                "freq_check": False}
        result = e2e.run_one(("strong_unknown", 1, opts))
        rogue = [c for c in result["changes"] if c["rogue"]]
        self.assertEqual(len(rogue), 1)
        self.assertTrue(rogue[0]["audible_nodes"])
        self.assertTrue(rogue[0]["detected"])
        self.assertIn(4, rogue[0]["reasons"])       # STRONG_NEW: at least 8 dB above the strongest real cell
        self.assertGreaterEqual(result["counts"]["rogue"], 1)
        self.assertEqual(result["counts"], result["sim_score_counts"])


class Figures(unittest.TestCase):
    """sim.e2e's own arithmetic, on a hand-made result; no C tool needed."""

    def test_incidents_are_classed_by_the_changes_their_events_match(self):
        change = {"id": "r", "rogue": True, "rat": "lte", "freq_khz": 1940000, "pci": 7, "on_ms": 1000,
                  "off_ms": 9000, "audible_nodes": [1]}
        truth = {"duration_ms": 9000, "changes": [change]}

        def incident(pci, ms, node=1):
            return {"many": False, "nodes": [node],
                    "events": [{"ms": ms, "node": node, "rat": "lte", "freq_khz": 1940100, "pci": pci,
                                "reasons": [1]}]}

        heard = {1: [("lte", 8, 1940000)], 2: []}
        got = e2e.classify(truth, [incident(7, 2000), incident(7, 500), incident(8, 2000), incident(7, 2000, 2)],
                           heard)
        self.assertEqual([i["class"] for i in got], ["rogue", "false", "false", "false"])
        self.assertEqual([i["first_cell_heard_while_learning"] for i in got], [False, False, True, False])

    def test_the_control_that_can_fail_counts_any_unusual_event_of_an_audible_node_in_the_window(self):
        rogue = {"id": "r", "rogue": True, "kind": "odd_tac", "rat": "lte", "freq_khz": 1940000, "pci": 7,
                 "on_ms": 1000, "off_ms": 9000, "audible_nodes": []}

        def result(scenario, seed, changes, unusual):
            return {"scenario": scenario, "seed": seed, "nodes": [1], "node_weeks": 1.0, "observations": 1,
                    "events": 0,
                    "changes": [dict(c, audible_nodes=[1], detected=True, delay_ms=1, reasons=[1])
                                for c in changes],
                    "truth_changes": changes, "duration_ms": 10 ** 9, "incidents": [],
                    "counts": {"false": 0, "benign": 0, "rogue": 0},
                    "sim_score_counts": {"false": 0, "benign": 0, "rogue": 0}, "unusual": unusual}

        def event(node, ms):        # on a cell that is not the rogue's
            return {"node": node, "ms": ms, "rat": "lte", "freq_khz": 2120000, "pci": 99, "reasons": [1]}

        table = e2e.aggregate([
            result("stable", 1, [], [event(1, 5000)]),
            result("stable", 2, [], [event(2, 5000), event(1, 500)]),   # not audible; before the window
            result("odd_tac", 1, [rogue], []), result("odd_tac", 2, [rogue], [])])["scenarios"]["odd_tac"]
        self.assertEqual((table["control_compared"], table["control_matches"]), (2, 0))
        self.assertEqual(table["control_any_cell_matches"], 1)

    def test_false_incidents_are_also_counted_per_node(self):
        def result(seed, per_incident_nodes):
            return {"scenario": "outage", "seed": seed, "nodes": [1, 2, 3], "node_weeks": 3.0, "observations": 1,
                    "events": 0, "changes": [], "truth_changes": [], "duration_ms": 1,
                    "incidents": [{"class": "false", "many": False, "nodes": n, "first_reasons": [1],
                                   "first_cell_heard_while_learning": False} for n in per_incident_nodes]
                    + [{"class": "benign", "many": False, "nodes": [1], "first_reasons": [1],
                        "first_cell_heard_while_learning": False}],
                    "counts": {"false": len(per_incident_nodes), "benign": 1, "rogue": 0},
                    "sim_score_counts": {"false": len(per_incident_nodes), "benign": 1, "rogue": 0}, "unusual": []}

        table = e2e.aggregate([result(1, [[1], [1], [1], [1, 2]]), result(2, [[1]])])
        for row in (table["scenarios"]["outage"], table["benign_pooled"]):
            # five of the incidents include node 1, in two node-weeks of node 1; four of them in one week
            self.assertEqual(row["false_on_target_node"], 5)
            self.assertAlmostEqual(row["false_on_target_node_per_node_week"], 2.5)
            self.assertEqual(row["false_worst_node_week"], 4.0)
            self.assertAlmostEqual(row["false_per_node_week"], 5 / 6)

    def test_seed_lists(self):
        self.assertEqual(e2e.parse_seeds("1-3,7"), [1, 2, 3, 7])
        self.assertRaises(ValueError, e2e.parse_seeds, "")


if __name__ == "__main__":
    unittest.main()
