# SPDX-License-Identifier: AGPL-3.0-or-later
"""py -3 -m sim.score DIR --replay PATH

Turns each DIR/node<id>.jsonl into frames with tools/cell_record.py, runs the replay tool on them, forms
incidents as docs/ARCHITECTURE.md section 6.5 describes and compares them with DIR/truth.json. Prints JSON.

Where section 6.5 leaves a choice (assumed here):
 - "within 48 h" is counted from the latest event already in the incident.
 - A group of five or more cells also takes the node's events that follow within 10 min of one in it (as
   collector/store.py does), and later events of its cells for 48 h, like any incident.
A change is matched by an event on its (rat, PCI, frequency within 300 kHz) from a node that could hear it,
between its start and 24 h after its end. A false incident matches no change. Incidents that match only benign
changes are counted separately, not as false.
"""
import argparse
import functools
import importlib.util
import inspect
import json
import pathlib
import subprocess
import sys
import tempfile

H = 3600000
WEEK_MS = 7 * 24 * H
MERGE_KHZ = 300
SAME_MS = 48 * H
MANY_MS = 600000
MANY_CELLS = 5
GRACE_MS = 24 * H
EVT_UNUSUAL = 0x01              # CS_EVT_UNUSUAL
RAT_CODE = {"lte": 1, "nr": 2}  # CS_RAT_*
RAT_NAME = {v: k for k, v in RAT_CODE.items()}
OBS_FLAGS = (("mib", 0x0001), ("sib1", 0x0002), ("precise", 0x0004), ("barred", 0x0008), ("weak", 0x0010),
             ("sib1_no_mem", 0x0020))
COV_FLAGS = (("stopped_early", 0x01), ("table_full", 0x02), ("xtal_known", 0x04))
KEY = bytes(range(32))          # the simulation's own key: the golden-vector key, not a secret
CODEC_PATH = pathlib.Path(__file__).resolve().parents[1] / "tools" / "cell_record.py"


