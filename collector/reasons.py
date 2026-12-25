# SPDX-License-Identifier: AGPL-3.0-or-later
"""Names, value formats and ordinary causes of the rule reason codes (docs/ARCHITECTURE.md, section 8).

The node computes reasons and points. This module only words them.
"""

RAT_NAMES = {1: "LTE", 2: "NR"}


def level(value):
    return f"{value / 100:.2f} dB"


def plmn_text(mcc, mnc, digits):
    return f"{mcc:03d}-{mnc:0{digits}d}" if digits in (2, 3) else "none"


def _plmn(value):
    rest, digits = divmod(value, 10)
    mcc, mnc = divmod(rest, 1000)
    return plmn_text(mcc, mnc, digits) if value >= 0 else str(value)


def mhz(khz):
    return f"{khz / 1000:.3f} MHz"


def _nr_mib(value):
    v = value & 0xFFFFFFFF
    return f"SCS {v >> 24} kHz, k_SSB {v >> 16 & 0xFF}, CORESET0 {v >> 8 & 0xFF}, SS0 {v & 0xFF}"


def _number(unit):
    return lambda v: f"{v} {unit}".strip()


def _barred(value):
    return "barred" if value else "not barred"


# code: (name, observed format, baseline format or None when there is no baseline, ordinary causes)
REASONS = {
    1: ("New cell", level, None,
        "new site or sector, small cell, replanning, distant cell in unusual propagation"),
    2: ("PLMN not seen before", _plmn, None,
        "network build-out, sharing, private or test network, first decode of a weak cell"),
    3: ("TAC not seen before for this PLMN", _number(""), None, "tracking area replanning"),
    4: ("Strong new cell (level against the median of known cells)", level, level,
        "a nearby small or temporary cell"),
    5: ("Cell identity changed", _number(""), _number(""),
        "a farther cell with the same PCI now stronger, replanning"),
    6: ("PLMN changed or added", _plmn, _plmn,
        "network sharing, a farther cell with the same PCI now stronger, replanning, refarming"),
    7: ("TAC changed", _number(""), _number(""), "tracking area replanning"),
    8: ("Cell identity also learned on another cell (frequencies)", mhz, mhz, "PCI replanning, refarming"),
    9: ("Level jump", level, level, "multipath, moved object or antenna, antenna retilt"),
    10: ("Bandwidth changed", _number("PRB"), _number("PRB"), "refarming, energy saving"),
    11: ("Antenna port count changed", _number("ports"), _number("ports"), "maintenance, energy saving"),
    12: ("Barred flag changed", _barred, _barred, "maintenance, commissioning"),
    13: ("NR system information changed", _nr_mib, _nr_mib, "reconfiguration"),
    14: ("Outside the expected frequency plan", mhz, None, "newly licensed or repurposed spectrum, wrong plan"),
    15: ("Known network on a new frequency", mhz, None, "new carrier"),
    16: ("Frequency offset moved", _number("ppb"), _number("ppb"),
         "crystal drift, tuner residual, Doppler, small cell"),
    17: ("Cell absent (missed scans, earlier presence)", _number("missed"), _number("% present"),
         "outage, energy saving, weak signal"),
    18: ("Short-lived cell (number of sightings)", _number("sightings"), None,
         "temporary cell, edge of reception"),
    19: ("Surroundings changed (common level shift)", level, None,
         "node or antenna moved, obstruction, weather"),
}


def name(code):
    return REASONS[code][0] if code in REASONS else f"Unknown reason {code}"


def mask_codes(mask):
    return [code for code in REASONS if mask >> (code - 1) & 1]


def observed_text(code, value):
    return REASONS[code][1](value) if code in REASONS else str(value)


def expected_text(code, value):
    if code not in REASONS:
        return str(value)
    fmt = REASONS[code][2]
    return "no baseline value" if fmt is None else fmt(value)
