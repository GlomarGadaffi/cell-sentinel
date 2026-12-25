# SPDX-License-Identifier: AGPL-3.0-or-later
"""SQLite storage, retention and incident grouping (docs/ARCHITECTURE.md, section 6.5).

The collector does not re-run the node's rules. It stores records, groups events that the node marked
unusual, and keeps what the health page needs. One connection, one lock: every public method is atomic.

Time: a node has no wall clock. For each node boot the collector keeps offset = min(receive time - uptime),
and a record's time is offset + uptime. Records queued through an outage therefore keep node time, as long
as the node did not reboot. A record queued through an outage that began before the first record of its
boot arrived is stamped late. Retention and node silence use receive time only.
"""
import dataclasses
import json
import sqlite3
import threading
import time
from dataclasses import dataclass

from .record import cr

HOUR_MS = 3600 * 1000
DAY_MS = 24 * HOUR_MS
SAME_CELL_KHZ = 300          # same rat and PCI within this: the same cell
# Events of one cell this close are one incident. It has to be longer than the node's 24 h cooldown: a node
# repeats a persisting cell at its first sighting after that, so a 24 h window would open an incident a day.
INCIDENT_GAP_MS = 2 * DAY_MS
MANY_CELLS = 5               # different cells from one node ...
MANY_WINDOW_MS = 10 * 60 * 1000  # ... within this time are one "many cells changed" incident
SILENT_AFTER_MS = 5 * 60 * 1000  # 5 heartbeats of 60 s
BUDGET_WINDOW_MS = 28 * DAY_MS
UNUSUAL = 0x01
COV_PARTIAL = 0x01 | 0x02    # CS_COV_STOPPED_EARLY, CS_COV_TABLE_FULL
PLMN_REASONS = (2, 6)        # NEW_PLMN, PLMN_CHANGED: the observed value is a listed network
MAX_IDENTITIES = 16          # per cell of an incident; the latest are kept
HAS_MIB, HAS_SIB1 = 0x0001, 0x0002
STATES = ("open", "explained", "dismissed")
QUERY_LIMIT = 2000
EVENT_PAGE = 200             # events on one page of an incident
MAX_BATCHES = 1000           # bound on one expire() call, per table
FULL_RETRIES = 4
MAX_UPTIME_MS = 2 ** 53


@dataclass(frozen=True)
class Limits:
    raw_days: int = 30
    aggregate_days: int = 365
    max_incidents: int = 1000
    max_evidence: int = 200      # per incident: the first half and the latest half are kept
    max_pages: int = 262144      # 1 GiB at SQLite's 4096-byte page
    expiry_batch: int = 500


@dataclass(frozen=True)
class IngestResult:
    stored: bool
    replay: bool
    boot_went_back: bool
    boot_id: int                 # highest committed (boot_id, seq), for the ACK
    seq: int


_EVENT_COLUMNS = ("node_id", "boot_id", "seq", "recv_ms", "t_ms", "uptime_ms", "rat", "pci", "freq_khz",
                  "score", "flags", "mask", "tac", "mcc", "mnc", "mnc_digits", "cell_id", "signal_cdb",
                  "reasons")
_EVENT_SQL = ", ".join(f"{c} {'TEXT' if c == 'reasons' else 'INTEGER'}" for c in _EVENT_COLUMNS)

