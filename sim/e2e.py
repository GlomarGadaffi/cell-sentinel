# SPDX-License-Identifier: AGPL-3.0-or-later
"""py -3 -m sim.e2e --replay PATH [--seeds 1001-1020] [--scenarios a,b] [--jobs N] [--out FILE]

The whole chain on one PC, for many seeds:

  sim.run (made-up city) -> tools/cell_record.py (observation and coverage frames) -> sentinel_rules_replay
  (the C rule engine) -> collector.ingest over loopback TCP -> collector.store (incident grouping) -> ground truth

The event frames the C tool seals are sent to the collector unchanged, all nodes merged in time order, and each
is acknowledged before the next one is sent. The collector's clock is the simulated time.

Left out here, because incidents are formed from events only (collector/store.py, _event): observation,
coverage and heartbeat frames are not sent to the collector. sim/tests/test_e2e.py sends them.

A change is detected when an unusual event matches it (sim.score._matches). An incident is "rogue" if any of
its events matches a rogue change, else "benign" if any matches a benign change, else "false".
Rates are per node-week after learning.
"""
import argparse
import concurrent.futures
import json
import pathlib
import socket
import statistics
import sys
import tempfile

from collector.health import Counters
from collector.ingest import IngestServer
from collector.keys import NodeKey
from collector.store import Limits, Store
from sim import run, scenarios, score
from sim.scenarios import SCENARIOS

BASE_MS = 1_700_000_000_000         # the collector's wall clock at node uptime 0 (arbitrary)
BENIGN = ("stable", "new_small_cell", "replanning", "outage", "event_cell", "node_moved")
ROGUE = ("clone_identity", "strong_unknown", "odd_tac", "drive_by", "cautious_copy", "drive_by_unwatched",
         "drive_by_short", "drive_by_unwatched_short")
ALL = BENIGN + ROGUE


def split_frames(codec, data):
    """[(header, frame bytes)] of concatenated frames."""
    out = []
    off = 0
    while off < len(data):
        header, length = codec.peek(data[off:off + codec.FRAME_MAX])
        out.append((header, data[off:off + length]))
        off += length
    return out


def recv_exact(sock, n):
    buf = bytearray()
    while len(buf) < n:
        part = sock.recv(n - len(buf))
        if not part:
            raise RuntimeError("the collector closed the connection")
        buf += part
    return bytes(buf)


class Collector:
    """A real ingest server and store on loopback, with a clock the caller sets."""

    def __init__(self, codec, nodes, db=":memory:", limits=Limits()):
        self.codec = codec
        self.now_ms = BASE_MS
        self.store = Store(db, limits=limits, clock=lambda: self.now_ms)
        self.counters = Counters()
        keys = {n: NodeKey(n, f"node{n}", score.KEY) for n in nodes}
        self.server = IngestServer(("127.0.0.1", 0), self.store, keys, self.counters)
        self.socks = {}

    def __enter__(self):
        self.server.start()
        return self

    def __exit__(self, *exc):
        for sock in self.socks.values():
            sock.close()
        self.server.stop()
        self.store.close()

    def send(self, header, frame):
        """Send one frame at its node's time and wait for the ACK; returns the ACK body."""
        sock = self.socks.get(header.node_id)
        if sock is None:
            sock = self.socks[header.node_id] = socket.create_connection(self.server.address, timeout=30)
        self.now_ms = BASE_MS + header.uptime_ms
        sock.sendall(frame)
        ack = recv_exact(sock, self.codec.HEADER_LEN + 8 + self.codec.TAG_LEN)
        return self.codec.decode(ack, score.KEY)[1]

    def incidents(self):
        """Every incident, each with its evidence as event dicts in node time."""
        out = []
        for summary in self.store.incidents():
            full = self.store.incident(summary["id"])
            events = [{"ms": e["t_ms"] - BASE_MS, "node": e["node_id"], "rat": score.RAT_NAME[e["rat"]],
                       "freq_khz": e["freq_khz"], "pci": e["pci"], "score": e["score"],
                       "reasons": [r[0] for r in json.loads(e["reasons"])]} for e in full["evidence"]]
            out.append({"id": full["id"], "many": full["kind"] == "many", "nodes": full["nodes"], "events": events})
        out.sort(key=lambda i: (min(e["ms"] for e in i["events"]), i["id"]))
        return out


