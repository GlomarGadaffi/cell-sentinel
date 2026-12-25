# SPDX-License-Identifier: AGPL-3.0-or-later
"""Codec for the node records, written from components/cell_record/include/cell_record.h and
docs/ARCHITECTURE.md section 6.2. Standard library only. No state, no I/O.

A frame is header (28 bytes) | payload | tag, the tag being the first 16 bytes of
HMAC-SHA-256(node key, header || payload). Integers are little-endian. encode() and decode() apply the same
strict rules as the C codec. Every failure raises CellRecordError with a short status word.

Replay protection is the caller's: keep the highest (boot_id, seq) accepted per node and refuse anything
not newer (status "replay").
"""
import dataclasses
import hashlib
import hmac
import re
import struct

VERSION = 1
HEADER_LEN = 28
TAG_LEN = 16
KEY_LEN = 32
FRAME_MAX = 204

OBSERVATION, COVERAGE, HEARTBEAT, EVENT, ACK = 1, 2, 3, 4, 5

_MAGIC = b"CS"
_HEADER = struct.Struct("<2sBBIIIQHH")
_OBS = struct.Struct("<IIHBBHBBBBhhHiiHBBIBBBB")  # followed by 6 PLMN entries
_PLMN = struct.Struct("<HHBB")
_COVERAGE = struct.Struct("<IQIiHHHHBBBB")        # followed by the ranges
_RANGE = struct.Struct("<II")
_HEARTBEAT = struct.Struct("<BBHiIIIIIHHI16s")
_EVENT = struct.Struct("<IIHBBHBBIHHHBBIhH")      # followed by the reasons
_REASON = struct.Struct("<BBHii")
_ACK = struct.Struct("<II")

_PLMN_MAX = 6
_RANGES_MAX = 16
_REASONS_MAX = 8
_REASON_CODES = 19
_FREQ_MAX_KHZ = 6000000
_XTAL_LIMIT_PPB = 50000
_CELL_ID_MAX = 0x0FFFFFFF
_PCI_MAX = {1: 503, 2: 1007}  # by rat: LTE, NR
_LAYOUT_MAX = 3
_PRB = (6, 15, 25, 50, 75, 100)
_PORTS = (1, 2, 4)
_FW_LEN = 16

_HAS_MIB, _HAS_SIB1, _PRECISE, _BARRED, _WEAK, _SIB1_NO_MEM = 1, 2, 4, 8, 16, 32
_OBS_FLAGS, _COV_FLAGS, _HB_FLAGS, _EVT_FLAGS = 0x3F, 0x07, 0x07, 0x01

_LINE = re.compile(r"CSF ((?:[0-9a-f]{2}){1,%d})(?:\r?\n)?" % FRAME_MAX)


class CellRecordError(ValueError):
    """status is one of "arg", "truncated", "magic", "version", "type", "length", "auth", "value",
    "replay"."""

    def __init__(self, status, detail=""):
        super().__init__(f"{status}: {detail}" if detail else status)
        self.status = status


@dataclasses.dataclass(frozen=True)
class Header:
    type: int
    node_id: int
    boot_id: int
    seq: int
    uptime_ms: int


@dataclasses.dataclass(frozen=True)
class Plmn:
    mcc: int = 0
    mnc: int = 0
    mnc_digits: int = 0


@dataclasses.dataclass
class Observation:
    scan_id: int = 0
    freq_khz: int = 0
    pci: int = 0
    rat: int = 0
    layout: int = 0
    flags: int = 0
    nprb: int = 0
    ports: int = 0
    rx_gain: int = 0
    sib_band: int = 0
    signal_cdb: int = 0
    snr_cdb: int = 0
    cfo_hz: int = 0
    xtal_ppb: int = 0
    tac: int = 0
    cell_id: int = 0
    plmn: list = dataclasses.field(default_factory=list)
    nr_scs_khz: int = 0
    nr_kssb: int = 0
    nr_coreset0: int = 0
    nr_ss0: int = 0
    nr_ssb: int = 0

    @property
    def nplmn(self):
        return len(self.plmn)


@dataclasses.dataclass
class Coverage:
    scan_id: int = 0
    start_uptime_ms: int = 0
    duration_ms: int = 0
    xtal_ppb: int = 0
    points: int = 0
    not_tunable: int = 0
    no_capture: int = 0
    cells: int = 0
    rat: int = 0
    flags: int = 0
    rx_gain: int = 0
    ranges: list = dataclasses.field(default_factory=list)

    @property
    def nranges(self):
        return len(self.ranges)


