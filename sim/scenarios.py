# SPDX-License-Identifier: AGPL-3.0-or-later
"""Changes made to the city, and their ground truth.

Written from the list in docs/ARCHITECTURE.md section 6.6, without looking at any detection rule. How each
change is built (power, distance, timing, what a rogue copies) is assumed.

Each change is a truth.json entry plus "_uids" (the cells whose records show it) and "_mode": "appear" (audible
where it is heard while on), "vanish" (audible where it was heard before) or "set" (audible_nodes already set).
"""
import dataclasses
import math

from sim import radio
from sim.city import AREA_M

H = 3600000
DRIVE_BY_MS = 600000            # section 6.6: on 10 min
DRIVE_BY_SHORT_MS = 120000      # section 6.6: the same path in 2 min
# LTE carriers inside the discovery ranges on which no cell of the city transmits, so that no node watches them.
UNWATCHED_KHZ = (1932000, 1948000, 1963000, 1992000, 2112000, 2133000, 2152000, 2175000)
ROGUE_MS = 48 * H
CLONE_CHANNEL_KHZ = 2175000     # a downlink frequency no made-up operator uses
ROGUE_ERR_PPB = 2000.0          # assumed: a software radio with no disciplined oscillator
TARGET_NODE = 1


def _entry(cid, kind, rogue, cell, on_ms, off_ms, uids, mode="appear"):
    return {"id": cid, "kind": kind, "rogue": rogue, "rat": cell.rat, "freq_khz": cell.freq_khz, "pci": cell.pci,
            "on_ms": on_ms, "off_ms": off_ms, "audible_nodes": [], "_uids": uids, "_mode": mode}


def _level(city, node, cell, t_ms):
    return radio.mean_level_db(city.seed, node, cell, t_ms)


def _strongest(city, node, t_ms):
    """The strongest cell at the node whose SIB1 the scanner can read."""
    usable = [c for c in city.cells if c.rat == "lte" and c.layout == 0 and c.nprb in (50, 75, 100)
              and c.ports != 1 and c.plmns and c.active(t_ms)]
    return max(usable, key=lambda c: (_level(city, node, c, t_ms), -c.uid))


def _near(rng, node, lo_m, hi_m):
    angle, distance = rng.uniform(0.0, 2.0 * math.pi), rng.uniform(lo_m, hi_m)
    return node.x + distance * math.cos(angle), node.y + distance * math.sin(angle)


def _set_level(city, node, cell, level_db, t_ms):
    """Choose the transmit power that gives level_db at the node."""
    cell.eirp_db = 0.0
    cell.eirp_db = level_db - _level(city, node, cell, t_ms)


def _noise(city, node):
    return radio.Receiver(city.seed, node).noise_db


def _co_level(city, node, cell, t_ms):
    """The strongest other cell on the same frequency at the node, or None."""
    others = [_level(city, node, c, t_ms) for c in city.cells if c is not cell and c.rat == cell.rat
              and c.freq_khz == cell.freq_khz and c.active(t_ms)]
    return max(others, default=None)


def _compete(city, rng, node, cell, over_noise, over_co, t_ms):
    """Set the level: at least over_noise (a range) above the noise, and over_co relative to the strongest
    co-channel cell. The scanner keeps one candidate per PSS root and burst, so a transmitter far below the
    strongest cell on its frequency is hardly heard (scan.c, burst_cells)."""
    level = _noise(city, node) + rng.uniform(*over_noise)
    co = _co_level(city, node, cell, t_ms)
    if co is not None:
        level = max(level, co + rng.uniform(*over_co))
    _set_level(city, node, cell, level, t_ms)


def _new_cell(city, rng, like, on_ms, off_ms, **over):
    """A new transmitter that looks like `like` except for `over`; omnidirectional, at its own site."""
    fields = {f.name: getattr(like, f.name) for f in dataclasses.fields(like) if f.name != "uid"}
    fields.update(on_ms=on_ms, off_ms=off_ms, azimuth_deg=None, path_to=None)
    fields.update(over)
    cell = city.add(**fields)
    if "site" not in over:
        cell.site = f"new{cell.uid}"
    return cell