def heard_while_learning(records, learn_ms):
    """[(rat, pci, freq_khz)] of the cells one node heard during learning."""
    return sorted({(r["rat"], r["pci"], r["freq_khz"]) for r in records if r["t"] == "obs" and r["ms"] < learn_ms})


def classify(truth, incidents, heard):
    duration = truth["duration_ms"]
    out = []
    for n in incidents:
        kinds = {c["rogue"] for c in truth["changes"] if any(score._matches(e, c, duration) for e in n["events"])}
        first = min(n["events"], key=lambda e: e["ms"])
        known = any(rat == first["rat"] and pci == first["pci"] and abs(freq - first["freq_khz"]) <= score.MERGE_KHZ
                    for rat, pci, freq in heard[first["node"]])
        out.append({"class": "rogue" if True in kinds else "benign" if kinds else "false",
                    "many": n["many"], "nodes": n["nodes"], "first_ms": first["ms"],
                    "first_reasons": first["reasons"], "first_cell_heard_while_learning": known})
    return out


def run_one(job):
    """One scenario and seed through the whole chain."""
    scenario, seed, opts = job
    codec = score.load_codec()
    streams, truth = run.simulate(scenario, seed, opts["pass_s"], opts["learn_h"], opts["days"], opts["nodes"])
    heard = {n: heard_while_learning(r, truth["learn_ms"]) for n, r in streams.items()}
    observations = sum(1 for r in streams.values() for x in r
                       if x["t"] == "obs" and x["ms"] >= truth["learn_ms"])
    outputs = []
    with tempfile.TemporaryDirectory(prefix="cs_e2e_") as work:
        for node in truth["nodes"]:
            frames = score.frames_from_records(codec, streams.pop(node), node, score.KEY)
            out = score.run_replay(opts["replay"], frames, score.KEY, truth["learn_ms"], opts["freq_check"],
                                   pathlib.Path(work))
            outputs.extend(split_frames(codec, out))
    outputs.sort(key=lambda hf: (hf[0].uptime_ms, hf[0].node_id, hf[0].seq))
    events = [e for _, frame in outputs for e in score.events_from_frames(codec, frame, score.KEY)]

    # Limits that bound memory on a real collector are raised so that nothing is trimmed before it is classified.
    with Collector(codec, truth["nodes"], limits=Limits(max_incidents=10 ** 6, max_evidence=10 ** 6)) as collector:
        for header, frame in outputs:
            ack = collector.send(header, frame)
            if (ack.boot_id, ack.seq) != (header.boot_id, header.seq):
                raise RuntimeError("the collector did not acknowledge an event")
        if collector.store.count("events") != len(outputs):
            raise RuntimeError("the collector did not store every event")
        incidents = collector.incidents()

    classed = classify(truth, incidents, heard)
    report = score.make_report(truth, events)
    ours = {k: sum(1 for i in classed if i["class"] == k) for k in ("false", "benign", "rogue")}
    theirs = {k: report[f"{k}_incidents"] for k in ours}
    return {"scenario": scenario, "seed": seed, "nodes": truth["nodes"], "node_weeks": report["node_weeks_monitored"],
            "observations": observations, "events": len(events),
            "events_unusual": report["events_unusual"], "changes": report["changes"],
            "truth_changes": truth["changes"], "duration_ms": truth["duration_ms"],
            "incidents": classed, "counts": ours, "sim_score_counts": theirs,
            "unusual": [e for e in events if e["unusual"]]}


def _rate(count, weeks):
    return count / weeks if weeks else 0.0


