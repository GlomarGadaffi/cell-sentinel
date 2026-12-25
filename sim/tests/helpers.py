# SPDX-License-Identifier: AGPL-3.0-or-later
"""Expected values here are written from docs/ARCHITECTURE.md sections 5 and 6 and from the comments of
components/cell_record/include/cell_record.h, not from the simulator."""

OBS_KEYS = {
    "t", "ms", "scan_id", "rat", "freq_khz", "pci", "layout", "mib", "sib1", "precise", "barred", "weak",
    "sib1_no_mem", "nprb", "ports", "rx_gain", "sib_band", "signal_cdb", "snr_cdb", "cfo_hz", "xtal_ppb",
    "tac", "cell_id", "plmns", "nr_scs_khz", "nr_kssb", "nr_coreset0", "nr_ss0", "nr_ssb",
}
COV_KEYS = {
    "t", "ms", "scan_id", "rat", "ranges", "start_ms", "duration_ms", "points", "not_tunable", "no_capture",
    "cells", "xtal_ppb", "rx_gain", "stopped_early", "table_full", "xtal_known",
}


def check_obs(case, o):
    """The strict rules of cs_obs_t."""
    case.assertEqual(set(o), OBS_KEYS)
    case.assertIn(o["rat"], ("lte", "nr"))
    case.assertTrue(1 <= o["freq_khz"] <= 6000000)
    case.assertTrue(0 <= o["pci"] <= (503 if o["rat"] == "lte" else 1007))
    case.assertTrue(0 <= o["sib_band"] <= 63)
    case.assertTrue(abs(o["xtal_ppb"]) <= 50000)
    case.assertTrue(0 <= o["scan_id"] < 2 ** 32)
    case.assertTrue(0 <= o["rx_gain"] <= 255)
    for k in ("signal_cdb", "snr_cdb"):
        case.assertTrue(-32768 <= o[k] <= 32767)
    case.assertTrue(-2 ** 31 <= o["cfo_hz"] < 2 ** 31)
    nr_zero = (o["nr_scs_khz"], o["nr_kssb"], o["nr_coreset0"], o["nr_ss0"], o["nr_ssb"]) == (0, 0, 0, 0, 0)
    identity_zero = (o["sib_band"], o["tac"], o["cell_id"], o["plmns"]) == (0, 0, 0, [])
    if o["rat"] == "lte":
        case.assertIn(o["layout"], (0, 1, 2, 3))
        case.assertTrue(nr_zero)
        if o["mib"]:
            case.assertIn(o["nprb"], (6, 15, 25, 50, 75, 100))
            case.assertIn(o["ports"], (1, 2, 4))
        else:
            case.assertEqual((o["nprb"], o["ports"], o["xtal_ppb"]), (0, 0, 0))
            case.assertFalse(o["precise"] or o["sib1"] or o["barred"])
        if o["sib1"]:
            case.assertTrue(o["mib"])
            case.assertTrue(1 <= len(o["plmns"]) <= 6)
            case.assertTrue(0 <= o["cell_id"] <= 0x0FFFFFFF)
            case.assertTrue(0 <= o["tac"] <= 0xFFFF)
            for mcc, mnc, digits in o["plmns"]:
                case.assertIn(digits, (2, 3))
                case.assertTrue(0 <= mnc < (100 if digits == 2 else 1000))
                case.assertIn(mcc, (1, 999), "only made-up PLMNs")
        else:
            case.assertTrue(identity_zero)
            case.assertFalse(o["barred"])
    else:
        case.assertEqual((o["layout"], o["nprb"], o["ports"], o["xtal_ppb"]), (0, 0, 0, 0))
        case.assertTrue(identity_zero)
        case.assertFalse(o["sib1"] or o["precise"] or o["sib1_no_mem"])
        if o["mib"]:
            case.assertIn(o["nr_scs_khz"], (15, 30))
            case.assertTrue(o["nr_kssb"] <= 31 and o["nr_coreset0"] <= 15 and o["nr_ss0"] <= 15)
            case.assertTrue(o["nr_ssb"] <= 63)
        else:
            case.assertTrue(nr_zero)
            case.assertFalse(o["barred"])


def check_cov(case, c):
    """The strict rules of cs_coverage_t."""
    case.assertEqual(set(c), COV_KEYS)
    case.assertIn(c["rat"], ("lte", "nr"))
    case.assertTrue(1 <= len(c["ranges"]) <= 16)
    for lo, hi in c["ranges"]:
        case.assertTrue(1 <= lo <= hi <= 6000000)
    case.assertTrue(c["not_tunable"] + c["no_capture"] <= c["points"] <= 0xFFFF)
    case.assertTrue(abs(c["xtal_ppb"]) <= 50000)
    case.assertTrue(c["cells"] <= 0xFFFF)


def check_stream(case, records):
    """Times non-decreasing; the observations of a scan_id come before its coverage, which counts them."""
    last_ms = 0
    closed = set()
    pending = {}
    for r in records:
        case.assertGreaterEqual(r["ms"], last_ms)
        last_ms = r["ms"]
        if r["t"] == "obs":
            check_obs(case, r)
            case.assertNotIn(r["scan_id"], closed, "observation after its coverage")
            pending[r["scan_id"]] = pending.get(r["scan_id"], 0) + 1
        else:
            case.assertEqual(r["t"], "cov")
            check_cov(case, r)
            closed.add(r["scan_id"])
    case.assertFalse(set(pending) - closed, "scan without a coverage record")


def public(o):
    """A scanner record without the ground-truth keys, which start with "_"."""
    return {k: v for k, v in o.items() if not k.startswith("_")}