@dataclasses.dataclass
class Heartbeat:
    reset_reason: int = 0
    flags: int = 0
    xtal_ppb: int = 0
    free_heap: int = 0
    min_free_stack: int = 0
    ring_dropped: int = 0
    scans: int = 0
    capture_failures: int = 0
    rules_cells: int = 0
    rules_cells_max: int = 0
    events_dropped: int = 0
    fw_build: str = ""


@dataclasses.dataclass(frozen=True)
class Reason:
    code: int = 0
    points: int = 0
    observed: int = 0
    expected: int = 0


@dataclasses.dataclass
class Event:
    scan_id: int = 0
    freq_khz: int = 0
    pci: int = 0
    rat: int = 0
    flags: int = 0
    score: int = 0
    reason_mask: int = 0
    tac: int = 0
    plmn: Plmn = Plmn(0, 0, 0)
    cell_id: int = 0
    signal_cdb: int = 0
    reasons: list = dataclasses.field(default_factory=list)

    @property
    def nreasons(self):
        return len(self.reasons)


@dataclasses.dataclass(frozen=True)
class Ack:
    boot_id: int = 0
    seq: int = 0


_BODY_CLASS = {OBSERVATION: Observation, COVERAGE: Coverage, HEARTBEAT: Heartbeat, EVENT: Event, ACK: Ack}


def _require(condition, what):
    if not condition:
        raise CellRecordError("value", what)


def _pack(layout, *values):
    """struct.pack that reports a value too wide for its field, or not an integer, as "value"."""
    try:
        return layout.pack(*values)
    except (struct.error, TypeError, OverflowError) as error:
        raise CellRecordError("value", str(error)) from None


# ---- Field rules, used by both directions. Widths and integer types are already established. ----

def _plmn_valid(p):
    if not (0 <= p.mcc <= 999 and 0 <= p.mnc <= 999):
        return False
    return p.mnc_digits == 3 or (p.mnc_digits == 2 and p.mnc < 100)


def _check_cell_key(body):
    """rat, freq_khz and pci, the same for observations and events."""
    _require(body.rat in _PCI_MAX, "rat")
    _require(1 <= body.freq_khz <= _FREQ_MAX_KHZ, "freq_khz")
    _require(body.pci <= _PCI_MAX[body.rat], "pci")


def _check_observation(o):
    _check_cell_key(o)
    _require(not o.flags & ~_OBS_FLAGS, "flags")
    _require(o.sib_band <= 63, "sib_band")
    _require(abs(o.xtal_ppb) <= _XTAL_LIMIT_PPB, "xtal_ppb")
    nr_fields = (o.nr_scs_khz, o.nr_kssb, o.nr_coreset0, o.nr_ss0, o.nr_ssb)
    if o.rat == 2:
        _require(not any((o.layout, o.nprb, o.ports, o.xtal_ppb, o.sib_band, o.tac, o.cell_id, o.nplmn)),
                 "LTE field on an NR cell")
        _require(not o.flags & (_HAS_SIB1 | _PRECISE | _SIB1_NO_MEM), "LTE flag on an NR cell")
        if o.flags & _HAS_MIB:
            _require(o.nr_scs_khz in (15, 30) and o.nr_kssb <= 31 and o.nr_coreset0 <= 15
                     and o.nr_ss0 <= 15 and o.nr_ssb <= 63, "NR MIB field")
        else:
            _require(not any(nr_fields) and not o.flags & _BARRED, "NR field without MIB")
        return
    _require(o.layout <= _LAYOUT_MAX, "layout")
    _require(not any(nr_fields), "NR field on an LTE cell")
    if o.flags & _HAS_MIB:
        _require(o.nprb in _PRB and o.ports in _PORTS, "nprb or ports")
    else:
        _require(not any((o.nprb, o.ports, o.xtal_ppb)) and not o.flags & (_PRECISE | _HAS_SIB1 | _BARRED),
                 "MIB field without MIB")
    if o.flags & _HAS_SIB1:
        _require(1 <= o.nplmn and o.cell_id <= _CELL_ID_MAX, "SIB1 identity")
        _require(all(_plmn_valid(p) for p in o.plmn), "plmn")
    else:
        _require(not any((o.sib_band, o.tac, o.nplmn, o.cell_id)) and not o.flags & _BARRED,
                 "SIB1 field without SIB1")