_SCHEMA = f"""
CREATE TABLE IF NOT EXISTS nodes(node_id INTEGER PRIMARY KEY, boot_id INTEGER, seq INTEGER,
    offset_boot INTEGER, offset_ms INTEGER, last_recv_ms INTEGER, hb TEXT, hb_recv_ms INTEGER,
    partial_ms INTEGER, partial_flags INTEGER);
CREATE TABLE IF NOT EXISTS records(id INTEGER PRIMARY KEY, node_id INTEGER, type INTEGER, recv_ms INTEGER,
    t_ms INTEGER, frame BLOB);
CREATE INDEX IF NOT EXISTS records_recv ON records(recv_ms);
CREATE TABLE IF NOT EXISTS cells(id INTEGER PRIMARY KEY, node_id INTEGER, rat INTEGER, pci INTEGER,
    freq_khz INTEGER, first_ms INTEGER, last_ms INTEGER, n INTEGER, signal_cdb INTEGER, nprb INTEGER,
    ports INTEGER, mcc INTEGER, mnc INTEGER, mnc_digits INTEGER, tac INTEGER, cell_id INTEGER, plmns TEXT);
CREATE INDEX IF NOT EXISTS cells_key ON cells(node_id, rat, pci);
CREATE INDEX IF NOT EXISTS cells_identity ON cells(cell_id);
CREATE TABLE IF NOT EXISTS hourly(node_id INTEGER, hour INTEGER, rat INTEGER, pci INTEGER, freq_khz INTEGER,
    n INTEGER, sum_cdb INTEGER, min_cdb INTEGER, max_cdb INTEGER,
    PRIMARY KEY(node_id, hour, rat, pci, freq_khz));
CREATE TABLE IF NOT EXISTS node_hours(node_id INTEGER, hour INTEGER, PRIMARY KEY(node_id, hour));
CREATE TABLE IF NOT EXISTS events(id INTEGER PRIMARY KEY AUTOINCREMENT, incident_id INTEGER, {_EVENT_SQL});
CREATE INDEX IF NOT EXISTS events_recv ON events(recv_ms);
CREATE INDEX IF NOT EXISTS events_node ON events(node_id, boot_id, uptime_ms);
CREATE INDEX IF NOT EXISTS events_incident ON events(incident_id);
CREATE TABLE IF NOT EXISTS incidents(id INTEGER PRIMARY KEY AUTOINCREMENT, kind TEXT, state TEXT,
    first_ms INTEGER, last_ms INTEGER, mask INTEGER, max_score INTEGER, nevents INTEGER, unlisted INTEGER);
CREATE TABLE IF NOT EXISTS incident_cells(incident_id INTEGER, rat INTEGER, pci INTEGER, freq_khz INTEGER,
    mask INTEGER, identities TEXT);
CREATE INDEX IF NOT EXISTS incident_cells_key ON incident_cells(rat, pci);
CREATE INDEX IF NOT EXISTS incident_cells_id ON incident_cells(incident_id);
CREATE TABLE IF NOT EXISTS incident_nodes(incident_id INTEGER, node_id INTEGER,
    PRIMARY KEY(incident_id, node_id));
CREATE TABLE IF NOT EXISTS evidence(id INTEGER PRIMARY KEY, incident_id INTEGER, event_id INTEGER,
    {_EVENT_SQL});
CREATE INDEX IF NOT EXISTS evidence_incident ON evidence(incident_id);
CREATE INDEX IF NOT EXISTS evidence_event ON evidence(event_id);
CREATE INDEX IF NOT EXISTS evidence_node ON evidence(node_id, boot_id, uptime_ms);
"""
# Columns added after the first schema: a database from before gets them.
_ADDED_COLUMNS = (("nodes", "partial_ms", "INTEGER"), ("nodes", "partial_flags", "INTEGER"),
                  ("cells", "plmns", "TEXT"), ("incident_cells", "mask", "INTEGER"),
                  ("incident_cells", "identities", "TEXT"), ("incidents", "unlisted", "INTEGER"))
_TABLES = ("nodes", "records", "cells", "hourly", "node_hours", "events", "incidents", "evidence")


def _wall_ms():
    return time.time_ns() // 1_000_000