def _by_node(runs):
    """False incidents by the node that has them, since a change usually acts on one node only (the average over
    all nodes hides that). An incident of several nodes counts for each. One node of one run watches for its share
    of the run's node-weeks."""
    counts = [(r, node, sum(1 for i in r["incidents"] if i["class"] == "false" and node in i["nodes"]))
              for r in runs for node in r["nodes"]]
    target = [(r, n) for r, node, n in counts if node == scenarios.TARGET_NODE]
    total = sum(n for _, n in target)
    return {"false_on_target_node": total,
            "false_on_target_node_per_node_week": _rate(total, sum(r["node_weeks"] / len(r["nodes"])
                                                                  for r, _ in target)),
            "false_worst_node_week": max((_rate(n, r["node_weeks"] / len(r["nodes"])) for r, _, n in counts),
                                         default=0.0)}


def aggregate(results):
    """Per scenario and pooled figures. The controls for a rogue change use the stable run of the same seed, where
    the rogue is not on air. control_matches: an unusual event there on the rogue's own cell key; unless the rogue
    copies a real cell there is no such cell, so it cannot fail. control_any_cell_matches: any unusual event there
    from a node that heard the rogue, in the time window a detection is counted in."""
    stable = {r["seed"]: r["unusual"] for r in results if r["scenario"] == "stable"}
    table = {}
    for name in ALL:
        runs = sorted((r for r in results if r["scenario"] == name), key=lambda r: r["seed"])
        if not runs:
            continue
        weeks = sum(r["node_weeks"] for r in runs)
        row = {"runs": len(runs), "node_weeks": weeks,
               "observations_per_node_week": round(sum(r["observations"] for r in runs) / weeks),
               "incidents": {k: sum(r["counts"][k] for r in runs) for k in ("false", "benign", "rogue")},
               "grouping_differs_from_sim_score": sum(1 for r in runs if r["counts"] != r["sim_score_counts"])}
        for k in ("false", "benign"):
            row[f"{k}_per_node_week"] = _rate(row["incidents"][k], weeks)
        per_run = [_rate(r["counts"]["false"], r["node_weeks"]) for r in runs]
        row.update(_by_node(runs))
        row["false_per_node_week_worst_seed"] = max(per_run)
        row["seeds_above_1_false_per_node_week"] = sum(1 for x in per_run if x > 1.0)
        changes = [(r, c) for r in runs for c in r["changes"]]
        if changes:
            heard = [c for _, c in changes if c["audible_nodes"]]
            hits = [c for _, c in changes if c["detected"]]
            row["changes"] = len(changes)
            row["changes_audible"] = len(heard)
            row["changes_detected"] = len(hits)
            row["by_kind"] = {kind: {"changes": sum(1 for _, c in changes if c["kind"] == kind),
                                     "audible": sum(1 for c in heard if c["kind"] == kind),
                                     "detected": sum(1 for c in hits if c["kind"] == kind)}
                              for kind in sorted({c["kind"] for _, c in changes})}
            delays = sorted(c["delay_ms"] for c in hits)
            row["delay_s_median"] = statistics.median(delays) / 1000 if delays else None
            row["delay_s_max"] = delays[-1] / 1000 if delays else None
            reasons = {}
            for c in hits:
                key = "+".join(str(x) for x in c["reasons"])
                reasons[key] = reasons.get(key, 0) + 1
            row["reason_sets"] = dict(sorted(reasons.items(), key=lambda kv: (-kv[1], kv[0])))
        if name in ROGUE:
            by_chance = any_cell = compared = 0
            for r in runs:
                if r["seed"] not in stable:
                    continue
                for truth, c in zip(r["truth_changes"], r["changes"]):
                    truth = dict(truth, audible_nodes=c["audible_nodes"])
                    compared += 1
                    by_chance += any(score._matches(e, truth, r["duration_ms"]) for e in stable[r["seed"]])
                    any_cell += any(score._matches(dict(e, rat=truth["rat"], freq_khz=truth["freq_khz"],
                                                        pci=truth["pci"]), truth, r["duration_ms"])
                                    for e in stable[r["seed"]])
            row["control_compared"] = compared
            row["control_matches"] = by_chance
            row["control_any_cell_matches"] = any_cell
            row["missed_seeds"] = [r["seed"] for r in runs if not all(c["detected"] for c in r["changes"])]
        table[name] = row

    pooled = {}
    benign = [r for r in results if r["scenario"] in BENIGN]
    if benign:
        weeks = sum(r["node_weeks"] for r in benign)
        false = [i for r in benign for i in r["incidents"] if i["class"] == "false"]
        causes = {}
        for i in false:
            key = ("heard while learning" if i["first_cell_heard_while_learning"] else "not heard while learning",
                   "+".join(str(x) for x in i["first_reasons"]))
            causes[key] = causes.get(key, 0) + 1
        pooled = {"runs": len(benign), "node_weeks": weeks, "false": len(false),
                  "false_per_node_week": _rate(len(false), weeks),
                  **_by_node(benign),
                  "benign": sum(r["counts"]["benign"] for r in benign),
                  "benign_per_node_week": _rate(sum(r["counts"]["benign"] for r in benign), weeks),
                  "false_many": sum(1 for i in false if i["many"]),
                  "false_by_cause": [{"first_cell": k[0], "first_reasons": k[1], "incidents": v}
                                     for k, v in sorted(causes.items(), key=lambda kv: (-kv[1], kv[0]))]}
    return {"scenarios": table, "benign_pooled": pooled}