def _check_coverage(c):
    _require(c.rat in _PCI_MAX, "rat")
    _require(not c.flags & ~_COV_FLAGS, "flags")
    _require(1 <= c.nranges, "nranges")
    _require(abs(c.xtal_ppb) <= _XTAL_LIMIT_PPB, "xtal_ppb")
    _require(c.not_tunable + c.no_capture <= c.points, "point counts")
    for lo, hi in c.ranges:
        _require(1 <= lo <= hi <= _FREQ_MAX_KHZ, "range")


def _check_heartbeat(h):
    _require(not h.flags & ~_HB_FLAGS, "flags")
    _require(h.rules_cells <= h.rules_cells_max, "rules_cells")
    _require(abs(h.xtal_ppb) <= _XTAL_LIMIT_PPB, "xtal_ppb")


def _check_event(e):
    _check_cell_key(e)
    _require(not e.flags & ~_EVT_FLAGS, "flags")
    _require(e.reason_mask != 0 and not e.reason_mask >> _REASON_CODES, "reason_mask")
    _require(e.nreasons == min(bin(e.reason_mask).count("1"), _REASONS_MAX), "nreasons")
    previous = 0
    for reason in e.reasons:
        _require(previous < reason.code <= _REASON_CODES and e.reason_mask >> (reason.code - 1) & 1,
                 "reason code")
        previous = reason.code
    if e.plmn.mnc_digits == 0:
        _require(not any((e.tac, e.plmn.mcc, e.plmn.mnc, e.cell_id)), "identity without mnc_digits")
    else:
        _require(_plmn_valid(e.plmn) and e.cell_id <= _CELL_ID_MAX, "identity")


def _check_header(header):
    _require(header.node_id != 0, "node_id")
    if header.type == ACK:
        _require(header.boot_id == 0 and header.seq == 0 and header.uptime_ms == 0, "ACK header")
    else:
        _require(header.boot_id >= 1, "boot_id")


# ---- Serialise: pack first (types and widths), then apply the rules. ----

def _pack_observation(o):
    _require(isinstance(o.plmn, (list, tuple)) and len(o.plmn) <= _PLMN_MAX, "plmn")
    fixed = _pack(_OBS, o.scan_id, o.freq_khz, o.pci, o.rat, o.layout, o.flags, o.nprb, o.ports, o.rx_gain,
                  o.sib_band, o.signal_cdb, o.snr_cdb, 0, o.cfo_hz, o.xtal_ppb, o.tac, o.nplmn, o.nr_scs_khz,
                  o.cell_id, o.nr_kssb, o.nr_coreset0, o.nr_ss0, o.nr_ssb)
    _require(all(isinstance(p, Plmn) for p in o.plmn), "plmn")
    entries = b"".join(_pack(_PLMN, p.mcc, p.mnc, p.mnc_digits, 0) for p in o.plmn)
    _check_observation(o)
    return fixed + entries.ljust(_PLMN_MAX * _PLMN.size, b"\0")


def _pack_coverage(c):
    _require(isinstance(c.ranges, (list, tuple)) and len(c.ranges) <= _RANGES_MAX, "ranges")
    fixed = _pack(_COVERAGE, c.scan_id, c.start_uptime_ms, c.duration_ms, c.xtal_ppb, c.points,
                  c.not_tunable, c.no_capture, c.cells, c.rat, c.flags, c.rx_gain, c.nranges)
    _require(all(isinstance(r, (list, tuple)) and len(r) == 2 for r in c.ranges), "ranges")
    ranges = b"".join(_pack(_RANGE, lo, hi) for lo, hi in c.ranges)
    _check_coverage(c)
    return fixed + ranges


def _pack_heartbeat(h):
    _require(isinstance(h.fw_build, str) and len(h.fw_build) <= _FW_LEN
             and all(" " <= ch <= "~" for ch in h.fw_build), "fw_build")
    packed = _pack(_HEARTBEAT, h.reset_reason, h.flags, 0, h.xtal_ppb, h.free_heap, h.min_free_stack,
                   h.ring_dropped, h.scans, h.capture_failures, h.rules_cells, h.rules_cells_max,
                   h.events_dropped, h.fw_build.encode("ascii"))
    _check_heartbeat(h)
    return packed