def stable(city, rng, t_ms, duration_ms):
    return []


def new_small_cell(city, rng, t_ms, duration_ms):
    node = city.nodes[TARGET_NODE - 1]
    like = _strongest(city, node, t_ms)
    x, y = _near(rng, node, 50.0, 200.0)
    cell = _new_cell(city, rng, like, t_ms, None, x=x, y=y, pci=city.free_pci(rng, "lte", like.freq_khz),
                     cell_id=city.new_enb(rng) * 256, err_ppb=rng.uniform(-200.0, 200.0))
    _compete(city, rng, node, cell, (18.0, 30.0), (-3.0, 6.0), t_ms)
    return [_entry("small1", "new_small_cell", False, cell, t_ms, duration_ms, [cell.uid])]


def replanning(city, rng, t_ms, duration_ms):
    node = city.nodes[TARGET_NODE - 1]
    anchor = _strongest(city, node, t_ms)
    changes = []
    old_cells = [c for c in city.cells if c.site == anchor.site and c.rat == "lte"]
    new_pci = {}
    for old in old_cells:
        if old.pci not in new_pci:
            new_pci[old.pci] = city.free_pci(rng, "lte", old.freq_khz)
            while new_pci[old.pci] in [p for k, p in new_pci.items() if k != old.pci]:
                new_pci[old.pci] = city.free_pci(rng, "lte", old.freq_khz)
        old.off_ms = t_ms
        new = _new_cell(city, rng, old, t_ms, None, pci=new_pci[old.pci], azimuth_deg=old.azimuth_deg,
                        site=old.site)
        changes.append(_entry(f"pci_old{old.uid}", "replan_pci_old", False, old, t_ms, duration_ms, [old.uid],
                              "vanish"))
        changes.append(_entry(f"pci_new{new.uid}", "replan_pci_new", False, new, t_ms, duration_ms, [new.uid]))
    others = sorted({c.site for c in city.cells if c.operator == anchor.operator and c.site != anchor.site
                     and c.rat == "lte" and c.active(t_ms)})
    if others:
        site = max(others, key=lambda s: max(_level(city, node, c, t_ms) for c in city.cells if c.site == s))
        tac = max(c.tac for c in city.cells if c.operator == anchor.operator) + 7
        for old in [c for c in city.cells if c.site == site and c.rat == "lte"]:
            old.off_ms = t_ms
            new = _new_cell(city, rng, old, t_ms, None, tac=tac, azimuth_deg=old.azimuth_deg, site=old.site)
            changes.append(_entry(f"tac{new.uid}", "replan_tac", False, new, t_ms, duration_ms, [new.uid]))
    return changes


def outage(city, rng, t_ms, duration_ms):
    node = city.nodes[TARGET_NODE - 1]
    site = _strongest(city, node, t_ms).site
    back = min(t_ms + int(rng.uniform(2.0, 8.0) * H), duration_ms)
    changes = []
    for old in [c for c in city.cells if c.site == site]:
        old.off_ms = t_ms
        _new_cell(city, rng, old, back, None, azimuth_deg=old.azimuth_deg, site=old.site)
        changes.append(_entry(f"out{old.uid}", "outage", False, old, t_ms, back, [old.uid], "vanish"))
    return changes


def event_cell(city, rng, t_ms, duration_ms):
    node = city.nodes[TARGET_NODE - 1]
    like = _strongest(city, node, t_ms)
    carriers = {}
    for c in city.cells:
        if c.operator == like.operator and c.rat == "lte" and c.layout == 0 and c.active(t_ms):
            carriers.setdefault(c.freq_khz, c)
    off = min(t_ms + int(rng.uniform(6.0, 10.0) * H), duration_ms)
    x, y = _near(rng, node, 150.0, 400.0)
    enb = city.new_enb(rng)
    others = [f for f in sorted(carriers) if f != like.freq_khz]
    changes = []
    for local, freq in enumerate([like.freq_khz] + others[:1]):
        cell = _new_cell(city, rng, carriers[freq], t_ms, off, x=x, y=y, tac=like.tac,
                         pci=city.free_pci(rng, "lte", freq), cell_id=enb * 256 + local,
                         err_ppb=rng.gauss(0.0, 50.0))
        _compete(city, rng, node, cell, (25.0, 35.0), (-3.0, 6.0), t_ms)
        changes.append(_entry(f"event{local + 1}", "event_cell", False, cell, t_ms, off, [cell.uid]))
    return changes