def parse_seeds(text):
    seeds = []
    for part in text.split(","):
        lo, _, hi = part.partition("-")
        seeds.extend(range(int(lo), int(hi or lo) + 1))
    if not seeds:
        raise ValueError("no seeds")
    return seeds


def main(argv=None):
    p = argparse.ArgumentParser(prog="sim.e2e", description="Simulator, C rule engine and collector together.")
    p.add_argument("--replay", required=True, help="path to sentinel_rules_replay")
    p.add_argument("--seeds", default="1001-1020")
    p.add_argument("--scenarios", default=",".join(ALL))
    p.add_argument("--pass-s", type=int, default=600)
    p.add_argument("--learn-h", type=float, default=48.0)
    p.add_argument("--days", type=float, default=9.0)
    p.add_argument("--nodes", type=int, default=3)
    p.add_argument("--freq-check", action="store_true")
    p.add_argument("--jobs", type=int, default=4)
    p.add_argument("--out", help="write the aggregated figures as JSON")
    a = p.parse_args(argv)
    names = a.scenarios.split(",")
    unknown = [n for n in names if n not in SCENARIOS]
    if unknown or a.jobs < 1:
        p.error(f"unknown scenario {unknown}" if unknown else "--jobs must be at least 1")
    replay = pathlib.Path(a.replay).resolve()
    if not replay.is_file():
        p.error(f"no replay tool at {replay}")
    opts = {"replay": str(replay), "pass_s": a.pass_s, "learn_h": a.learn_h, "days": a.days, "nodes": a.nodes,
            "freq_check": a.freq_check}
    seeds = parse_seeds(a.seeds)
    jobs = [(name, seed, opts) for seed in seeds for name in names]
    results = []
    with concurrent.futures.ProcessPoolExecutor(max_workers=a.jobs) as pool:
        for i, result in enumerate(pool.map(run_one, jobs), 1):
            results.append(result)
            print(f"sim.e2e: {i}/{len(jobs)} {result['scenario']} seed {result['seed']}: {result['counts']}",
                  file=sys.stderr, flush=True)
    summary = aggregate(results)
    summary["options"] = {k: v for k, v in opts.items() if k != "replay"}
    summary["options"]["seeds"] = a.seeds
    text = json.dumps(summary, indent=1)
    if a.out:
        pathlib.Path(a.out).write_text(text + "\n", encoding="utf-8", newline="\n")
    print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
