# SPDX-License-Identifier: AGPL-3.0-or-later
"""Grouping and retention, from docs/ARCHITECTURE.md section 6.5."""
import sqlite3
import unittest

from collector.store import Limits, Store

from .support import DAY, HOUR, Clock, event, frame, header, heartbeat, observation, plmn, temp_dir

MIN = 60 * 1000


class Base(unittest.TestCase):
    limits = Limits()

    def setUp(self):
        self.clock = Clock()
        self.path = temp_dir(self) / "c.db"
        self.store = Store(self.path, limits=self.limits, clock=self.clock)
        self.addCleanup(self.store.close)
        self.seq = {}
        self.start = self.clock.ms

    def put(self, rtype, body, node=7, at=None):
        """Deliver one record with no delay, node uptime following the collector clock."""
        if at is not None:
            self.clock.ms = self.start + at
        seq = self.seq.get(node, 0)
        self.seq[node] = seq + 1
        hdr = header(rtype, node=node, seq=seq, uptime=1000 + self.clock.ms - self.start)
        return self.store.ingest(hdr, body, frame(hdr, body))

    def ev(self, node=7, at=None, **kw):
        return self.put(4, event(**kw), node=node, at=at)

    def incidents(self):
        return self.store.incidents()


class Grouping(Base):
    def test_same_cell_two_nodes_is_one_incident(self):
        self.ev(node=7, at=0)
        self.ev(node=8, at=HOUR, freq=2_140_300, reasons=((5, 4, 2, 1),))
        [inc] = self.incidents()
        self.assertEqual(inc["nodes"], [7, 8])
        self.assertEqual(inc["reason_mask"], 0b10101)
        self.assertEqual(inc["nevents"], 2)
        self.assertEqual(inc["kind"], "cell")

    def test_beyond_300_khz_or_other_pci_or_rat(self):
        self.ev(at=0)
        self.ev(at=MIN, freq=2_140_301)
        self.ev(at=2 * MIN, pci=102)
        self.ev(at=3 * MIN, rat=2)
        self.assertEqual(len(self.incidents()), 4)

    def test_48_hour_window(self):
        self.ev(at=0)
        self.ev(at=2 * DAY)
        self.assertEqual(len(self.incidents()), 1)
        self.ev(at=4 * DAY + 1)
        self.assertEqual(len(self.incidents()), 2)

    def test_a_daily_reminder_stays_in_one_incident(self):
        # A node repeats a persisting cell at its first sighting after a 24 h cooldown: always a bit over 24 h.
        for day in range(7):
            self.ev(at=day * (DAY + 2 * MIN))
        [inc] = self.incidents()
        self.assertEqual(inc["nevents"], 7)

    def test_event_without_unusual_is_logged_only(self):
        self.ev(unusual=False)
        self.assertEqual(self.incidents(), [])
        self.assertEqual(len(self.store.events()), 1)

    def test_five_cells_in_ten_minutes_are_one_incident(self):
        for i in range(4):
            self.ev(at=i * MIN, pci=10 + i)
        self.assertEqual(len(self.incidents()), 4)
        self.ev(at=10 * MIN, pci=14)
        [inc] = self.incidents()
        self.assertEqual((inc["kind"], inc["ncells"], inc["nevents"]), ("many", 5, 5))
        self.ev(at=11 * MIN, pci=15)
        [inc] = self.incidents()
        self.assertEqual((inc["ncells"], inc["nevents"]), (6, 6))

    def test_five_cells_over_more_than_ten_minutes(self):
        for i in range(5):
            self.ev(at=i * 3 * MIN, pci=10 + i)
        self.assertEqual(len(self.incidents()), 5)

    def test_five_cells_split_over_two_nodes(self):
        for i in range(5):
            self.ev(at=i * MIN, pci=10 + i, node=7 + i % 2)
        self.assertEqual(len(self.incidents()), 5)

    def test_merge_keeps_another_nodes_earlier_report(self):
        self.ev(node=8, at=0, pci=10)
        for i in range(5):
            self.ev(at=HOUR + i * MIN, pci=10 + i)
        kinds = sorted((i["kind"], i["nevents"], tuple(i["nodes"])) for i in self.incidents())
        self.assertEqual(kinds, [("cell", 1, (8,)), ("many", 5, (7,))])

    def test_two_nodes_seeing_the_same_five_changes_is_one_incident(self):
        for node in (7, 8):
            for i in range(5):
                self.ev(node=node, at=i * MIN + node * 1000, pci=10 + i)
        [inc] = self.incidents()
        self.assertEqual((inc["kind"], inc["ncells"], inc["nevents"], inc["nodes"]), ("many", 5, 10, [7, 8]))

    def test_sharing_one_cell_with_a_many_incident_does_not_pull_in_others(self):
        for i in range(5):
            self.ev(at=i * MIN, pci=10 + i)
        self.ev(node=8, at=5 * MIN, pci=10)
        self.ev(node=8, at=6 * MIN, pci=99)
        got = sorted((i["kind"], i["ncells"], tuple(i["nodes"])) for i in self.incidents())
        self.assertEqual(got, [("cell", 1, (8,)), ("many", 5, (7, 8))])

    def test_a_new_cell_reopens_a_closed_many_incident(self):
        for i in range(5):
            self.ev(at=i * 1000, pci=10 + i)
        [inc] = self.incidents()
        self.store.set_state(inc["id"], "dismissed")
        self.ev(at=6000, pci=10)
        self.assertEqual(self.incidents()[0]["state"], "dismissed")
        self.ev(at=7000, pci=20)
        self.assertEqual(self.incidents()[0]["state"], "open")

    def test_trimmed_evidence_does_not_inflate_a_many_incident(self):
        self.store.limits = Limits(max_evidence=4)
        for i in range(8):
            self.ev(at=i * 1000, pci=10 + i)
        [inc] = self.incidents()
        self.assertEqual((inc["ncells"] <= 4, inc["nevents"]), (True, 8))

    def test_states(self):
        self.ev(at=0)
        [inc] = self.incidents()
        self.assertEqual(inc["state"], "open")
        self.assertTrue(self.store.set_state(inc["id"], "dismissed"))
        self.assertFalse(self.store.set_state(inc["id"], "nonsense"))
        self.assertFalse(self.store.set_state(999, "open"))
        self.ev(at=HOUR)
        self.assertEqual([i["state"] for i in self.incidents()], ["dismissed"])
        self.ev(at=2 * HOUR, reasons=((5, 4, 2, 1),))
        self.assertEqual([i["state"] for i in self.incidents()], ["open"])
        self.assertTrue(self.store.delete_incident(inc["id"]))
        self.assertEqual(self.incidents(), [])

    def test_same_identity_on_another_key_is_shown(self):
        self.put(1, observation(freq=1_940_000, pci=37, cell_id=500, net=plmn(999, 99)), node=8, at=0)
        self.ev(node=7, at=MIN, cell_id=500)
        [inc] = self.incidents()
        [other] = self.store.incident(inc["id"])["identity_elsewhere"]
        self.assertEqual((other["node_id"], other["freq_khz"], other["pci"]), (8, 1_940_000, 37))

    def test_budget_is_incidents_per_node_week(self):
        for h in range(24 * 14):
            self.put(3, heartbeat(), at=h * HOUR)
        self.ev()
        budget = self.store.budget()
        self.assertEqual(budget["incidents"], 1)
        self.assertAlmostEqual(budget["node_weeks"], 2.0, places=2)


