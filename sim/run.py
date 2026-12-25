# SPDX-License-Identifier: AGPL-3.0-or-later
"""py -3 -m sim.run --scenario NAME --seed N --out DIR

Writes DIR/node<id>.jsonl (docs/ARCHITECTURE.md section 6.6) and DIR/truth.json. The same arguments give the
same bytes.

Time: a node normally does one plan cycle every 30 s (watch list, then one slice; section 4.1, assumed). To
keep week-long runs small, one pass every --pass-s seconds does the watch list and a whole discovery round
instead, so a simulated node looks far less often than a real one. Around each change (10 min before it to
2 h after it starts) the 30 s cycle is simulated. Where it takes over from the passes, each node's place in the
discovery rotation and the time to its next slow sweep are drawn at random. --pass-s 30 simulates the 30 s cycle
throughout.
"""
import argparse
import json
import pathlib
import random
import sys

from sim import scanner
from sim.city import City
from sim.radio import Receiver
from sim.scenarios import SCENARIOS

H = 3600000
CYCLE_MS = 30000                        # assumed (ARCHITECTURE.md 4.1)
SLOW_PERIOD_MS = 2700000                # CS_PLAN_SLOW_PERIOD_MS
WATCH_MAX = 32                          # CS_PLAN_WATCH_MAX
FOCUS_BEFORE_MS = 600000
FOCUS_AFTER_MS = 2 * H
SLOW_BANDS = (25, 66, 30, 41)


