# SPDX-License-Identifier: AGPL-3.0-or-later
"""The scanner's limits (docs/ARCHITECTURE.md section 5), applied to whatever is on air.

The limits are read from the pinned NoModem source. The probabilities and SNR thresholds are assumed.
Records use the JSON field names of section 6.6, plus "_uid": the cell the record came from, which is
ground truth and is never written out.
"""
import math

RX_GAIN = 40
REACH_KHZ = (1840000, 2780000)
STEP_KHZ = 100
MERGE_KHZ = 300                 # scan.c:444
PER_POINT = 6                   # scan.c:438
CELLS_MAX = 32                  # scan.h, SCAN_CELLS_MAX
BURSTS = 6                      # scan.c, pss_round
NR_IMAGE_KHZ = 48000            # nr_scan.c, print(): a copy 48 MHz away is only flagged
EMPTY_POINT_MS = 150            # ARCHITECTURE.md 4.1 (upstream's figure)
CELL_MS = 1000                  # ARCHITECTURE.md 4.1 (assumed)

# Assumed, in dB of signal over noise plus interference.
SYNC_DB = -6.0
WEAK_DB = -3.0
MIB_DB = -2.5                   # upstream docs/roadmap.md: no MIB near -4 dB or below
SIB1_DB = 1.0
INTERFERENCE = 0.2              # share of another co-channel cell's power that counts against PSS/SSS
IMAGE_DB = -35.0
IMAGE_LOSS_DB = 25.0
IMAGE_P = 0.1

US_DISCOVER = ((1930000, 1995000), (2110000, 2180000), (2350000, 2360000))     # scan_plan.h
US_SLOW = ((1995000, 2020000), (2180000, 2200000), (2496000, 2690000))
NR_BANDS = {                    # downlink edges, sync raster points (nr_scan.c band table)
    25: ((1930000, 1995000), 153),
    66: ((2110000, 2200000), 216),
    30: ((2350000, 2360000), 15),
    41: ((2496000, 2690000), 313),
}
# Simulated, static channel, PSS only: docs/research/scanner-reuse.md. (SNR in, reported mean, sd, offset sd Hz)
REPORTED = ((-6.0, 6.5, 1.0, 380.0), (-3.0, 7.9, 1.2, 324.0), (0.0, 9.9, 1.7, 270.0),
            (5.0, 13.0, 2.9, 205.0), (10.0, 14.9, 4.2, 170.0), (15.0, 15.9, 5.5, 116.0))


def _slices(ranges):
    out = []
    for lo, hi in ranges:
        while hi - lo > 10000:
            out.append((lo, lo + 9900))
            lo += 10000
        out.append((lo, hi))
    return out


def discovery_slices():
    return _slices(US_DISCOVER)


def slow_slices():
    return _slices(US_SLOW)


def _logistic(x, width):
    return 1.0 / (1.0 + math.exp(-min(max(x / width, -30.0), 30.0)))


def _lin(db):
    return 10.0 ** (db / 10.0)


def _clamp16(db):
    return int(min(max(round(db * 100.0), -32768), 32767))


def _reported(snr_db):
    lo = hi = REPORTED[0]
    for row in REPORTED:
        lo, hi = hi, row
        if snr_db <= row[0]:
            break
    if hi[0] == lo[0]:
        return hi[1], hi[2], hi[3]
    share = min(max((snr_db - lo[0]) / (hi[0] - lo[0]), 0.0), 1.0)
    return tuple(lo[i] + share * (hi[i] - lo[i]) for i in (1, 2, 3))


def _blank(rat, freq_khz, pci, t_ms, scan_id):
    return {"t": "obs", "ms": t_ms, "scan_id": scan_id, "rat": rat, "freq_khz": freq_khz, "pci": pci, "layout": 0,
            "mib": False, "sib1": False, "precise": False, "barred": False, "weak": False, "sib1_no_mem": False,
            "nprb": 0, "ports": 0, "rx_gain": RX_GAIN, "sib_band": 0, "signal_cdb": 0, "snr_cdb": 0, "cfo_hz": 0,
            "xtal_ppb": 0, "tac": 0, "cell_id": 0, "plmns": [], "nr_scs_khz": 0, "nr_kssb": 0, "nr_coreset0": 0,
            "nr_ss0": 0, "nr_ssb": 0}