class Store:
    def __init__(self, path, limits=Limits(), clock=_wall_ms):
        self.limits = limits
        self.clock = clock
        self.early_expired = 0   # raw records dropped before their time because the page cap was reached
        self._lock = threading.Lock()
        self._db = sqlite3.connect(str(path), isolation_level=None, check_same_thread=False, timeout=10)
        self._db.row_factory = sqlite3.Row
        for pragma in ("journal_mode=WAL", "synchronous=FULL", "journal_size_limit=4194304"):
            self._db.execute(f"PRAGMA {pragma}").fetchall()
        self._db.executescript(_SCHEMA)
        for table, column, kind in _ADDED_COLUMNS:
            if column not in [r["name"] for r in self._db.execute(f"PRAGMA table_info({table})")]:
                self._db.execute(f"ALTER TABLE {table} ADD COLUMN {column} {kind}")
        # SQLite keeps the cap at the current size if the file is already larger.
        self._db.execute(f"PRAGMA max_page_count={int(limits.max_pages)}").fetchall()

    def close(self):
        with self._lock:
            self._db.close()

    # ----- helpers (lock held) -----

    def _all(self, sql, args=()):
        return [dict(r) for r in self._db.execute(sql, args).fetchall()]

    def _one(self, sql, args=()):
        row = self._db.execute(sql, args).fetchone()
        return None if row is None else dict(row)

    def _insert(self, table, row):
        marks = ", ".join("?" * len(row))
        return self._db.execute(f"INSERT INTO {table}({', '.join(row)}) VALUES({marks})",
                                tuple(row.values())).lastrowid

    def _transaction(self, work):
        """Run work() in one committed transaction. When the page cap is hit, drop the oldest raw records
        and try again, a bounded number of times; then let the error out."""
        for attempt in range(FULL_RETRIES + 1):
            try:
                self._db.execute("BEGIN IMMEDIATE")
                result = work()
                self._db.execute("COMMIT")
                return result
            except BaseException as e:
                if self._db.in_transaction:
                    self._db.execute("ROLLBACK")
                full = isinstance(e, sqlite3.OperationalError) and "full" in str(e)
                if not full or attempt == FULL_RETRIES:
                    raise
                dropped = self._db.execute(
                    "DELETE FROM records WHERE id IN (SELECT id FROM records ORDER BY id LIMIT ?)",
                    (self.limits.expiry_batch,)).rowcount
                if dropped <= 0:
                    raise
                self.early_expired += dropped
        raise AssertionError("unreachable")

    # ----- ingest -----

    def ingest(self, header, body, frame):
        """Store one authenticated, decoded record and commit. A replayed one is not stored."""
        with self._lock:
            return self._transaction(lambda: self._ingest(header, body, bytes(frame)))

    def skip(self, header):
        """Advance past an authenticated record whose payload is invalid, so the sender can move on."""
        with self._lock:
            return self._transaction(lambda: self._ingest(header, None, None))

    def _ingest(self, header, body, frame):
        now = self.clock()
        node, boot, seq = header.node_id, header.boot_id, header.seq
        self._db.execute("INSERT OR IGNORE INTO nodes(node_id, boot_id, seq) VALUES(?, 0, 0)", (node,))
        state = self._one("SELECT * FROM nodes WHERE node_id = ?", (node,))
        last = (state["boot_id"], state["seq"])
        if boot < 1 or (last[0] != 0 and (boot, seq) <= last):
            return IngestResult(False, True, boot < last[0], last[0], last[1])
        uptime = min(header.uptime_ms, MAX_UPTIME_MS)
        offset = now - uptime
        if state["offset_boot"] == boot:
            offset = min(offset, state["offset_ms"])
        self._db.execute("UPDATE nodes SET boot_id=?, seq=?, offset_boot=?, offset_ms=?, last_recv_ms=? "
                         "WHERE node_id=?", (boot, seq, boot, offset, now, node))
        self._db.execute("INSERT OR IGNORE INTO node_hours VALUES(?, ?)", (node, now // HOUR_MS))
        if body is None:
            return IngestResult(False, False, False, boot, seq)
        t_ms = offset + uptime
        self._insert("records", {"node_id": node, "type": header.type, "recv_ms": now, "t_ms": t_ms,
                                 "frame": frame})
        if header.type == cr.OBSERVATION:
            self._observation(node, body, t_ms)
        elif header.type == cr.HEARTBEAT:
            self._db.execute("UPDATE nodes SET hb=?, hb_recv_ms=? WHERE node_id=?",
                             (json.dumps(dataclasses.asdict(body)), now, node))
        elif header.type == cr.COVERAGE and body.flags & COV_PARTIAL:
            self._db.execute("UPDATE nodes SET partial_ms=?, partial_flags=? WHERE node_id=?",
                             (now, body.flags, node))
        elif header.type == cr.EVENT:
            self._event(header, body, now, t_ms, uptime)
        return IngestResult(True, False, False, boot, seq)

    def _observation(self, node, obs, t_ms):
        cell = self._one("SELECT id, freq_khz FROM cells WHERE node_id=? AND rat=? AND pci=? AND "
                         "ABS(freq_khz - ?) <= ? ORDER BY ABS(freq_khz - ?) LIMIT 1",
                         (node, obs.rat, obs.pci, obs.freq_khz, SAME_CELL_KHZ, obs.freq_khz))
        if cell is None:
            freq = obs.freq_khz
            cell_row = self._insert("cells", {
                "node_id": node, "rat": obs.rat, "pci": obs.pci, "freq_khz": freq, "first_ms": t_ms,
                "last_ms": t_ms, "n": 0, "signal_cdb": obs.signal_cdb, "nprb": 0, "ports": 0, "mcc": 0,
                "mnc": 0, "mnc_digits": 0, "tac": 0, "cell_id": 0})
        else:
            cell_row, freq = cell["id"], cell["freq_khz"]
        self._db.execute("UPDATE cells SET n=n+1, last_ms=MAX(last_ms, ?), signal_cdb=? WHERE id=?",
                         (t_ms, obs.signal_cdb, cell_row))
        # A sighting without a MIB or SIB1 does not erase what was stored before.
        if obs.flags & HAS_MIB:
            self._db.execute("UPDATE cells SET nprb=?, ports=? WHERE id=?", (obs.nprb, obs.ports, cell_row))
        if obs.flags & HAS_SIB1 and obs.plmn:
            p = obs.plmn[0]
            listed = json.dumps([[q.mcc, q.mnc, q.mnc_digits] for q in obs.plmn])
            self._db.execute("UPDATE cells SET mcc=?, mnc=?, mnc_digits=?, tac=?, cell_id=?, plmns=? "
                             "WHERE id=?",
                             (p.mcc, p.mnc, p.mnc_digits, obs.tac, obs.cell_id, listed, cell_row))
        self._db.execute(
            "INSERT INTO hourly VALUES(?,?,?,?,?,1,?,?,?) ON CONFLICT(node_id, hour, rat, pci, freq_khz) "
            "DO UPDATE SET n=n+1, sum_cdb=sum_cdb+excluded.sum_cdb, min_cdb=MIN(min_cdb, excluded.min_cdb), "
            "max_cdb=MAX(max_cdb, excluded.max_cdb)",
            (node, t_ms // HOUR_MS, obs.rat, obs.pci, freq, obs.signal_cdb, obs.signal_cdb, obs.signal_cdb))

    # ----- events and incidents -----

    def _event(self, header, ev, now, t_ms, uptime):
        row = {
            "node_id": header.node_id, "boot_id": header.boot_id, "seq": header.seq, "recv_ms": now,
            "t_ms": t_ms, "uptime_ms": uptime, "rat": ev.rat, "pci": ev.pci, "freq_khz": ev.freq_khz,
            "score": ev.score, "flags": ev.flags, "mask": ev.reason_mask, "tac": ev.tac, "mcc": ev.plmn.mcc,
            "mnc": ev.plmn.mnc, "mnc_digits": ev.plmn.mnc_digits, "cell_id": ev.cell_id,
            "signal_cdb": ev.signal_cdb,
            "reasons": json.dumps([[r.code, r.points, r.observed, r.expected] for r in ev.reasons])}
        row["id"] = self._insert("events", row)
        if not ev.flags & UNUSUAL:
            return
        incident = self._many_incident(row) or self._cell_incident(row)
        if incident is None:
            incident = self._new_incident("cell", row)
        self._attach(incident, row)

    def _many_incident(self, row):
        """When this node has reported enough different cells lately, the incident that gathers them: an
        existing "many" incident if one of those events is already in it, else a new one. None otherwise."""
        window = self._all(
            "SELECT * FROM events WHERE node_id=? AND boot_id=? AND uptime_ms BETWEEN ? AND ? "
            "AND (flags & 1) AND ABS(t_ms - ?) <= ? ORDER BY id DESC LIMIT ?",
            (row["node_id"], row["boot_id"], row["uptime_ms"] - MANY_WINDOW_MS, row["uptime_ms"],
             row["t_ms"], INCIDENT_GAP_MS, QUERY_LIMIT))
        distinct = []
        for e in window:
            if len(distinct) < MANY_CELLS and not any(_same_cell(e, c) for c in distinct):
                distinct.append(e)
        if len(distinct) < MANY_CELLS:
            return None
        kinds = {}  # incidents of the window's events that still exist
        for e in window:
            held = e["incident_id"]
            if held is not None and held not in kinds:
                found = self._one("SELECT kind FROM incidents WHERE id=?", (held,))
                kinds[held] = None if found is None else found["kind"]
        many = max((i for i, kind in kinds.items() if kind == "many"), default=None)
        if many is None:
            many = self._new_incident("many", row)
        touched = {}
        for e in reversed(window):  # an event of a deleted incident stays deleted
            held = e["incident_id"]
            if e["id"] == row["id"] or held == many or kinds.get(held) is None:
                continue
            touched[held] = touched.get(held, 0) + 1
            self._db.execute("DELETE FROM evidence WHERE event_id=?", (e["id"],))
            self._attach(many, e)
        for incident, moved in touched.items():
            self._shrink(incident, moved)
        return many

    def _cell_incident(self, row):
        found = self._one(
            "SELECT i.id FROM incidents i JOIN incident_cells c ON c.incident_id = i.id "
            "WHERE c.rat=? AND c.pci=? AND ABS(c.freq_khz - ?) <= ? AND ? BETWEEN i.first_ms - ? "
            "AND i.last_ms + ? ORDER BY i.last_ms DESC LIMIT 1",
            (row["rat"], row["pci"], row["freq_khz"], SAME_CELL_KHZ, row["t_ms"], INCIDENT_GAP_MS,
             INCIDENT_GAP_MS))
        return None if found is None else found["id"]

    def _new_incident(self, kind, row):
        incident = self._insert("incidents", {
            "kind": kind, "state": "open", "first_ms": row["t_ms"], "last_ms": row["t_ms"], "mask": 0,
            "max_score": 0, "nevents": 0, "unlisted": 0})
        count = self._one("SELECT COUNT(*) AS n FROM incidents")["n"]
        excess = count - self.limits.max_incidents
        if excess > 0:  # closed incidents go first, then the oldest open ones
            old = self._all("SELECT id FROM incidents WHERE id != ? ORDER BY (state = 'open'), last_ms, id "
                            "LIMIT ?", (incident, excess))
            for r in old:
                self._drop_incident(r["id"])
        return incident

    def _attach(self, incident, row):
        inc = self._one("SELECT * FROM incidents WHERE id=?", (incident,))
        if inc is None:
            return
        # A closed incident absorbs repeats. A cell it has not seen reopens it, and so does a reason or an
        # identity that this cell has not shown, whatever the incident's other cells have.
        mine = [c for c in self._all("SELECT * FROM incident_cells WHERE incident_id=?", (incident,))
                if _same_cell(row, c)]
        unseen = not mine
        if mine:
            mask, known = 0, set()
            for c in mine:
                mask |= inc["mask"] if c["mask"] is None else c["mask"]
                known.update(json.loads(c["identities"] or "[]"))
            unseen = bool(row["mask"] & ~mask) or any(i not in known for i in _identities(row))
        state = "open" if inc["nevents"] and unseen else inc["state"]
        self._db.execute(
            "UPDATE incidents SET state=?, first_ms=MIN(first_ms, ?), last_ms=MAX(last_ms, ?), mask=?, "
            "max_score=MAX(max_score, ?), nevents=nevents+1 WHERE id=?",
            (state, row["t_ms"], row["t_ms"], inc["mask"] | row["mask"], row["score"], incident))
        if not self._add_members(incident, row):
            self._db.execute("UPDATE incidents SET unlisted=COALESCE(unlisted, 0)+1 WHERE id=?", (incident,))
        self._db.execute("UPDATE events SET incident_id=? WHERE id=?", (incident, row["id"]))
        copy = {"incident_id": incident, "event_id": row["id"]}
        copy.update((c, row[c]) for c in _EVENT_COLUMNS)
        self._insert("evidence", copy)
        half = self.limits.max_evidence // 2
        kept = self._one("SELECT COUNT(*) AS n FROM evidence WHERE incident_id=?", (incident,))["n"]
        if kept > self.limits.max_evidence:  # drop the oldest of the later half
            self._db.execute("DELETE FROM evidence WHERE id = (SELECT id FROM evidence WHERE incident_id=? "
                             "ORDER BY id LIMIT 1 OFFSET ?)", (incident, half))

    def _add_members(self, incident, row):
        """List the event's cell and node on the incident. False if the cell list is full and lacks the cell."""
        listed = True
        cells = self._all("SELECT rowid AS rid, * FROM incident_cells WHERE incident_id=?", (incident,))
        mine = next((c for c in cells if _same_cell(row, c)), None)
        if mine is not None:
            known = json.loads(mine["identities"] or "[]")
            known += [i for i in _identities(row) if i not in known]
            self._db.execute("UPDATE incident_cells SET mask=?, identities=? WHERE rowid=?",
                             ((mine["mask"] or 0) | row["mask"], json.dumps(known[-MAX_IDENTITIES:]), mine["rid"]))
        elif len(cells) < self.limits.max_evidence:
            self._insert("incident_cells", {"incident_id": incident, "rat": row["rat"], "pci": row["pci"],
                                            "freq_khz": row["freq_khz"], "mask": row["mask"],
                                            "identities": json.dumps(_identities(row))})
        else:
            listed = False
        self._db.execute("INSERT OR IGNORE INTO incident_nodes VALUES(?, ?)", (incident, row["node_id"]))
        return listed

    def _shrink(self, incident, moved):
        """Recompute an incident after evidence was moved out of it."""
        left = self._all("SELECT * FROM evidence WHERE incident_id=? ORDER BY id", (incident,))
        if not left:
            self._drop_incident(incident)
            return
        mask = 0
        for e in left:
            mask |= e["mask"]
        self._db.execute("UPDATE incidents SET first_ms=?, last_ms=?, mask=?, max_score=?, nevents=? "
                         "WHERE id=?",
                         (min(e["t_ms"] for e in left), max(e["t_ms"] for e in left), mask,
                          max(e["score"] for e in left), max(len(left), self._nevents(incident) - moved),
                          incident))
        self._db.execute("DELETE FROM incident_cells WHERE incident_id=?", (incident,))
        self._db.execute("DELETE FROM incident_nodes WHERE incident_id=?", (incident,))
        for e in left:
            self._add_members(incident, e)

    def _nevents(self, incident):
        return self._one("SELECT nevents FROM incidents WHERE id=?", (incident,))["nevents"]

    def _drop_incident(self, incident):
        for table in ("evidence", "incident_cells", "incident_nodes"):
            self._db.execute(f"DELETE FROM {table} WHERE incident_id=?", (incident,))
        return self._db.execute("DELETE FROM incidents WHERE id=?", (incident,)).rowcount

    # ----- operator actions -----

    def set_state(self, incident, state):
        if state not in STATES:
            return False
        with self._lock:
            return self._transaction(lambda: self._db.execute(
                "UPDATE incidents SET state=? WHERE id=?", (state, incident)).rowcount == 1)

    def delete_incident(self, incident):
        with self._lock:
            return self._transaction(lambda: self._drop_incident(incident) == 1)

    def reset_node(self, node_id):
        """Forget the replay state of a node whose storage was erased. Stored data stays."""
        with self._lock:
            return self._transaction(lambda: self._db.execute(
                "UPDATE nodes SET boot_id=0, seq=0, offset_boot=NULL, offset_ms=NULL WHERE node_id=?",
                (node_id,)).rowcount == 1)

    # ----- retention -----

    def expire(self, max_batches=MAX_BATCHES):
        """Delete data past its retention, in bounded batches. Returns the number of rows deleted."""
        now = self.clock()
        raw = now - self.limits.raw_days * DAY_MS
        old = now - self.limits.aggregate_days * DAY_MS
        jobs = (("records", "recv_ms < ?", raw), ("events", "recv_ms < ?", raw),
                ("hourly", "hour < ?", old // HOUR_MS), ("node_hours", "hour < ?", old // HOUR_MS),
                ("cells", "last_ms < ?", old))
        total = 0
        for table, where, cutoff in jobs:
            sql = f"DELETE FROM {table} WHERE rowid IN (SELECT rowid FROM {table} WHERE {where} LIMIT ?)"
            for _ in range(max_batches):
                with self._lock:  # released between batches so that ingest is not held up
                    n = self._transaction(
                        lambda: self._db.execute(sql, (cutoff, self.limits.expiry_batch)).rowcount)
                total += n
                if n < self.limits.expiry_batch:
                    break
        return total

    # ----- queries -----

    def pragma(self, name):
        if name not in ("journal_mode", "synchronous", "page_count", "max_page_count"):
            raise ValueError(name)
        with self._lock:
            return self._db.execute(f"PRAGMA {name}").fetchone()[0]

    def count(self, table):
        if table not in _TABLES:
            raise ValueError(table)
        with self._lock:
            return self._one(f"SELECT COUNT(*) AS n FROM {table}")["n"]

    def _summary(self, inc):
        cells = self._all("SELECT rat, pci, freq_khz FROM incident_cells WHERE incident_id=? ORDER BY rowid",
                          (inc["id"],))
        nodes = self._all("SELECT node_id FROM incident_nodes WHERE incident_id=? ORDER BY node_id",
                          (inc["id"],))
        first = cells[0] if cells else {"rat": 0, "pci": 0, "freq_khz": 0}
        return dict(inc, reason_mask=inc["mask"], cells=cells, ncells=len(cells), unlisted=inc["unlisted"] or 0,
                    nodes=[n["node_id"] for n in nodes], **first)

    def incidents(self):
        with self._lock:
            rows = self._all("SELECT * FROM incidents ORDER BY (state != 'open'), last_ms DESC, id DESC "
                             "LIMIT ?", (QUERY_LIMIT,))
            return [self._summary(r) for r in rows]

    def incident(self, incident):
        """Summary, evidence (oldest first) and cells elsewhere that carry the same identity; or None."""
        with self._lock:
            inc = self._one("SELECT * FROM incidents WHERE id=?", (incident,))
            if inc is None:
                return None
            out = self._summary(inc)
            out["evidence"] = self._all("SELECT * FROM evidence WHERE incident_id=? ORDER BY t_ms, id",
                                        (incident,))
            out["identity_elsewhere"] = self._elsewhere(out["evidence"])
            out["unlisted_cells"] = self._unlisted_cells(incident) if out["unlisted"] else 0
            return out

    def _unlisted_cells(self, incident):
        """How many cells of the incident's stored events are not on its list. Events expire; the event count in
        "unlisted" does not."""
        rows = self._all("SELECT DISTINCT rat, pci, freq_khz FROM events e WHERE e.incident_id=? AND NOT EXISTS("
                         "SELECT 1 FROM incident_cells c WHERE c.incident_id=e.incident_id AND c.rat=e.rat AND "
                         "c.pci=e.pci AND ABS(c.freq_khz - e.freq_khz) <= ?) ORDER BY rat, pci, freq_khz",
                         (incident, SAME_CELL_KHZ))
        count, last = 0, None
        for r in rows:
            if last is None or not _same_cell(r, last):
                count, last = count + 1, r
        return count

    def incident_events(self, incident, page, size=EVENT_PAGE):
        """(one page of the incident's stored events, oldest first; how many there are). Pages count from 1. This
        is the whole incident, unlike the cell list and the evidence, for as long as raw events are kept."""
        with self._lock:
            if self._one("SELECT id FROM incidents WHERE id=?", (incident,)) is None:
                return [], 0
            total = self._one("SELECT COUNT(*) AS n FROM events WHERE incident_id=?", (incident,))["n"]
            rows = self._all("SELECT * FROM events WHERE incident_id=? ORDER BY id LIMIT ? OFFSET ?",
                             (incident, size, (page - 1) * size))
            return rows, total

    def _elsewhere(self, evidence):
        """The same (PLMN, cell identity) heard by another node on another (rat, PCI, frequency)."""
        found = {}
        seen = set()
        for e in evidence:
            identity = (e["mcc"], e["mnc"], e["mnc_digits"], e["cell_id"])
            key = identity + (e["node_id"], e["rat"], e["pci"], e["freq_khz"])
            if not e["mnc_digits"] or key in seen:
                continue
            seen.add(key)
            rows = self._all("SELECT * FROM cells WHERE cell_id=? AND mcc=? AND mnc=? AND mnc_digits=? "
                             "AND node_id != ? LIMIT 50", (identity[3], *identity[:3], e["node_id"]))
            found.update((r["id"], r) for r in rows if not _same_cell(e, r))
        return list(found.values())

    def events(self, limit=500):
        with self._lock:
            return self._all("SELECT e.*, i.id AS live_incident FROM events e LEFT JOIN incidents i "
                             "ON i.id = e.incident_id ORDER BY e.t_ms DESC, e.id DESC LIMIT ?",
                             (min(limit, QUERY_LIMIT),))

    def cells(self, limit=QUERY_LIMIT):
        with self._lock:
            return self._all("SELECT * FROM cells ORDER BY node_id, rat, freq_khz, pci LIMIT ?",
                             (min(limit, QUERY_LIMIT),))

    def hourly(self, limit=QUERY_LIMIT):
        with self._lock:
            return self._all("SELECT * FROM hourly ORDER BY hour DESC, node_id LIMIT ?",
                             (min(limit, QUERY_LIMIT),))

    def nodes(self):
        """{node_id: state}; "silent" is true after five missed heartbeats. Silence says nothing about cells."""
        now = self.clock()
        with self._lock:
            rows = self._all("SELECT * FROM nodes")
        out = {}
        for r in rows:
            r["heartbeat"] = json.loads(r["hb"]) if r["hb"] else None
            last = r["hb_recv_ms"] if r["hb_recv_ms"] is not None else r["last_recv_ms"]
            r["silent"] = last is None or now - last > SILENT_AFTER_MS
            out[r["node_id"]] = r
        return out

    def budget(self):
        """Incidents against node-weeks of data over the last 28 days. A node-hour counts if anything
        arrived from that node in it."""
        since = self.clock() - BUDGET_WINDOW_MS
        with self._lock:
            incidents = self._one("SELECT COUNT(*) AS n FROM incidents WHERE first_ms >= ?", (since,))["n"]
            hours = self._one("SELECT COUNT(*) AS n FROM node_hours WHERE hour >= ?", (since // HOUR_MS,))["n"]
        return {"incidents": incidents, "node_weeks": hours / 168.0}


def _identities(row):
    """What an event says about who the cell is: its identity, and each network named by a PLMN reason."""
    out = []
    if row["mnc_digits"]:
        out.append(f"cell {row['mcc']}/{row['mnc']}/{row['mnc_digits']} {row['tac']} {row['cell_id']}")
    out += [f"plmn {observed}" for code, _, observed, _ in json.loads(row["reasons"]) if code in PLMN_REASONS]
    return out


def _same_cell(a, b):
    return a["rat"] == b["rat"] and a["pci"] == b["pci"] and abs(a["freq_khz"] - b["freq_khz"]) <= SAME_CELL_KHZ