class NodeRun:
    """One node's scan schedule."""

    def __init__(self, seed, city, node):
        self.city = city
        self.scanner = scanner.Scanner(Receiver(seed, node), random.Random(f"{seed}/scan/{node.node_id}"))
        self.records = []
        self.watch = set()
        self.scan_id = 0
        self.discovery = scanner.discovery_slices()
        self.slow = [("lte", s) for s in scanner.slow_slices()] + [("nr", b) for b in SLOW_BANDS]
        self.next_slice = 0
        self.slow_queue = []
        self.slow_due_ms = None         # set after the first discovery round
        self.phase = random.Random(f"{seed}/phase/{node.node_id}")
        self.thinned = False            # the last pass was a thinned one

    def _emit(self, observations, coverages):
        for o in observations:
            if o["rat"] == "lte" and len(self.watch) < WATCH_MAX:
                self.watch.add(o["freq_khz"])
        self.records.extend(observations)
        self.records.extend(coverages)

    def watch_step(self, t_ms):
        if not self.watch:
            return
        self.scan_id += 1
        self._emit(*self.scanner.scan_watch(self.city.cells, sorted(self.watch), t_ms, self.scan_id))

    def step(self, what, t_ms):
        rat, arg = what
        self.scan_id += 1
        if rat == "lte":
            obs, cov = self.scanner.scan_lte(self.city.cells, [arg], t_ms, self.scan_id)
        else:
            obs, cov = self.scanner.scan_nr(self.city.cells, arg, t_ms, self.scan_id)
        self._emit(obs, [cov])

    def start_slow_if_due(self, t_ms):
        if self.slow_due_ms is not None and t_ms >= self.slow_due_ms and not self.slow_queue:
            self.slow_queue = list(self.slow)
            self.slow_due_ms = t_ms + SLOW_PERIOD_MS

    def round_done(self, t_ms):
        if self.slow_due_ms is None:
            self.slow_due_ms = t_ms

    def cycle(self, t_ms):
        """One real plan cycle: the watch list, then one other step."""
        self.watch_step(t_ms)
        self.start_slow_if_due(t_ms)
        if self.slow_queue:
            self.step(self.slow_queue.pop(0), t_ms + CYCLE_MS // 2)
            return
        self.step(("lte", self.discovery[self.next_slice]), t_ms + CYCLE_MS // 2)
        self.next_slice += 1
        if self.next_slice == len(self.discovery):
            self.next_slice = 0
            self.round_done(t_ms + CYCLE_MS)

    def thinned_pass(self, t_ms, span_ms):
        """The watch list, a whole discovery round and, when due, a whole slow sweep, spread over span_ms."""
        self.watch_step(t_ms)
        self.start_slow_if_due(t_ms)
        steps = [("lte", s) for s in self.discovery] + self.slow_queue
        self.slow_queue = []
        for i, what in enumerate(steps):
            self.step(what, t_ms + (i + 1) * span_ms // (len(steps) + 1))
        self.next_slice = 0
        self.round_done(t_ms + span_ms)

    def resume_cycles(self, t_ms):
        """A thinned pass ends with a whole round, which would start every cycle-by-cycle stretch at the same
        place. A real node's rotation is not aligned with a transmitter, so the place in it is drawn here."""
        self.next_slice = self.phase.randrange(len(self.discovery))
        if self.slow_due_ms is not None:
            since = self.phase.randrange(SLOW_PERIOD_MS)        # since the latest sweep began
            self.slow_queue = self.slow[since // CYCLE_MS:]     # empty once that sweep is over
            self.slow_due_ms = t_ms + SLOW_PERIOD_MS - since

    def run(self, duration_ms, pass_ms, focus):
        t = (self.scanner.rx.node.node_id - 1) * 7000     # nodes did not boot together
        while t + CYCLE_MS <= duration_ms:
            if pass_ms <= CYCLE_MS or any(lo <= t < hi for lo, hi in focus):
                if self.thinned:
                    self.thinned = False
                    self.resume_cycles(t)
                self.cycle(t)
                t += CYCLE_MS
                continue
            span = min([pass_ms, duration_ms - t] + [lo - t for lo, _ in focus if lo > t])
            self.thinned_pass(t, span)
            self.thinned = True
            t += span
        return self.records


def simulate(scenario, seed, pass_s=600, learn_h=48.0, days=9.0, nodes=3):
    """(streams, truth): streams maps node id to its records, without ground-truth keys."""
    if scenario not in SCENARIOS:
        raise ValueError(f"unknown scenario {scenario!r}")
    learn_ms = int(learn_h * H)
    duration_ms = int(days * 24 * H)
    if nodes < 1 or pass_s < 1 or learn_ms < 0 or duration_ms - learn_ms < 2 * H:
        raise ValueError("need at least one node, pass_s >= 1 and two hours after learning")
    city = City(seed, nodes)
    rng = random.Random(f"{seed}/scenario/{scenario}")
    latest = max(H, min(48 * H, (duration_ms - learn_ms) // 3))
    t_change = learn_ms + rng.randrange(H, latest + 1)
    changes = SCENARIOS[scenario](city, rng, t_change, duration_ms)

    focus = sorted({(c["on_ms"] - FOCUS_BEFORE_MS,
                     min(c["off_ms"], c["on_ms"] + FOCUS_AFTER_MS) + FOCUS_BEFORE_MS) for c in changes})
    streams = {n.node_id: NodeRun(seed, city, n).run(duration_ms, int(pass_s * 1000), focus) for n in city.nodes}

    for change in changes:
        uids, mode = set(change.pop("_uids")), change.pop("_mode")
        if mode == "set":
            continue
        for node_id, records in streams.items():
            if any(r.get("_uid") in uids
                   and (r["ms"] < change["on_ms"] if mode == "vanish" else r["ms"] >= change["on_ms"])
                   for r in records):
                change["audible_nodes"].append(node_id)
    for records in streams.values():
        for r in records:
            r.pop("_uid", None)

    truth = {"scenario": scenario, "seed": seed, "learn_ms": learn_ms, "duration_ms": duration_ms,
             "nodes": [n.node_id for n in city.nodes], "changes": changes, "pass_s": pass_s,
             "node_positions_m": {str(n.node_id): [round(n.x), round(n.y)] for n in city.nodes}}
    return streams, truth


def write(out_dir, streams, truth):
    out = pathlib.Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    for node_id, records in streams.items():
        with open(out / f"node{node_id}.jsonl", "w", encoding="utf-8", newline="\n") as f:
            for r in records:
                f.write(json.dumps(r, separators=(",", ":")))
                f.write("\n")
    with open(out / "truth.json", "w", encoding="utf-8", newline="\n") as f:
        json.dump(truth, f, indent=1)
        f.write("\n")


def main(argv=None):
    p = argparse.ArgumentParser(prog="sim.run", description="Simulate scan results for a made-up city.")
    p.add_argument("--scenario", required=True, choices=sorted(SCENARIOS))
    p.add_argument("--seed", required=True, type=int)
    p.add_argument("--out", required=True)
    p.add_argument("--pass-s", type=int, default=600, help="seconds between passes away from a change")
    p.add_argument("--learn-h", type=float, default=48.0)
    p.add_argument("--days", type=float, default=9.0)
    p.add_argument("--nodes", type=int, default=3)
    a = p.parse_args(argv)
    try:
        streams, truth = simulate(a.scenario, a.seed, a.pass_s, a.learn_h, a.days, a.nodes)
        write(a.out, streams, truth)
    except (ValueError, OSError) as e:
        print(f"sim.run: {e}", file=sys.stderr)
        return 1
    print(f"sim.run: {a.scenario} seed {a.seed}: " +
          ", ".join(f"node {n} {len(r)} records" for n, r in streams.items()) +
          f", {len(truth['changes'])} changes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