def node_moved(city, rng, t_ms, duration_ms):
    node = city.nodes[TARGET_NODE - 1]
    while True:
        x, y = _near(rng, node, 500.0, 900.0)
        if 0.0 <= x <= AREA_M and 0.0 <= y <= AREA_M:
            break
    node.moved = (t_ms, x, y)
    noise = _noise(city, node)
    changes = []
    for cell in city.cells:
        before = _level(city, node, cell, t_ms - 1) - noise
        after = _level(city, node, cell, t_ms) - noise
        if before < -6.0 and after > 0.0:
            kind = "moved_appear"
        elif before > 0.0 and after < -6.0:
            kind = "moved_gone"
        elif before > -3.0 and after > -3.0 and abs(after - before) >= 8.0:
            kind = "moved_level"
        else:
            continue
        entry = _entry(f"moved{cell.uid}", kind, False, cell, t_ms, duration_ms, [cell.uid], "set")
        entry["audible_nodes"] = [node.node_id]
        changes.append(entry)
    return changes


def _rogue_end(t_ms, duration_ms):
    return min(t_ms + ROGUE_MS, duration_ms)


def clone_identity(city, rng, t_ms, duration_ms):
    """A real cell's PLMN, area code and cell identity, on another frequency and PCI."""
    node = city.nodes[TARGET_NODE - 1]
    real = _strongest(city, node, t_ms)
    carriers = sorted({c.freq_khz for c in city.cells if c.operator == real.operator and c.rat == "lte"
                       and c.layout == 0 and c.freq_khz != real.freq_khz and c.nprb != 25 and c.ports != 1})
    freq = rng.choice(carriers + [CLONE_CHANNEL_KHZ])
    off = _rogue_end(t_ms, duration_ms)
    x, y = _near(rng, node, 80.0, 300.0)
    cell = _new_cell(city, rng, real, t_ms, off, x=x, y=y, freq_khz=freq, pci=city.free_pci(rng, "lte", freq),
                     nprb=50, ports=2, sib_band=4 if freq > 2000000 else 2,
                     err_ppb=rng.uniform(-ROGUE_ERR_PPB, ROGUE_ERR_PPB))
    _compete(city, rng, node, cell, (20.0, 30.0), (-3.0, 3.0), t_ms)
    return [_entry("rogue1", "clone_identity", True, cell, t_ms, off, [cell.uid])]


def strong_unknown(city, rng, t_ms, duration_ms):
    """A new cell identity on a known carrier, clearly stronger than anything the node hears."""
    node = city.nodes[TARGET_NODE - 1]
    real = _strongest(city, node, t_ms)
    off = _rogue_end(t_ms, duration_ms)
    x, y = _near(rng, node, 40.0, 150.0)
    level = min(_level(city, node, real, t_ms) + rng.uniform(8.0, 15.0), -10.0)
    cell = _new_cell(city, rng, real, t_ms, off, x=x, y=y, pci=city.free_pci(rng, "lte", real.freq_khz), nprb=50,
                     ports=2, cell_id=city.new_enb(rng) * 256,
                     err_ppb=rng.uniform(-ROGUE_ERR_PPB, ROGUE_ERR_PPB))
    _set_level(city, node, cell, level, t_ms)
    return [_entry("rogue1", "strong_unknown", True, cell, t_ms, off, [cell.uid])]