class Scanner:
    def __init__(self, rx, rng, capture_fail=0.0003):
        self.rx = rx
        self.rng = rng
        self.capture_fail = capture_fail

    # -- one tuning ---------------------------------------------------------------------------------

    def _search(self, cells, t_ms):
        """PSS/SSS over the bursts of one raster point: {pci: (sinr, power, cell, interfered)}."""
        power = {c.uid: self.rx.power_db(c, t_ms) for c in cells}
        noise = _lin(self.rx.noise_db)
        if not any(p - self.rx.noise_db > SYNC_DB - 6.0 for p in power.values()):
            return {}
        total = sum(_lin(p) for p in power.values())
        roots = [[c for c in cells if c.pci % 3 == r] for r in range(3)]
        found = {}
        for _ in range(BURSTS):
            for group in roots:
                if not group:
                    continue
                # One candidate per root and burst: the strongest (cs_identify on h.cand[r][0]).
                levels = [(power[c.uid] + self.rng.gauss(0.0, 0.7), c.uid, c) for c in group]
                level, _, cell = max(levels)
                others = max(total - _lin(power[cell.uid]), 0.0)
                sinr = level - 10.0 * math.log10(noise + INTERFERENCE * others)
                if self.rng.random() >= _logistic(sinr - SYNC_DB, 0.6):
                    continue
                best = found.get(cell.pci)
                if best is None or sinr > best[0]:
                    rival = any(o.pci == cell.pci and o is not cell and power[o.uid] > level - 6.0 for o in group)
                    found[cell.pci] = (sinr, level, cell, rival)
        if len(found) > PER_POINT:
            keep = sorted(found, key=lambda p: (-found[p][0], p))[:PER_POINT]
            found = {p: found[p] for p in keep}
        return found

    def _common(self, o, sinr, level, cell, t_ms):
        mean, sd, offset_sd = _reported(sinr)
        o["signal_cdb"] = _clamp16(level + self.rng.gauss(0.0, 0.25))
        o["snr_cdb"] = _clamp16(self.rng.gauss(mean, sd))
        o["weak"] = sinr < WEAK_DB
        o["_uid"] = cell.uid
        # The correction that would null this cell: the board's need, less the cell's own error,
        # plus what the tuner left over.
        residual_ppb = self.rx.residual_hz(o["freq_khz"]) * 1e6 / o["freq_khz"]
        return self.rx.xtal_ppb(t_ms) - cell.err_ppb + residual_ppb, offset_sd * 1e6 / o["freq_khz"]

    def _lte_details(self, freq_khz, sinr, level, cell, rival, t_ms, scan_id):
        """One candidate of scan.c's details(), or None if the scanner would drop it."""
        o = _blank("lte", freq_khz, cell.pci, t_ms, scan_id)
        o["layout"] = cell.layout
        need, sd_ppb = self._common(o, sinr, level, cell, t_ms)
        rival_factor = 0.5 if rival else 1.0
        mib = cell.layout == 0 and self.rng.random() < rival_factor * 0.99 * _logistic(sinr - MIB_DB, 0.8)
        if o["weak"] and not mib:
            return None
        precise = False
        if mib:
            share = 0.45 if cell.ports == 4 else 0.9    # a 4-port cell often syncs below 0.8 (scan.c, read_mib)
            precise = self.rng.random() < share * _logistic(sinr - 3.0, 2.0)
            sd_ppb = 25.0 if precise else sd_ppb
        need += self.rng.gauss(0.0, sd_ppb)
        o["cfo_hz"] = int(round((self.rx.corr_ppb - need) * freq_khz * 1e-6))
        if not mib:
            return o
        o.update(mib=True, precise=precise, nprb=cell.nprb, ports=cell.ports)
        xtal = int(round(need))
        if abs(xtal) <= 50000:
            o["xtal_ppb"] = xtal
        else:
            o["precise"] = False
        readable = cell.nprb in (50, 75, 100) and cell.ports != 1     # scan.c:390-395, PSRAM present
        if readable and cell.plmns and self.rng.random() < rival_factor * 0.95 * _logistic(sinr - SIB1_DB, 1.2):
            o.update(sib1=True, plmns=[list(p) for p in cell.plmns], tac=cell.tac, cell_id=cell.cell_id,
                     sib_band=cell.sib_band, barred=cell.barred)
        return o

    # -- scan_run -----------------------------------------------------------------------------------

    def scan_lte(self, cells, ranges, t_ms, scan_id):
        """One scan_run call: (observations, coverage)."""
        out = []
        points = not_tunable = no_capture = 0
        full = False
        for lo, hi in ranges:
            if len(out) >= CELLS_MAX:                       # scan_stop: checked before each point
                full = True
                break
            here = {}
            for c in cells:
                if c.rat == "lte" and lo <= c.freq_khz <= hi and (c.freq_khz - lo) % STEP_KHZ == 0 and c.active(t_ms):
                    here.setdefault(c.freq_khz, []).append(c)
            count = (hi - lo) // STEP_KHZ + 1
            visited = count
            failed = set()
            if self.capture_fail and self.rng.random() < self.capture_fail * count:
                failed.add(lo + STEP_KHZ * self.rng.randrange(count))
            for freq in sorted(here):
                if not REACH_KHZ[0] <= freq <= REACH_KHZ[1] or freq in failed:
                    continue
                found = self._search(here[freq], t_ms)
                for pci in sorted(found):
                    if len(out) >= CELLS_MAX:
                        break
                    sinr, level, cell, rival = found[pci]
                    o = self._lte_details(freq, sinr, level, cell, rival, t_ms, scan_id)
                    if o is None:
                        continue
                    same = next((i for i, p in enumerate(out)
                                 if p["pci"] == pci and abs(p["freq_khz"] - freq) <= MERGE_KHZ), None)
                    if same is None:
                        out.append(o)
                    elif abs(o["cfo_hz"]) < abs(out[same]["cfo_hz"]):
                        out[same] = o
                if len(out) >= CELLS_MAX and freq < hi:
                    full, visited = True, (freq - lo) // STEP_KHZ + 1
                    break
            points += visited
            no_capture += sum(1 for f in failed if (f - lo) // STEP_KHZ < visited)
            if lo < REACH_KHZ[0] or hi > REACH_KHZ[1]:
                not_tunable += sum(1 for f in range(lo, lo + STEP_KHZ * visited, STEP_KHZ)
                                   if not REACH_KHZ[0] <= f <= REACH_KHZ[1])
        out.sort(key=lambda o: (o["freq_khz"], o["pci"]))
        return out, self._coverage("lte", [list(r) for r in ranges], t_ms, scan_id, points, not_tunable, no_capture,
                                   len(out), full)

    def scan_nr(self, cells, band, t_ms, scan_id):
        """One nr_scan of a band: PCI, beam and MIB only; one entry per PCI and SCS within 300 kHz."""
        (lo, hi), points = NR_BANDS[band]
        here = {}
        for c in cells:
            if c.rat == "nr" and lo <= c.freq_khz <= hi and c.active(t_ms):
                here.setdefault(c.freq_khz, []).append(c)
        found = []                      # [record, scs]

        def keep(o, scs):
            for entry in found:
                if entry[0]["pci"] == o["pci"] and entry[1] == scs and abs(entry[0]["freq_khz"] - o["freq_khz"]) <= MERGE_KHZ:
                    if entry[0]["signal_cdb"] < o["signal_cdb"]:
                        entry[0] = o
                    return
            if len(found) < CELLS_MAX:
                found.append([o, scs])

        for freq in sorted(here):
            for pci, (sinr, level, cell, rival) in sorted(self._search(here[freq], t_ms).items()):
                o = _blank("nr", freq, pci, t_ms, scan_id)
                need, sd_ppb = self._common(o, sinr, level, cell, t_ms)
                o["cfo_hz"] = int(round((self.rx.corr_ppb - need - self.rng.gauss(0.0, sd_ppb)) * freq * 1e-6))
                mib = self.rng.random() < (0.5 if rival else 1.0) * 0.99 * _logistic(sinr - MIB_DB, 0.8)
                if not mib and sinr < -2.0:     # without a MIB only a clear SSS is kept (nr_scan.c, sss_only)
                    continue
                if mib:
                    beam = 0 if self.rng.random() < 0.8 else self.rng.randrange(max(cell.nr_beams, 1))
                    o.update(mib=True, barred=cell.barred, nr_scs_khz=cell.nr_scs_khz, nr_kssb=cell.nr_kssb,
                             nr_coreset0=cell.nr_coreset0, nr_ss0=cell.nr_ss0, nr_ssb=beam)
                keep(o, cell.nr_scs_khz)
                if level > IMAGE_DB and self.rng.random() < IMAGE_P:
                    for copy in (freq - NR_IMAGE_KHZ, freq + NR_IMAGE_KHZ):
                        if lo <= copy <= hi:
                            image = dict(o, freq_khz=copy, signal_cdb=_clamp16(level - IMAGE_LOSS_DB))
                            keep(image, cell.nr_scs_khz)
        out = sorted((entry[0] for entry in found), key=lambda o: (o["freq_khz"], o["pci"]))
        return out, self._coverage("nr", [[lo, hi]], t_ms, scan_id, points, 0, 0, len(out), False)

    def scan_watch(self, cells, freqs, t_ms, scan_id):
        """The watch steps of one cycle: one scan_run per frequency, one scan_id, coverage in chunks of 16."""
        out, covs = [], []
        for start in range(0, len(freqs), 16):
            chunk = freqs[start:start + 16]
            total = None
            for freq in chunk:
                obs, cov = self.scan_lte(cells, [(freq, freq)], t_ms, scan_id)
                out.extend(obs)
                if total is None:
                    total = cov
                    continue
                total["ranges"].extend(cov["ranges"])
                for k in ("points", "not_tunable", "no_capture", "cells", "duration_ms"):
                    total[k] += cov[k]
            total["start_ms"] = max(t_ms - total["duration_ms"], 0)
            covs.append(total)
        return out, covs

    def _coverage(self, rat, ranges, t_ms, scan_id, points, not_tunable, no_capture, cells, full):
        duration = points * EMPTY_POINT_MS + cells * CELL_MS
        return {"t": "cov", "ms": t_ms, "scan_id": scan_id, "rat": rat, "ranges": ranges,
                "start_ms": max(t_ms - duration, 0), "duration_ms": duration, "points": points,
                "not_tunable": not_tunable, "no_capture": no_capture, "cells": cells, "xtal_ppb": self.rx.corr_ppb,
                "rx_gain": RX_GAIN, "stopped_early": full, "table_full": full, "xtal_known": True}