def _pack_event(e):
    _require(isinstance(e.reasons, (list, tuple)) and len(e.reasons) <= _REASONS_MAX, "reasons")
    _require(isinstance(e.plmn, Plmn), "plmn")
    fixed = _pack(_EVENT, e.scan_id, e.freq_khz, e.pci, e.rat, e.flags, e.score, e.nreasons, 0,
                  e.reason_mask, e.tac, e.plmn.mcc, e.plmn.mnc, e.plmn.mnc_digits, 0, e.cell_id,
                  e.signal_cdb, 0)
    _require(all(isinstance(r, Reason) for r in e.reasons), "reasons")
    reasons = b"".join(_pack(_REASON, r.code, r.points, 0, r.observed, r.expected) for r in e.reasons)
    _check_event(e)
    return fixed + reasons


def _pack_ack(a):
    packed = _pack(_ACK, a.boot_id, a.seq)
    _require(a.boot_id >= 1, "boot_id")
    return packed


_PACK = {OBSERVATION: _pack_observation, COVERAGE: _pack_coverage, HEARTBEAT: _pack_heartbeat,
         EVENT: _pack_event, ACK: _pack_ack}


# ---- Parse. The payload length has been checked against the type. ----

def _parse_observation(payload):
    (scan_id, freq_khz, pci, rat, layout, flags, nprb, ports, rx_gain, sib_band, signal_cdb, snr_cdb,
     reserved, cfo_hz, xtal_ppb, tac, nplmn, nr_scs_khz, cell_id, nr_kssb, nr_coreset0, nr_ss0,
     nr_ssb) = _OBS.unpack_from(payload)
    _require(reserved == 0, "reserved")
    _require(nplmn <= _PLMN_MAX, "nplmn")
    plmn = []
    for index in range(_PLMN_MAX):
        mcc, mnc, digits, pad = _PLMN.unpack_from(payload, _OBS.size + index * _PLMN.size)
        _require(pad == 0, "reserved")
        if index < nplmn:
            plmn.append(Plmn(mcc, mnc, digits))
        else:
            _require(mcc == 0 and mnc == 0 and digits == 0, "unused plmn")
    body = Observation(scan_id, freq_khz, pci, rat, layout, flags, nprb, ports, rx_gain, sib_band,
                       signal_cdb, snr_cdb, cfo_hz, xtal_ppb, tac, cell_id, plmn, nr_scs_khz, nr_kssb,
                       nr_coreset0, nr_ss0, nr_ssb)
    _check_observation(body)
    return body