class Reopening(Base):
    """A closed incident stays closed for repeats only: what one of its cells has not shown before reopens it."""

    CHANGED = ((5, 4, 555, 100),)

    def dismiss(self):
        [inc] = self.incidents()
        self.assertTrue(self.store.set_state(inc["id"], "dismissed"))

    def state(self):
        [inc] = self.incidents()
        return inc["state"]

    def test_a_reason_new_to_one_cell_of_a_many_incident(self):
        self.ev(at=0, pci=10, reasons=self.CHANGED)
        for i in range(1, 5):
            self.ev(at=i * MIN, pci=10 + i)
        self.dismiss()
        self.ev(at=HOUR, pci=12, reasons=((1, 2, -4000, 0), (3, 2, 7777, 0)))
        self.assertEqual(self.state(), "dismissed")  # a repeat of what that cell showed
        self.ev(at=2 * HOUR, pci=12, reasons=self.CHANGED)  # PCI 10 had it, PCI 12 did not
        self.assertEqual(self.state(), "open")

    def test_another_identity_on_the_same_cell_key(self):
        self.ev(at=0, node=7, cell_id=100)
        self.dismiss()
        self.ev(at=HOUR, node=7, cell_id=100)
        self.ev(at=HOUR, node=8, cell_id=100)
        self.assertEqual(self.state(), "dismissed")
        self.ev(at=2 * HOUR, node=8, cell_id=999)
        self.assertEqual(self.state(), "open")
        self.dismiss()
        self.ev(at=3 * HOUR, node=7, cell_id=100)  # both identities are now known to it
        self.ev(at=3 * HOUR, node=8, cell_id=999)
        self.assertEqual(self.state(), "dismissed")

    def test_another_added_network_with_the_same_reasons(self):
        added = lambda code: ((2, 2, code, 0), (6, 4, code, 10012))
        self.ev(at=0, net=plmn(1, 1), reasons=added(9990992))
        self.dismiss()
        self.ev(at=HOUR, net=plmn(1, 1), reasons=added(9990992))
        self.assertEqual(self.state(), "dismissed")
        self.ev(at=2 * HOUR, net=plmn(1, 1), reasons=added(9990982))
        self.assertEqual(self.state(), "open")


