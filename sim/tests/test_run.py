# SPDX-License-Identifier: AGPL-3.0-or-later
"""Determinism, scenario list and record form: docs/ARCHITECTURE.md section 6.6."""
import importlib.util
import io
import json
import pathlib
import shutil
import tempfile
import unittest
from contextlib import redirect_stdout

from sim import run
from sim.city import City
from sim.tests.helpers import check_stream

BENIGN = ("stable", "new_small_cell", "replanning", "outage", "event_cell", "node_moved")
ROGUE = ("clone_identity", "strong_unknown", "odd_tac", "drive_by", "cautious_copy", "drive_by_unwatched",
         "drive_by_short", "drive_by_unwatched_short")
SHORT = dict(pass_s=600, learn_h=2.0, days=0.5)
CHANGE_KEYS = {"id", "kind", "rogue", "rat", "freq_khz", "pci", "on_ms", "off_ms", "audible_nodes"}
ROOT = pathlib.Path(__file__).resolve().parents[2]


class Runs(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.runs = {name: run.simulate(name, seed=5, **SHORT) for name in BENIGN + ROGUE}

    def test_scenario_names(self):
        self.assertEqual(sorted(run.SCENARIOS), sorted(BENIGN + ROGUE))

    def test_streams_are_well_formed(self):
        for name, (streams, _) in self.runs.items():
            with self.subTest(name):
                self.assertTrue(streams)
                for records in streams.values():
                    self.assertGreater(len(records), 100)
                    check_stream(self, records)

    def test_no_ground_truth_keys_in_records(self):
        for streams, truth in self.runs.values():
            for records in streams.values():
                self.assertFalse([k for r in records for k in r if k.startswith("_")])
            self.assertFalse([k for c in truth["changes"] for k in c if k.startswith("_")])

    def test_truth(self):
        for name, (streams, truth) in self.runs.items():
            with self.subTest(name):
                self.assertEqual(truth["scenario"], name)
                self.assertEqual(truth["seed"], 5)
                self.assertEqual(truth["learn_ms"], 2 * 3600000)
                self.assertEqual(truth["duration_ms"], 12 * 3600000)
                self.assertEqual(sorted(truth["nodes"]), sorted(streams))
                if name == "stable":
                    self.assertEqual(truth["changes"], [])
                    continue
                self.assertTrue(truth["changes"])
                for c in truth["changes"]:
                    self.assertTrue(CHANGE_KEYS <= set(c))
                    self.assertIs(c["rogue"], name in ROGUE)
                    self.assertGreater(c["on_ms"], truth["learn_ms"])
                    self.assertGreater(c["off_ms"], c["on_ms"])
                    self.assertLessEqual(c["off_ms"], truth["duration_ms"])

    def test_rogue_is_heard_and_present_in_a_stream(self):
        # Two minutes on a frequency nobody watches is often over before a discovery round reaches it.
        for name in [n for n in ROGUE if n != "drive_by_unwatched_short"]:
            with self.subTest(name):
                streams, truth = self.runs[name]
                c = truth["changes"][0]
                self.assertTrue(c["audible_nodes"])
                for node in c["audible_nodes"]:
                    self.assertTrue([r for r in streams[node] if r["t"] == "obs" and r["rat"] == c["rat"]
                                     and r["freq_khz"] == c["freq_khz"] and r["pci"] == c["pci"]
                                     and c["on_ms"] <= r["ms"] <= c["off_ms"] + 60000])

    def test_drive_by_lasts_ten_minutes(self):
        c = self.runs["drive_by"][1]["changes"][0]
        self.assertEqual(c["off_ms"] - c["on_ms"], 600000)

    def test_drive_by_variants(self):
        for name, minutes, watched in (("drive_by", 10, True), ("drive_by_unwatched", 10, False),
                                       ("drive_by_short", 2, True), ("drive_by_unwatched_short", 2, False)):
            with self.subTest(name):
                streams, truth = self.runs[name]
                c = truth["changes"][0]
                self.assertEqual(c["off_ms"] - c["on_ms"], minutes * 60000)
                before = [r for s in streams.values() for r in s if r["t"] == "obs" and r["rat"] == "lte"
                          and r["ms"] < c["on_ms"] and abs(r["freq_khz"] - c["freq_khz"]) <= 300]
                self.assertEqual(bool(before), watched, "a node watches the frequencies it has heard a cell on")

    def test_the_discovery_rotation_meets_a_change_at_any_phase(self):
        """A real node's rotation is not aligned with a transmitter's switch-on time."""
        firsts = set()
        for seed in range(1, 9):
            city = City(seed, 1)
            node = run.NodeRun(seed, city, city.nodes[0])
            at = []
            real_cycle = node.cycle

            def cycle(t_ms, at=at, node=node, real_cycle=real_cycle):
                at.append(node.next_slice)
                real_cycle(t_ms)

            node.cycle = cycle
            node.run(2 * run.H, 600000, [(run.H, run.H + run.CYCLE_MS)])
            firsts.add(at[0])
        self.assertGreater(len(firsts), 3, firsts)

    def test_a_change_can_meet_a_slow_sweep_under_way(self):
        """A sweep is 25 LTE slices and 4 NR bands at one per 30 s cycle, every 45 min: a node is in one for
        870 s of 2700 s, about one time in three."""
        under_way = 0
        for seed in range(1, 31):
            city = City(seed, 1)
            node = run.NodeRun(seed, city, city.nodes[0])
            at = []
            real_cycle = node.cycle

            def cycle(t_ms, at=at, node=node, real_cycle=real_cycle):
                at.append(bool(node.slow_queue))
                real_cycle(t_ms)

            node.cycle = cycle
            node.run(2 * run.H, 600000, [(run.H, run.H + run.CYCLE_MS)])
            under_way += at[0]
        self.assertTrue(3 <= under_way <= 20, under_way)

    def test_cautious_copy_copies_a_real_cell(self):
        streams, truth = self.runs["cautious_copy"]
        c = truth["changes"][0]
        key = (c["rat"], c["freq_khz"], c["pci"])
        before = [r for s in streams.values() for r in s if r["t"] == "obs" and r["ms"] < c["on_ms"]
                  and (r["rat"], r["freq_khz"], r["pci"]) == key]
        self.assertTrue(before, "the copied key exists before the rogue is on")

    def test_clone_identity_reuses_a_real_identity_on_another_key(self):
        streams, truth = self.runs["clone_identity"]
        c = truth["changes"][0]
        obs = [r for s in streams.values() for r in s if r["t"] == "obs" and r["sib1"]]
        mine = [r for r in obs if (r["freq_khz"], r["pci"]) == (c["freq_khz"], c["pci"])]
        self.assertTrue(mine)
        ident = (mine[0]["plmns"][0], mine[0]["cell_id"])
        others = [r for r in obs if (r["plmns"][0], r["cell_id"]) == ident
                  and (r["freq_khz"], r["pci"]) != (c["freq_khz"], c["pci"])]
        self.assertTrue(others)

    def test_missing_details_and_missed_detections_happen(self):
        obs = [r for s in self.runs["stable"][0].values() for r in s if r["t"] == "obs"]
        self.assertTrue([o for o in obs if o["rat"] == "lte" and not o["mib"]])
        self.assertTrue([o for o in obs if o["mib"] and o["ports"] == 2 and o["nprb"] == 50 and not o["sib1"]])
        self.assertTrue([o for o in obs if o["rat"] == "nr"])
        # crystal drift: the correction measured on one cell moves over time
        by_key = {}
        for o in self.runs["stable"][0][1]:
            if o["t"] == "obs" and o["precise"]:
                by_key.setdefault((o["freq_khz"], o["pci"]), []).append(o["xtal_ppb"])
        values = max(by_key.values(), key=len)
        self.assertGreater(max(values) - min(values), 50)


class Determinism(unittest.TestCase):
    def test_same_seed_same_bytes_other_seed_differs(self):
        tmp = pathlib.Path(tempfile.mkdtemp())
        try:
            args = ["--scenario", "odd_tac", "--pass-s", "600", "--learn-h", "1", "--days", "0.2"]
            for sub, seed in (("a", "3"), ("b", "3"), ("c", "4")):
                with redirect_stdout(io.StringIO()):
                    self.assertEqual(run.main(args + ["--seed", seed, "--out", str(tmp / sub)]), 0)
            names = sorted(p.name for p in (tmp / "a").iterdir())
            self.assertIn("truth.json", names)
            self.assertIn("node1.jsonl", names)
            for n in names:
                self.assertEqual((tmp / "a" / n).read_bytes(), (tmp / "b" / n).read_bytes(), n)
            self.assertNotEqual((tmp / "a" / "node1.jsonl").read_bytes(), (tmp / "c" / "node1.jsonl").read_bytes())
            truth = json.loads((tmp / "a" / "truth.json").read_text(encoding="utf-8"))
            self.assertEqual(truth["seed"], 3)
        finally:
            shutil.rmtree(tmp)

    def test_unknown_scenario_fails(self):
        with self.assertRaises(ValueError):
            run.simulate("nothing", seed=1, **SHORT)


@unittest.skipUnless((ROOT / "tools" / "cell_record.py").exists(), "tools/cell_record.py not present")
class Codec(unittest.TestCase):
    def test_every_record_encodes(self):
        """tools/cell_record.py enforces the strict rules independently of the simulator."""
        from sim import score
        codec = score.load_codec()
        streams, _ = run.simulate("strong_unknown", seed=9, pass_s=600, learn_h=1.0, days=0.2)
        for node, records in streams.items():
            try:
                data = score.frames_from_records(codec, records, node, bytes(range(32)))
            except NotImplementedError:
                self.skipTest("tools/cell_record.py is still a stub")
            off = count = 0
            while off < len(data):
                _, n = codec.peek(data[off:off + codec.FRAME_MAX])
                codec.decode(data[off:off + n], bytes(range(32)))
                off += n
                count += 1
            self.assertEqual(count, len(records))


if __name__ == "__main__":
    unittest.main()