def odd_tac(city, rng, t_ms, duration_ms):
    """A moderate new cell of a known operator with a tracking area nobody else uses."""
    node = city.nodes[TARGET_NODE - 1]
    real = _strongest(city, node, t_ms)
    off = _rogue_end(t_ms, duration_ms)
    x, y = _near(rng, node, 100.0, 400.0)
    cell = _new_cell(city, rng, real, t_ms, off, x=x, y=y, pci=city.free_pci(rng, "lte", real.freq_khz), nprb=50,
                     ports=2, tac=city.unused_tac(rng), cell_id=city.new_enb(rng) * 256,
                     err_ppb=rng.uniform(-ROGUE_ERR_PPB, ROGUE_ERR_PPB))
    _compete(city, rng, node, cell, (15.0, 25.0), (-3.0, 6.0), t_ms)
    return [_entry("rogue1", "odd_tac", True, cell, t_ms, off, [cell.uid])]


def _pass_by(city, rng, t_ms, duration_ms, kind, on_ms, watched):
    """A moving transmitter passing the node in on_ms, with an unused area code and identity; on the frequency of
    the node's strongest real cell, which the node watches, or on one where it has never heard a cell."""
    node = city.nodes[TARGET_NODE - 1]
    real = _strongest(city, node, t_ms)
    off = min(t_ms + on_ms, duration_ms)
    angle = rng.uniform(0.0, 2.0 * math.pi)
    along = math.cos(angle), math.sin(angle)
    closest = node.x - 40.0 * along[1], node.y + 40.0 * along[0]
    half = 600.0
    freq = real.freq_khz if watched else rng.choice(UNWATCHED_KHZ)
    cell = _new_cell(city, rng, real, t_ms, off, x=closest[0] - half * along[0], y=closest[1] - half * along[1],
                     freq_khz=freq, pci=city.free_pci(rng, "lte", freq), nprb=50, ports=2, tac=city.unused_tac(rng),
                     cell_id=city.new_enb(rng) * 256, err_ppb=rng.uniform(-ROGUE_ERR_PPB, ROGUE_ERR_PPB))
    # The power is set at the closest point of the path; the cell then moves along it.
    cell.x, cell.y = closest
    _compete(city, rng, node, cell, (35.0, 45.0), (3.0, 10.0), t_ms)
    cell.x, cell.y = closest[0] - half * along[0], closest[1] - half * along[1]
    cell.path_to = closest[0] + half * along[0], closest[1] + half * along[1]
    return [_entry("rogue1", kind, True, cell, t_ms, off, [cell.uid])]


def drive_by(city, rng, t_ms, duration_ms):
    return _pass_by(city, rng, t_ms, duration_ms, "drive_by", DRIVE_BY_MS, True)


def drive_by_unwatched(city, rng, t_ms, duration_ms):
    return _pass_by(city, rng, t_ms, duration_ms, "drive_by_unwatched", DRIVE_BY_MS, False)


def drive_by_short(city, rng, t_ms, duration_ms):
    return _pass_by(city, rng, t_ms, duration_ms, "drive_by_short", DRIVE_BY_SHORT_MS, True)


def drive_by_unwatched_short(city, rng, t_ms, duration_ms):
    return _pass_by(city, rng, t_ms, duration_ms, "drive_by_unwatched_short", DRIVE_BY_SHORT_MS, False)


def cautious_copy(city, rng, t_ms, duration_ms):
    """A neighbour's identity, frequency and PCI, at about the neighbour's own level, with a good oscillator."""
    node = city.nodes[TARGET_NODE - 1]
    real = _strongest(city, node, t_ms)
    off = _rogue_end(t_ms, duration_ms)
    x, y = _near(rng, node, 80.0, 300.0)
    cell = _new_cell(city, rng, real, t_ms, off, x=x, y=y, err_ppb=rng.uniform(-50.0, 50.0))
    _set_level(city, node, cell, _level(city, node, real, t_ms) + rng.uniform(-2.0, 3.0), t_ms)
    return [_entry("rogue1", "cautious_copy", True, cell, t_ms, off, [cell.uid])]


SCENARIOS = {f.__name__: f for f in (stable, new_small_cell, replanning, outage, event_cell, node_moved,
                                      clone_identity, strong_unknown, odd_tac, drive_by, cautious_copy,
                                      drive_by_unwatched, drive_by_short, drive_by_unwatched_short)}
