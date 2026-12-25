# SPDX-License-Identifier: AGPL-3.0-or-later
"""Shared test fixtures. Made-up identities only (PLMN 001 and 999)."""
import socket
import tempfile
import time
from pathlib import Path

from collector.record import cr

# Golden frames copied from docs/ARCHITECTURE.md, "Golden vectors". They were produced by a script
# independent of both codecs, so they are valid expected values here.
KEY = bytes(range(32))
GOLDEN_OBS = bytes.fromhex(
    "4353010107000000030000002900000040e20100000000005000000005000000"
    "209a1d002500010007003202280254edc0030000ddffffffa4250000e1100100"
    "0166000000000000010001000200000000000000000000000000000000000000"
    "000000000000000000000000e3cfabaf3c1e9d2d778e3975e3086b1c")
GOLDEN_COVERAGE = bytes.fromhex(
    "4353010207000000030000002a0000006ce20100000000003000000005000000"
    "e803000000000000c4090000a4250000020000000000010001042802209a1d00"
    "209a1d0060a7200060a720009fdd86b9318be67422a5ecbc0082b68d")
GOLDEN_HEARTBEAT = bytes.fromhex(
    "4353010307000000030000002b00000020bf0200000000003400000001060000"
    "a4250000a086010000080000000000000c000000000000000300600000000000"
    "302e312e30000000000000000000000042e5d37a2e7b5dc0af983350c63ae112")
GOLDEN_EVENT = bytes.fromhex(
    "4353010407000000030000002c000000400d0300000000004800000006000000"
    "60a72000650001010600030007000000611ee70363000200f401000060f00000"
    "0102000060f0ffff0000000002020000507398000000000003020000611e0000"
    "000000008d6cf6781aa85d83b52553bcc3559dd3")
GOLDEN_ACK = bytes.fromhex(
    "4353010507000000000000000000000000000000000000000800000003000000"
    "29000000190ea59c1e6524b887333879c56234f7")

HOUR = 3600 * 1000
DAY = 24 * HOUR


class Clock:
    def __init__(self, ms=1_800_000_000_000):
        self.ms = ms

    def __call__(self):
        return self.ms


def plmn(mcc=1, mnc=1, digits=2):
    return cr.Plmn(mcc=mcc, mnc=mnc, mnc_digits=digits)


def header(rtype, node=7, boot=3, seq=0, uptime=1000):
    return cr.Header(type=rtype, node_id=node, boot_id=boot, seq=seq, uptime_ms=uptime)


def event(freq=2_140_000, pci=101, rat=1, unusual=True, reasons=((1, 2, -4000, 0), (3, 2, 7777, 0)),
          cell_id=500, tac=7777, net=None):
    net = net or plmn(999, 99)
    mask = 0
    for code, _, _, _ in reasons:
        mask |= 1 << (code - 1)
    return cr.Event(scan_id=1, freq_khz=freq, pci=pci, rat=rat, flags=1 if unusual else 0,
                    score=sum(r[1] for r in reasons), reason_mask=mask, tac=tac,
                    plmn=net, cell_id=cell_id, signal_cdb=-4000,
                    reasons=[cr.Reason(code=c, points=p, observed=o, expected=e) for c, p, o, e in reasons])


def observation(freq=1_940_000, pci=37, cell_id=26113, signal=-4780, net=None):
    return cr.Observation(
        scan_id=5, freq_khz=freq, pci=pci, rat=1, layout=0, flags=0x0007, nprb=50, ports=2, rx_gain=40,
        sib_band=2, signal_cdb=signal, snr_cdb=960, cfo_hz=-35, xtal_ppb=9636, tac=4321, cell_id=cell_id,
        plmn=[net or plmn()], nr_scs_khz=0, nr_kssb=0, nr_coreset0=0, nr_ss0=0, nr_ssb=0)


def heartbeat(build="0.1.0", flags=0x06, dropped=0, events_dropped=0, failures=0, heap=100000):
    return cr.Heartbeat(reset_reason=1, flags=flags, xtal_ppb=9636, free_heap=heap, min_free_stack=2048,
                        ring_dropped=dropped, scans=12, capture_failures=failures, rules_cells=3,
                        rules_cells_max=96, events_dropped=events_dropped, fw_build=build)


def frame(hdr, body, key=KEY):
    return bytes(cr.encode(hdr, body, key))


def recv_exact(sock, n):
    got = b""
    while len(got) < n:
        part = sock.recv(n - len(got))
        if not part:
            break
        got += part
    return got


def connect(address):
    s = socket.create_connection(address[:2], timeout=5)
    s.settimeout(5)
    return s


def wait_for(predicate, timeout=5.0):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if predicate():
            return True
        time.sleep(0.01)
    return predicate()


def temp_dir(case):
    d = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
    case.addCleanup(d.cleanup)
    return Path(d.name)