def _parse_coverage(payload):
    *fields, nranges = _COVERAGE.unpack_from(payload)
    _require(nranges == (len(payload) - _COVERAGE.size) // _RANGE.size, "nranges")
    ranges = [pair for pair in _RANGE.iter_unpack(payload[_COVERAGE.size:])]
    body = Coverage(*fields, ranges)
    _check_coverage(body)
    return body


def _parse_heartbeat(payload):
    (reset_reason, flags, reserved, xtal_ppb, free_heap, min_free_stack, ring_dropped, scans,
     capture_failures, rules_cells, rules_cells_max, events_dropped, fw) = _HEARTBEAT.unpack(payload)
    _require(reserved == 0, "reserved")
    text = fw.rstrip(b"\0")
    _require(all(0x20 <= byte <= 0x7E for byte in text), "fw_build")
    body = Heartbeat(reset_reason, flags, xtal_ppb, free_heap, min_free_stack, ring_dropped, scans,
                     capture_failures, rules_cells, rules_cells_max, events_dropped, text.decode("ascii"))
    _check_heartbeat(body)
    return body


def _parse_event(payload):
    (scan_id, freq_khz, pci, rat, flags, score, nreasons, reserved1, reason_mask, tac, mcc, mnc, digits,
     reserved2, cell_id, signal_cdb, reserved3) = _EVENT.unpack_from(payload)
    _require(reserved1 == 0 and reserved2 == 0 and reserved3 == 0, "reserved")
    _require(nreasons == (len(payload) - _EVENT.size) // _REASON.size, "nreasons")
    reasons = []
    for code, points, pad, observed, expected in _REASON.iter_unpack(payload[_EVENT.size:]):
        _require(pad == 0, "reserved")
        reasons.append(Reason(code, points, observed, expected))
    body = Event(scan_id, freq_khz, pci, rat, flags, score, reason_mask, tac, Plmn(mcc, mnc, digits),
                 cell_id, signal_cdb, reasons)
    _check_event(body)
    return body


def _parse_ack(payload):
    body = Ack(*_ACK.unpack(payload))
    _require(body.boot_id >= 1, "boot_id")
    return body


_PARSE = {OBSERVATION: _parse_observation, COVERAGE: _parse_coverage, HEARTBEAT: _parse_heartbeat,
          EVENT: _parse_event, ACK: _parse_ack}


def _payload_len_ok(kind, size):
    if kind == OBSERVATION:
        return size == _OBS.size + _PLMN_MAX * _PLMN.size
    if kind == COVERAGE:
        count, rest = divmod(size - _COVERAGE.size, _RANGE.size)
        return rest == 0 and 1 <= count <= _RANGES_MAX
    if kind == HEARTBEAT:
        return size == _HEARTBEAT.size
    if kind == EVENT:
        count, rest = divmod(size - _EVENT.size, _REASON.size)
        return rest == 0 and 1 <= count <= _REASONS_MAX
    return size == _ACK.size


# ---- The public functions ----

def _as_bytes(value, what):
    if not isinstance(value, (bytes, bytearray, memoryview)):
        raise CellRecordError("arg", what + " must be bytes")
    return bytes(value)


def _as_key(key):
    key = _as_bytes(key, "key")
    if len(key) != KEY_LEN:
        raise CellRecordError("arg", "key length")
    return key


def _tag(key, data):
    return hmac.new(key, data, hashlib.sha256).digest()[:TAG_LEN]


def encode(header, body, key):
    """One sealed frame for header (a Header) and body (the dataclass that matches header.type)."""
    key = _as_key(key)
    if not isinstance(header, Header):
        raise CellRecordError("arg", "header")
    if header.type not in _BODY_CLASS:
        raise CellRecordError("type", repr(header.type))
    if not isinstance(body, _BODY_CLASS[header.type]):
        raise CellRecordError("arg", "body does not match the header type")
    payload = _PACK[header.type](body)
    head = _pack(_HEADER, _MAGIC, VERSION, header.type, header.node_id, header.boot_id, header.seq,
                 header.uptime_ms, len(payload), 0)
    _check_header(header)
    return head + payload + _tag(key, head + payload)


def peek(buf):
    """(Header, frame length) from the first 28 bytes. Not authenticated: trust nothing in it."""
    buf = _as_bytes(buf, "buf")
    if len(buf) < HEADER_LEN:
        raise CellRecordError("truncated")
    magic, version, kind, node_id, boot_id, seq, uptime_ms, size, reserved = _HEADER.unpack_from(buf)
    if magic != _MAGIC:
        raise CellRecordError("magic")
    if version != VERSION:
        raise CellRecordError("version")
    if kind not in _BODY_CLASS:
        raise CellRecordError("type")
    if reserved != 0 or node_id == 0:
        raise CellRecordError("value", "reserved or node_id")
    if not _payload_len_ok(kind, size):
        raise CellRecordError("length", "payload_len")
    return Header(kind, node_id, boot_id, seq, uptime_ms), HEADER_LEN + size + TAG_LEN


def decode(buf, key):
    """(Header, body) from exactly one frame. The tag is checked before the payload is looked at."""
    key = _as_key(key)
    buf = _as_bytes(buf, "buf")
    header, frame_len = peek(buf)
    if len(buf) != frame_len:
        raise CellRecordError("length", "frame length")
    if not hmac.compare_digest(_tag(key, buf[:-TAG_LEN]), buf[-TAG_LEN:]):
        raise CellRecordError("auth")
    _check_header(header)
    return header, _PARSE[header.type](buf[HEADER_LEN:-TAG_LEN])


def to_line(frame):
    """The serial line form, "CSF <lower-case hex>\\n"."""
    frame = _as_bytes(frame, "frame")
    if not 1 <= len(frame) <= FRAME_MAX:
        raise CellRecordError("arg", "frame length")
    return "CSF " + frame.hex() + "\n"


def from_line(line):
    """The frame bytes of a CSF line (with or without its line ending), or None for any other line."""
    match = _LINE.fullmatch(line)
    return bytes.fromhex(match.group(1)) if match else None
