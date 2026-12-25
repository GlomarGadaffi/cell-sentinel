# SPDX-License-Identifier: AGPL-3.0-or-later
"""A made-up city: operators, sites, cells and node positions.

Everything here is assumed. Nothing is a real network: PLMNs use MCC 001 or 999, and tracking area and
cell identities are random. Carriers lie inside the US downlink plan of components/scan_plan.
"""
import dataclasses
import random

AREA_M = 4000.0
SITES_PER_OPERATOR = 4
SECTORS = 3
MACRO_EIRP = 50.0       # relative dB, see sim/radio.py


@dataclasses.dataclass
class Cell:
    uid: int
    rat: str                    # "lte" or "nr"
    freq_khz: int
    pci: int
    layout: int = 0             # 0 FDD, 1 FDD extended CP, 2 TDD, 3 TDD extended CP
    nprb: int = 50
    ports: int = 2
    plmns: tuple = ()           # ((mcc, mnc, digits), ...)
    tac: int = 0
    cell_id: int = 0
    sib_band: int = 0
    barred: bool = False
    x: float = 0.0
    y: float = 0.0
    eirp_db: float = MACRO_EIRP
    azimuth_deg: float | None = None    # None: omnidirectional
    err_ppb: float = 0.0        # the cell's own carrier error; positive is high
    on_ms: int = 0
    off_ms: int | None = None   # None: stays on
    path_to: tuple | None = None        # (x, y) reached at off_ms, for a moving transmitter
    site: str = ""              # cells with one site name share their shadowing
    operator: str = ""
    nr_scs_khz: int = 0
    nr_kssb: int = 0
    nr_coreset0: int = 0
    nr_ss0: int = 0
    nr_beams: int = 1

    def active(self, t_ms):
        return self.on_ms <= t_ms and (self.off_ms is None or t_ms < self.off_ms)

    def position(self, t_ms):
        if self.path_to is None or self.off_ms is None:
            return self.x, self.y
        share = min(max((t_ms - self.on_ms) / (self.off_ms - self.on_ms), 0.0), 1.0)
        return self.x + share * (self.path_to[0] - self.x), self.y + share * (self.path_to[1] - self.y)

    @property
    def key(self):
        return self.rat, self.freq_khz, self.pci


@dataclasses.dataclass
class Node:
    node_id: int
    x: float
    y: float
    moved: tuple | None = None  # (t_ms, x, y)

    def position(self, t_ms):
        if self.moved is not None and t_ms >= self.moved[0]:
            return self.moved[1], self.moved[2]
        return self.x, self.y

    def epoch(self, t_ms):
        return 1 if self.moved is not None and t_ms >= self.moved[0] else 0


def gscn_khz(gscn):
    """SSB frequency of a sync raster point, as third_party/NoModem/apps/cell_scan/main/nr_scan.c does it."""
    n = (gscn + 1) // 3
    return 1200 * n + 50 * (3 + 2 * (gscn - 3 * n))


def lte(freq_khz, nprb, ports, band, layout=0):
    return {"rat": "lte", "freq_khz": freq_khz, "nprb": nprb, "ports": ports, "sib_band": band, "layout": layout}


def nr(gscn, scs):
    return {"rat": "nr", "freq_khz": gscn_khz(gscn), "scs": scs}


# name, PLMN, tracking area base, carriers. The first carrier is on every site.
OPERATORS = (
    ("alpha", (1, 1, 2), 1100,
     (lte(1940000, 100, 4, 2), lte(2120000, 50, 2, 4), lte(2355000, 50, 2, 30), nr(5320, 15))),
    ("bravo", (1, 2, 3), 2200,
     (lte(1955000, 50, 2, 2), lte(2145000, 75, 2, 0), lte(2640000, 100, 2, 41, layout=2), nr(6390, 30))),
    ("carol", (999, 99, 2), 3300,
     (lte(2165000, 50, 2, 4), lte(1975000, 25, 2, 2), lte(1985000, 50, 1, 2), nr(4880, 15))),
)


class City:
    def __init__(self, seed, n_nodes=3):
        rng = random.Random(f"{seed}/city")
        self.seed = seed
        self.cells = []
        self.used_enb = set()
        self._uid = 0
        groups = rng.sample(range(168), len(OPERATORS) * SITES_PER_OPERATOR)
        for op_index, (name, plmn, tac_base, carriers) in enumerate(OPERATORS):
            for s in range(SITES_PER_OPERATOR):
                # One site per quadrant, so that every part of the city has some coverage.
                x = (s % 2) * AREA_M / 2 + rng.uniform(0.15, 0.85) * AREA_M / 2
                y = (s // 2) * AREA_M / 2 + rng.uniform(0.15, 0.85) * AREA_M / 2
                group = groups[op_index * SITES_PER_OPERATOR + s]
                enb = self.new_enb(rng)
                turn = rng.uniform(0.0, 120.0)
                present = [c for i, c in enumerate(carriers) if i == 0 or rng.random() < 0.7]
                local = 0
                for sector in range(SECTORS):
                    for carrier in present:
                        common = dict(pci=3 * group + sector, x=x, y=y, azimuth_deg=(turn + 120.0 * sector) % 360.0,
                                      err_ppb=rng.gauss(0.0, 15.0), site=f"{name}{s}", operator=name)
                        if carrier["rat"] == "lte":
                            fields = {k: v for k, v in carrier.items()}
                            fields.update(plmns=(plmn,), tac=tac_base + (1 if x >= AREA_M / 2 else 0),
                                          cell_id=enb * 256 + local)
                            local += 1
                        else:
                            fields = dict(rat="nr", freq_khz=carrier["freq_khz"], nr_scs_khz=carrier["scs"],
                                          nr_kssb=rng.randrange(24), nr_coreset0=rng.randrange(16),
                                          nr_ss0=rng.randrange(4), nr_beams=4, nprb=0, ports=0)
                        self.add(**fields, **common)
        nrng = random.Random(f"{seed}/nodes")
        self.nodes = [Node(i + 1, nrng.uniform(0.3, 0.7) * AREA_M, nrng.uniform(0.3, 0.7) * AREA_M)
                      for i in range(n_nodes)]

    def add(self, **fields):
        self._uid += 1
        cell = Cell(uid=self._uid, **fields)
        self.cells.append(cell)
        return cell

    def new_enb(self, rng):
        enb = rng.randrange(1, 1 << 20)
        while enb in self.used_enb:
            enb = rng.randrange(1, 1 << 20)
        self.used_enb.add(enb)
        return enb

    def free_pci(self, rng, rat, freq_khz):
        used = {c.pci for c in self.cells if c.rat == rat and abs(c.freq_khz - freq_khz) <= 300}
        return rng.choice([p for p in range(504) if p not in used])

    def unused_tac(self, rng):
        used = {c.tac for c in self.cells}
        tac = rng.randrange(4000, 65000)
        while tac in used:
            tac = rng.randrange(4000, 65000)
        return tac