class Flood(Base):
    """Decoys must not be able to push a cell out of every view of an incident."""
    limits = Limits(max_evidence=6)

    def flood(self):
        for i in range(8):                       # six are listed, two are not
            self.ev(at=i * 1000, pci=10 + i, cell_id=1000 + i)
        self.ev(at=8000, pci=300, freq=2_150_000, cell_id=424242)
        for i in range(12):
            self.ev(at=9000 + i * 1000, pci=30 + i, cell_id=2000 + i)
        [inc] = self.incidents()
        return inc

    def test_cells_that_are_not_listed_are_counted(self):
        inc = self.flood()
        self.assertEqual((inc["kind"], inc["ncells"], inc["nevents"]), ("many", 6, 21))
        self.assertEqual(inc["unlisted"], 15)            # one event each from the 7th cell on
        full = self.store.incident(inc["id"])
        self.assertEqual(full["unlisted_cells"], 15)
        self.assertNotIn(424242, [e["cell_id"] for e in full["evidence"]])

    def test_every_event_of_an_incident_can_be_paged_through(self):
        inc = self.flood()
        seen = []
        for page in range(1, 5):
            rows, total = self.store.incident_events(inc["id"], page, size=6)
            self.assertEqual(total, 21)
            seen += rows
        self.assertEqual(len(seen), 21)
        self.assertEqual([e["cell_id"] for e in seen][8], 424242)      # oldest first
        self.assertEqual(self.store.incident_events(inc["id"], 5, size=6), ([], 21))
        self.assertEqual(self.store.incident_events(inc["id"] + 1, 1, size=6), ([], 0))

    def test_a_listed_cell_that_repeats_is_not_counted(self):
        for i in range(3):
            self.ev(at=i * 1000)
        [inc] = self.incidents()
        self.assertEqual(inc["unlisted"], 0)
        self.assertEqual(self.store.incident(inc["id"])["unlisted_cells"], 0)


class OldDatabase(unittest.TestCase):
    def test_a_database_without_the_new_columns_is_upgraded(self):
        path = temp_dir(self) / "old.db"
        db = sqlite3.connect(path)
        db.executescript(
            "CREATE TABLE cells(id INTEGER PRIMARY KEY, node_id INTEGER, rat INTEGER, pci INTEGER, "
            "freq_khz INTEGER, first_ms INTEGER, last_ms INTEGER, n INTEGER, signal_cdb INTEGER, nprb INTEGER, "
            "ports INTEGER, mcc INTEGER, mnc INTEGER, mnc_digits INTEGER, tac INTEGER, cell_id INTEGER);"
            "CREATE TABLE incident_cells(incident_id INTEGER, rat INTEGER, pci INTEGER, freq_khz INTEGER);")
        db.close()
        store = Store(path, clock=Clock())
        self.addCleanup(store.close)
        for seq, (rtype, body) in enumerate(((1, observation()), (4, event()))):
            hdr = header(rtype, seq=seq)
            self.assertTrue(store.ingest(hdr, body, frame(hdr, body)).stored)
        self.assertEqual(store.cells()[0]["plmns"], "[[1, 1, 2]]")
        self.assertEqual(len(store.incidents()), 1)


