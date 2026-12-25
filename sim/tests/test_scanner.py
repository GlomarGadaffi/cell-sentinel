# SPDX-License-Identifier: AGPL-3.0-or-later
"""Scanner limits: docs/ARCHITECTURE.md section 5 and docs/research/scanner-reuse.md."""
import random
import unittest

from sim import scanner
from sim.city import Cell
from sim.tests.helpers import check_cov, check_obs
from sim.tests.helpers import public

CORR = 9600


class FixedReceiver:
    """Every cell at the level in `levels` (by uid), no fading, constant crystal."""
    noise_db = -70.0
    corr_ppb = CORR

    def __init__(self, levels=None, default=-30.0):
        self.levels = levels or {}
        self.default = default

    def power_db(self, cell, t_ms):
        return self.levels.get(cell.uid, self.default)

    def xtal_ppb(self, t_ms):
        return CORR

    def residual_hz(self, freq_khz):
        return 0.0


def cell(uid, freq_khz=1940000, pci=1, **kw):
    args = dict(uid=uid, rat="lte", freq_khz=freq_khz, pci=pci, layout=0, nprb=50, ports=2,
                plmns=((1, 1, 2),), tac=100, cell_id=uid + 1, sib_band=2)
    args.update(kw)
    return Cell(**args)


def make(rx=None, seed=1):
    return scanner.Scanner(rx or FixedReceiver(), random.Random(seed), capture_fail=0.0)