def load_codec(path=CODEC_PATH):
    spec = importlib.util.spec_from_file_location("cs_sim_cell_record", path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


@functools.lru_cache(maxsize=32)
def _parameters(cls):
    """Asked once per class: inspect.signature is most of the encoding time otherwise."""
    return frozenset(inspect.signature(cls).parameters)


def _make(cls, **values):
    """Construct a codec record, giving it those of the values its constructor takes (nplmn may be derived)."""
    wanted = _parameters(cls)
    return cls(**{k: v for k, v in values.items() if k in wanted})


def _flags(record, table):
    return sum(bit for name, bit in table if record[name])


def _body(codec, r):
    if r["t"] == "obs":
        plmn = [_make(codec.Plmn, mcc=a, mnc=b, mnc_digits=c) for a, b, c in r["plmns"]]
        values = {k: r[k] for k in ("scan_id", "freq_khz", "pci", "layout", "nprb", "ports", "rx_gain", "sib_band",
                                    "signal_cdb", "snr_cdb", "cfo_hz", "xtal_ppb", "tac", "cell_id", "nr_scs_khz",
                                    "nr_kssb", "nr_coreset0", "nr_ss0", "nr_ssb")}
        return codec.OBSERVATION, _make(codec.Observation, rat=RAT_CODE[r["rat"]], flags=_flags(r, OBS_FLAGS),
                                        plmn=plmn, nplmn=len(plmn), **values)
    values = {k: r[k] for k in ("scan_id", "duration_ms", "xtal_ppb", "points", "not_tunable", "no_capture",
                                "cells", "rx_gain")}
    ranges = [(lo, hi) for lo, hi in r["ranges"]]
    return codec.COVERAGE, _make(codec.Coverage, start_uptime_ms=r["start_ms"], rat=RAT_CODE[r["rat"]],
                                 flags=_flags(r, COV_FLAGS), ranges=ranges, nranges=len(ranges), **values)


def frames_from_records(codec, records, node_id, key):
    """The observation and coverage records of one node, in order, as concatenated frames."""
    out = []
    seq = 0
    for r in records:
        if r.get("t") not in ("obs", "cov"):
            continue
        kind, body = _body(codec, r)
        header = _make(codec.Header, type=kind, node_id=node_id, boot_id=1, seq=seq, uptime_ms=r["ms"])
        out.append(codec.encode(header, body, key))
        seq += 1
    return b"".join(out)


def events_from_frames(codec, data, key):
    events = []
    off = 0
    while off < len(data):
        _, length = codec.peek(data[off:off + codec.FRAME_MAX])
        header, body = codec.decode(data[off:off + length], key)
        off += length
        if header.type != codec.EVENT:
            continue
        events.append({"ms": header.uptime_ms, "node": header.node_id, "rat": RAT_NAME[body.rat],
                       "freq_khz": body.freq_khz, "pci": body.pci, "unusual": bool(body.flags & EVT_UNUSUAL),
                       "score": body.score, "reasons": [x.code for x in body.reasons]})
    return events


def _same_cell(a, b):
    return a["rat"] == b["rat"] and a["pci"] == b["pci"] and abs(a["freq_khz"] - b["freq_khz"]) <= MERGE_KHZ


def _distinct(events):
    cells = []
    for e in events:
        if not any(_same_cell(e, c) for c in cells):
            cells.append(e)
    return cells


def _mass_groups(events):
    """Events of one node (in time order) that show MANY_CELLS different cells within MANY_MS."""
    groups = []
    i = 0
    while i < len(events):
        j = i
        while j < len(events) and events[j]["ms"] - events[i]["ms"] <= MANY_MS:
            j += 1
        if len(_distinct(events[i:j])) >= MANY_CELLS:
            while j < len(events) and events[j]["ms"] - events[j - 1]["ms"] <= MANY_MS:
                j += 1
            groups.append(events[i:j])
            i = j
        else:
            i += 1
    return groups


def form_incidents(events):
    """Incidents from the unusual events of all nodes."""
    events = sorted((e for e in events if e["unusual"]), key=lambda e: (e["ms"], e["node"], e["freq_khz"], e["pci"]))
    group_of = {}
    for node in sorted({e["node"] for e in events}):
        for group in _mass_groups([e for e in events if e["node"] == node]):
            for e in group:
                group_of[id(e)] = group
    incidents = []
    by_group = {}
    for e in events:
        group = group_of.get(id(e))
        if group is not None:
            incident = by_group.get(id(group))
            if incident is None:
                incident = by_group[id(group)] = {"many": True, "events": [], "last_ms": e["ms"]}
                incidents.append(incident)
        else:
            incident = next((n for n in reversed(incidents) if e["ms"] - n["last_ms"] <= SAME_MS
                             and any(_same_cell(e, x) for x in n["events"])), None)
            if incident is None:
                incident = {"many": False, "events": [], "last_ms": e["ms"]}
                incidents.append(incident)
        incident["events"].append(e)
        incident["last_ms"] = e["ms"]
    for n in incidents:
        n["first_ms"] = n["events"][0]["ms"]
        n["nodes"] = sorted({e["node"] for e in n["events"]})
        n["reasons"] = sorted({r for e in n["events"] for r in e["reasons"]})
        n["cells"] = [(e["rat"], e["freq_khz"], e["pci"]) for e in _distinct(n["events"])]
    return incidents


def _matches(event, change, duration_ms):
    if not _same_cell(event, change) or event["node"] not in change["audible_nodes"]:
        return False
    end = duration_ms if change["off_ms"] >= duration_ms else change["off_ms"] + GRACE_MS
    return change["on_ms"] <= event["ms"] <= end


def make_report(truth, events):
    duration = truth["duration_ms"]
    unusual = sorted((e for e in events if e["unusual"]), key=lambda e: e["ms"])
    incidents = form_incidents(unusual)
    changes = []
    for c in truth["changes"]:
        hits = [e for e in unusual if _matches(e, c, duration)]
        changes.append({"id": c["id"], "kind": c["kind"], "rogue": c["rogue"], "audible_nodes": c["audible_nodes"],
                        "detected": bool(hits), "delay_ms": hits[0]["ms"] - c["on_ms"] if hits else None,
                        "reasons": sorted({r for e in hits for r in e["reasons"]})})
    counts = {"false": 0, "benign": 0, "rogue": 0}
    false_list = []
    for n in incidents:
        kinds = {c["rogue"] for c in truth["changes"] if any(_matches(e, c, duration) for e in n["events"])}
        kind = "rogue" if True in kinds else "benign" if kinds else "false"
        counts[kind] += 1
        if kind == "false":
            false_list.append({"first_ms": n["first_ms"], "nodes": n["nodes"], "reasons": n["reasons"],
                               "many": n["many"], "cells": [list(c) for c in n["cells"][:8]]})
    monitored = len(truth["nodes"]) * (duration - truth["learn_ms"]) / WEEK_MS
    return {"scenario": truth["scenario"], "seed": truth["seed"], "changes": changes,
            "events_unusual": len(unusual), "incidents": len(incidents),
            "many_incidents": sum(1 for n in incidents if n["many"]),
            "false_incidents": counts["false"], "benign_incidents": counts["benign"],
            "rogue_incidents": counts["rogue"],
            "false_per_node_week": counts["false"] / monitored if monitored > 0 else None,
            "false_or_benign_per_node_week": (counts["false"] + counts["benign"]) / monitored if monitored > 0 else None,
            "node_weeks_monitored": monitored,
            "node_weeks_simulated": len(truth["nodes"]) * duration / WEEK_MS,
            "false_incident_list": false_list[:50]}


def run_replay(tool, frames, key, learn_ms, freq_check, work):
    """Run sentinel_rules_replay IN OUT KEYHEX LEARN_MS and return OUT."""
    source, sink = work / "in.bin", work / "out.bin"
    source.write_bytes(frames)
    sink.unlink(missing_ok=True)
    args = [str(tool), str(source), str(sink), key.hex(), str(learn_ms)] + (["--freq-check"] if freq_check else [])
    done = subprocess.run(args, capture_output=True, text=True, timeout=600, check=False)
    if done.returncode != 0:
        raise RuntimeError(f"replay tool exit {done.returncode}: {done.stderr.strip()}")
    return sink.read_bytes()


def score_dir(directory, tool, freq_check=False, codec=None):
    directory = pathlib.Path(directory)
    codec = codec or load_codec()
    truth = json.loads((directory / "truth.json").read_text(encoding="utf-8"))
    events = []
    observations = 0
    with tempfile.TemporaryDirectory() as work:
        for node in truth["nodes"]:
            with open(directory / f"node{node}.jsonl", encoding="utf-8") as f:
                records = [json.loads(line) for line in f if line.strip()]
            observations += sum(1 for r in records if r["t"] == "obs" and r["ms"] >= truth["learn_ms"])
            frames = frames_from_records(codec, records, node, KEY)
            out = run_replay(tool, frames, KEY, truth["learn_ms"], freq_check, pathlib.Path(work))
            events.extend(events_from_frames(codec, out, KEY))
    report = make_report(truth, events)
    # How much the node looked: a real one makes about 200,000 cell evaluations a week (section 4.4, assumed).
    weeks = report["node_weeks_monitored"]
    report["observations_per_node_week"] = round(observations / weeks) if weeks > 0 else None
    report["pass_s"] = truth.get("pass_s")
    return report


def main(argv=None):
    p = argparse.ArgumentParser(prog="sim.score", description="Score the rule engine on a simulated run.")
    p.add_argument("dir")
    p.add_argument("--replay", required=True, help="path to sentinel_rules_replay")
    p.add_argument("--freq-check", action="store_true")
    a = p.parse_args(argv)
    try:
        report = score_dir(a.dir, pathlib.Path(a.replay).resolve(), a.freq_check)
    except (OSError, RuntimeError, ValueError, KeyError, NotImplementedError, subprocess.TimeoutExpired) as e:
        print(f"sim.score: {type(e).__name__}: {e}", file=sys.stderr)
        return 1
    print(json.dumps(report, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