class Health(Base):
    def test_no_heartbeat_yet_is_not_silence(self):
        self.put(1, observation(), at=0)
        self.assertFalse(self.store.nodes()[7]["silent"])
        self.clock.ms = self.start + 301_000
        self.assertTrue(self.store.nodes()[7]["silent"])


class Retention(Base):
    def count(self, table):
        return self.store.count(table)

    def test_raw_30_days_aggregates_one_year_incidents_stay(self):
        self.put(1, observation(), at=0)
        self.ev(at=MIN)
        self.clock.ms = self.start + 30 * DAY - MIN
        self.store.expire()
        self.assertEqual(self.count("records"), 2)
        self.clock.ms = self.start + 30 * DAY + HOUR
        self.store.expire()
        self.assertEqual((self.count("records"), self.count("events")), (0, 0))
        self.assertEqual(self.count("hourly"), 1)
        [inc] = self.incidents()
        self.assertEqual(len(self.store.incident(inc["id"])["evidence"]), 1)
        self.clock.ms = self.start + 366 * DAY
        self.store.expire()
        self.assertEqual((self.count("hourly"), self.count("cells")), (0, 0))
        self.assertEqual(len(self.incidents()), 1)

    def test_hourly_aggregate(self):
        self.put(1, observation(signal=-4000), at=0)
        self.put(1, observation(signal=-5000, freq=1_940_100), at=MIN)
        [row] = self.store.hourly()
        self.assertEqual((row["n"], row["min_cdb"], row["max_cdb"], row["sum_cdb"]),
                         (2, -5000, -4000, -9000))


class Caps(Base):
    limits = Limits(max_incidents=3, max_evidence=4, expiry_batch=2)

    def test_incident_cap_evicts_closed_ones_first(self):
        for i in range(3):
            self.ev(at=i * HOUR, pci=10 + i)
        ids = {i["pci"]: i["id"] for i in self.incidents()}
        self.store.set_state(ids[11], "explained")
        self.ev(at=4 * HOUR, pci=13)
        self.assertEqual(sorted(i["pci"] for i in self.incidents()), [10, 12, 13])
        self.ev(at=5 * HOUR, pci=14)
        self.assertEqual(sorted(i["pci"] for i in self.incidents()), [12, 13, 14])

    def test_evidence_is_bounded_and_the_count_is_not(self):
        for i in range(9):
            self.ev(at=i * HOUR)
        [inc] = self.incidents()
        self.assertEqual(inc["nevents"], 9)
        self.assertEqual(len(self.store.incident(inc["id"])["evidence"]), 4)

    def test_expiry_is_batched(self):
        for i in range(5):
            self.put(3, heartbeat(), at=i * MIN)
        self.clock.ms = self.start + 31 * DAY
        self.store.expire(max_batches=1)
        self.assertEqual(self.store.count("records"), 3)
        self.store.expire()
        self.assertEqual(self.store.count("records"), 0)


class PageCap(Base):
    limits = Limits(max_pages=60, expiry_batch=50)

    def test_full_database_drops_oldest_raw_records_and_stays_bounded(self):
        for i in range(2000):
            self.assertTrue(self.put(3, heartbeat(), at=i * 1000).stored)
        self.assertLessEqual(self.store.pragma("page_count"), 60)
        self.assertLess(self.store.count("records"), 2000)
        self.assertGreater(self.store.early_expired, 0)


class Times(Base):
    def test_queued_records_keep_node_time(self):
        self.put(3, heartbeat(), at=0)
        hdr = header(4, seq=99, uptime=1000 + MIN)
        self.clock.ms = self.start + HOUR
        self.store.ingest(hdr, event(), frame(hdr, event()))
        [row] = self.store.events()
        self.assertEqual(row["t_ms"], self.start + MIN)


if __name__ == "__main__":
    unittest.main()