class Plan(unittest.TestCase):
    def test_us_slices_match_hand_count(self):
        # ARCHITECTURE.md 4.1: 15 discovery slices of 1453 points, 25 slow LTE slices of 2393 points.
        disc, slow = scanner.discovery_slices(), scanner.slow_slices()
        self.assertEqual(len(disc), 15)
        self.assertEqual(sum((hi - lo) // 100 + 1 for lo, hi in disc), 1453)
        self.assertEqual(len(slow), 25)
        self.assertEqual(sum((hi - lo) // 100 + 1 for lo, hi in slow), 2393)
        self.assertEqual(disc[0], (1930000, 1939900))
        self.assertEqual(disc[6], (1990000, 1995000))
        for lo, hi in disc + slow:
            self.assertLessEqual(hi - lo, 10000)
            self.assertFalse(lo <= 1915000 and hi >= 1840000)
            self.assertFalse(lo <= 2315000 and hi >= 2305000)


class Details(unittest.TestCase):
    def test_sib1_and_mib_only_where_allowed(self):
        for layout in (0, 1, 2, 3):
            for nprb in (6, 15, 25, 50, 75, 100):
                for ports in (1, 2, 4):
                    s = make()
                    c = cell(1, layout=layout, nprb=nprb, ports=ports)
                    seen_mib = seen_sib1 = False
                    for k in range(20):
                        obs, cov = s.scan_lte([c], [(1940000, 1940000)], 1000 * k, k)
                        check_cov(self, cov)
                        for o in obs:
                            check_obs(self, public(o))
                            seen_mib |= o["mib"]
                            seen_sib1 |= o["sib1"]
                    what = (layout, nprb, ports)
                    self.assertEqual(seen_mib, layout == 0, what)
                    self.assertEqual(seen_sib1, layout == 0 and nprb in (50, 75, 100) and ports != 1, what)

    def test_weak_cells(self):
        # A weak TDD cell is dropped; a weak FDD cell is kept only with a MIB.
        rx = FixedReceiver(default=-74.0)       # 4 dB under the noise floor
        s = make(rx)
        for k in range(200):
            obs, _ = s.scan_lte([cell(1, layout=2)], [(1940000, 1940000)], k, k)
            self.assertFalse([o for o in obs if o["weak"]])
            obs, _ = s.scan_lte([cell(2)], [(1940000, 1940000)], k, k)
            self.assertFalse([o for o in obs if o["weak"] and not o["mib"]])

    def test_inaudible_cell_is_never_reported(self):
        s = make(FixedReceiver(default=-90.0))
        for k in range(100):
            self.assertEqual(s.scan_lte([cell(1)], [(1940000, 1940000)], k, k)[0], [])

    def test_offset_relation(self):
        # scan.c:425: cfo_hz = (correction in force - ppb) * f_Hz * 1e-9.
        s = make()
        for k in range(20):
            obs, cov = s.scan_lte([cell(1, err_ppb=80.0)], [(1940000, 1940000)], k, k)
            self.assertEqual(cov["xtal_ppb"], CORR)
            for o in obs:
                if o["mib"]:
                    self.assertAlmostEqual(o["cfo_hz"], (CORR - o["xtal_ppb"]) * 1940000 * 1e-6, delta=2)
                    # the cell is 80 ppb high, so the correction that nulls it is 80 ppb below the board's
                    self.assertAlmostEqual(o["xtal_ppb"], CORR - 80, delta=400)


class Merge(unittest.TestCase):
    def count(self, cells, ranges, n=30):
        s = make()
        return {len(s.scan_lte(cells, ranges, k, k)[0]) for k in range(n)}

    def test_same_pci_same_frequency_is_one_cell(self):
        a = cell(1, pci=7, cell_id=11)
        b = cell(2, pci=7, cell_id=22, tac=999)
        self.assertEqual(self.count([a, b], [(1940000, 1940000)]), {1})

    def test_same_pci_within_300_khz_is_one_cell(self):
        cells = [cell(1, 1940000, 7), cell(2, 1940300, 7)]
        self.assertEqual(self.count(cells, [(1939000, 1941000)]), {1})

    def test_same_pci_400_khz_apart_is_two_cells(self):
        cells = [cell(1, 1940000, 7), cell(2, 1940400, 7)]
        self.assertEqual(self.count(cells, [(1939000, 1941000)]), {2})

    def test_at_most_six_cells_per_point(self):
        cells = [cell(i, pci=i) for i in range(1, 25)]
        self.assertLessEqual(max(self.count(cells, [(1940000, 1940000)])), 6)

    def test_thirty_two_cells_per_call(self):
        cells = [cell(i, 1930000 + 200 * i, i) for i in range(1, 41)]
        obs, cov = make().scan_lte(cells, [(1930000, 1939900)], 5, 1)
        self.assertEqual(len(obs), 32)
        self.assertEqual(cov["cells"], 32)
        self.assertTrue(cov["table_full"])
        self.assertTrue(cov["stopped_early"])
        self.assertLess(cov["points"], 100)

    def test_full_table_stops_at_the_next_point(self):
        # scan.c, scan_stop: checked before each point, so a table filled by the 32nd cell ends the scan there.
        cells = [cell(i, 1930000 + 200 * (i - 1), i) for i in range(1, 33)]
        obs, cov = make().scan_lte(cells, [(1930000, 1939900), (1940000, 1949900)], 5, 1)
        self.assertEqual(len(obs), 32)
        self.assertTrue(cov["table_full"] and cov["stopped_early"])
        self.assertEqual(cov["points"], 63)        # 1930.0 to 1936.2 MHz


class Nr(unittest.TestCase):
    def nr(self, uid, freq_khz, pci, **kw):
        return cell(uid, freq_khz, pci, rat="nr", plmns=(), tac=0, cell_id=0, sib_band=0, nprb=0, ports=0,
                    nr_scs_khz=15, nr_kssb=6, nr_coreset0=2, nr_ss0=1, nr_beams=4, **kw)

    def test_nr_has_no_identity(self):
        s = make(FixedReceiver(default=-50.0))
        c = self.nr(1, 1936250, 900)
        seen = 0
        for k in range(20):
            obs, cov = s.scan_nr([c], 25, k, k)
            check_cov(self, cov)
            self.assertEqual(cov["ranges"], [[1930000, 1995000]])
            for o in obs:
                check_obs(self, public(o))
                seen += o["mib"]
        self.assertGreater(seen, 10)

    def test_nr_merges_same_pci_within_300_khz(self):
        s = make(FixedReceiver(default=-50.0))      # too weak for a 48 MHz image
        cells = [self.nr(1, 1936250, 9), self.nr(2, 1936450, 9)]
        for k in range(20):
            self.assertLessEqual(len(s.scan_nr(cells, 25, k, k)[0]), 1)


if __name__ == "__main__":
    unittest.main()
