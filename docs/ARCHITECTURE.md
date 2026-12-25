# cell-sentinel architecture

Written 2026-12-24. The portable code, simulator and collector are built and tested on a PC
([RESULTS.md](RESULTS.md)). Nothing is compiled for the ESP32-S3 or run on hardware.
The public headers under `components/*/include/` freeze the C interfaces; this document freezes the rest.
Where this document and `docs/research/` differ, this document applies.

Claim labels: **code** (read in the pinned NoModem submodule, commit `9d2c0de`), **upstream** (stated by
NoModem, not reproduced), **computed**, **assumed** (our judgement, not verified). `NM/` is
`third_party/NoModem/`, `NMs/` is `third_party/NoModem/apps/cell_scan/main/`.

## 1. What this is, and how the goal was reshaped

Each node is an ESP32-S3 board with PSRAM. It scans LTE and NR cells with NoModem's receive-only scanner,
keeps a baseline of what is normal at its position, and emits observations and scored "unusual" events.
A small computer beside the node reads them over USB serial and forwards them over the LAN to a collector.

It is an RF change log and a basic rogue-tower detector for part of the spectrum. It is not able to clear
an area. Compared with the original goal:

| Change | Reason |
|---|---|
| Nodes report over USB serial to a host that forwards on the LAN. No Wi-Fi, no on-node network | The scanner uses the Wi-Fi radio as its receiver, powered without the driver (`NM/components/common/esp_sdr/src/esp_sdr.c:175-188`, code); running the driver beside it is shown nowhere and would transmit. Ethernet is a later, gated stage |
| Identity checks (PLMN, TAC, cell identity) work only for some LTE FDD cells | No SIB1 for TDD, extended CP, NR, 1.4/3/5 MHz or one-port cells (section 5) |
| Low band (below 1.84 GHz), mid band above 2.78 GHz, 2G and 3G are invisible | Radio reach (`NM/README.md`, upstream). US: 339 of 992 licensed MHz visible, about 34 % (computed, `research/us-bands.md`) |
| A clone using a real PCI on the real frequency is not seen as a second cell | The scanner merges by PCI within 300 kHz (`NMs/scan.c:444`, `NMs/candidates.h:18-23`, code). Only its side effects can show |
| Frequency-offset check exists but is off until measured | The tuner leaves up to 730 Hz (`NM/components/common/esp_sdr/include/esp_sdr/esp_sdr.h:66-68`, code), which is 0.36 ppm at 2 GHz (computed), more than the 0.25 ppm a home base station is allowed |
| No frame-timing check in version 1 | The refined frame start is a local of `details()` (`NMs/scan.c:373`, code) and its repeatability is unknown |

## 2. Rules that hold everywhere

- **Receive only.** No transmit code of the SDR, and no Wi-Fi, Bluetooth or ESP-NOW stack, is linked into the
  firmware; the build fails otherwise (section 7.4). Limits of this claim: `force_txon_mode` is linked and
  called. The receive path calls it only to force transmit off
  (`NM/components/common/esp_sdr/src/esp_sdr_rx.c:67`, code); the one call that turns it on is in
  `esp_sdr_tx_front_end` (`esp_sdr_tx.c:65`), which the symbol check rejects. Whether Espressif's PHY
  calibration at boot radiates has not been measured.
- **Cell broadcast only.** No paging, no IMSI, TMSI or phone RNTI, no uplink decoding. The scanner reads SIB1
  with the broadcast SI-RNTI 0xFFFF only (code). Raw samples are processed in RAM and never stored or sent.
  A capture can contain phone uplink energy (TDD 2.5 GHz, and the edges of the 40 MS/s image check).
- **US uplink is never tuned** by the US scan plan: 1840-1915 and 2305-2315 MHz are refused. Upstream's
  default `scan` covers 1840-1880 MHz (`NMs/app_main.c:31-32`, code), so the firmware never uses it.
- **Scan data locates the node.** LAN only; no cloud upload; no lookup of any cell in any database.
- Examples and tests use only PLMNs with MCC 001 or 999.
- Alerts say "unusual", with reasons and ordinary explanations. Never "IMSI catcher detected".
- AGPL-3.0-or-later. Each source file carries an SPDX line. `esp_sdr` is GPL-3.0-or-later.

## 3. Data flow

```
 node (ESP32-S3, core 1)                                     node's host            collector host
 scan_plan -> NoModem scan -> cs_obs_t -+-> sentinel_rules -> events
                          coverage -----+          |             |
                                        +----------+--> seal (HMAC) -> ring
                                                                        |  USB serial, "CSF <hex>" lines
                                                                        v
                                                              collector.forward --TCP, frames--> collector
                                                                             <----- acks -------    |
                                                                                SQLite -> incidents -> dashboard
```

Who decides what: **the node's rule engine decides whether one cell is unusual at that node.** The collector
stores, groups events into incidents across nodes and time, and watches node health. It does not re-run the
rules, so there is one rule implementation and it keeps working when the LAN is down. (`research/fleet-design.md`
proposed baselines on the collector; this replaces that.)

## 4. Budgets

### 4.1 Time (assumed, from upstream's figures)

An empty raster point costs about 0.15 s (455 s for 3005 points, `NM/README.md`, upstream). A point with a
cell adds image check, MIB and SIB1 captures; assumed about 1 s.

| Set (US profile) | Points (computed) | Time at 0.15 s |
|---|---:|---:|
| Discovery: 1930-1995, 2110-2180, 2350-2360 MHz, 15 slices | 1453 | 3.6 min |
| Slow LTE: 1995-2020, 2180-2200, 2496-2690 MHz, 25 slices | 2393 | 6.0 min |
| Slow NR: n25, n66, n30, n41 (57 tunings) | - | at least 25 s of capture, total unknown |

One cycle is the watch list then one slice (`scan_plan.h`). With 12 known carriers: about 12 s + 15 s, say
30 s. Consequences:

- A change on a watched carrier is confirmed (2 sightings) in about 1 min.
- A new carrier is found within one discovery round, about 7.5 min, or about 22 min while a slow sweep runs
  (29 cycles every 45 min). The firmware then adds it to the watch list, so confirmation follows in one cycle.
- A station on for less than that can be missed entirely.

None of this is measured; stage S6 replaces these figures with measurements.

### 4.2 Records and bandwidth (computed from assumptions)

The node sends an observation for a cell at most once per 300 s, plus at once when its identity or
configuration differs from the last one sent; events always; coverage at most once per 300 s per tier;
a heartbeat every 60 s. The rule engine sees every observation regardless.

At 20 cells: 5,760 observations, 1,440 heartbeats and about 600 coverage records, under 8,000 frames or about
1 MB a day per node (124 bytes per observation frame). Four nodes are about 30,000 rows a day; at 110.5
bytes per row (measured on a synthetic SQLite table, `research/fleet-design.md`) 30 days is about 100 MB.
The real schema will differ.

### 4.3 Memory (from code and computed; internal RAM at start read in QEMU)

| Item | Size | Where |
|---|---:|---|
| Radio dump banks, removed at link time; static image must end below | 192 KB | `NM/components/common/esp_sdr/radio_guard.ld` |
| Scan buffers (`SCAN_FLOATS`, 8-byte aligned) | 64 KB | internal, static or allocated once at start |
| Decoder work arena (upstream, once) | 27 KB | internal heap |
| Scan task / PHY worker stacks | 20 KB / 6 KB | internal |
| 15/20 MHz turbo workspace (upstream, per decode) | 128 KB | PSRAM |
| Rule table, 128 cells x 160 B | 20 KB | PSRAM, allocated once at start |
| Ring, 512 slots x 205 B | 103 KB | PSRAM, allocated once at start |
| SIB1 decoder of 10 MHz cells (upstream, once) | 9 KB | internal heap, reserved at start |
| This project's tables and node state | allocated once at start | PSRAM |

The internal heap is five separate regions (64, 37, 21, 32 and 7 KB in the QEMU boot), so a buffer can fail with
plenty of RAM free. The first image that linked had 112 KB free at start and still could not place the second 24 KB
scan buffer. What makes it fit: this project's tables and the node state in PSRAM, FreeRTOS and heap code in flash
(as NoModem's `cell_tower`), the scan buffers and the SIB1 decoder taken before the radio starts, and the task stack
from the heap, where it lands in the 21 KB region. Left after that: 26.8 KB, largest block 7.5 KB. The radio's own
start-up takes some of it; in QEMU that cannot be seen. `tools/qemu_boot.sh` checks the fit in CI.

PSRAM is required. It is needed for 15/20 MHz SIB1 anyway.

Exceptions to "no heap after init", for upstream code only: `sdr_console_printf` above 160 bytes
(`NM/components/common/sdr_os/sdr_console.c:142-165`), per-cell REG tables (`cell_regs.c`), the turbo workspace
and lazy one-time blocks; and `nr.c`'s `polar()` is recursive. This project's code allocates only during start
and never recurses. The heartbeat reports free heap so that leaks or fragmentation show.

### 4.4 Alerts

Target: **at most one incident without a real change in the broadcast environment, per node per week.** A
node makes on the order of 200,000 cell evaluations a week, so reports need persistence (2 or 3 distinct
scans), a 24 h cooldown per cell and more than one weak reason. If incidents are Poisson (assumed), zero false
incidents bounds the rate at one per week (95 %) after 3 weeks (computed: 3.0/T). Nodes at one site share a
radio environment, so count calendar weeks.

## 5. Scanner behaviour contract

The firmware maps this to records; the simulator must reproduce it. All from code unless marked.

| Item | Behaviour | Source |
|---|---|---|
| Reach | 1840-2780 MHz | `NM/README.md` (upstream) |
| Raster | 100 kHz; a cell within about +-50 kHz of a point is reported there; offsets of one cell can make it appear on either neighbour | `NMs/scan.c:123`, `:444-445` |
| Per point / per call | at most 6 cells per point, 32 per `scan_run` call, then it stops | `NMs/scan.c:438`, `scan.h` |
| Merge | same PCI within 300 kHz is one cell (the one nearer offset 0 stays); in one point the stronger SSS stays | `NMs/scan.c:444-445`, `candidates.h:18-23` |
| TDD or extended CP | PCI, signal, SNR, offset only; a weak one is dropped | `NMs/scan.c:375` |
| MIB | FDD normal CP; up to 8 tries; unlikely near -4 dB SNR or below (upstream `NM/docs/roadmap.md`) | `NMs/scan.c`, `read_mib` |
| SIB1 | FDD normal CP with MIB and 2 or 4 ports: 10 MHz; 15 and 20 MHz with PSRAM | `NMs/scan.c:390-395` |
| No SIB1 | 1 port, or 1.4/3/5 MHz, or weak. Normal, not suspicious | same |
| NR | PCI, SSB index, MIB (SCS, k_SSB, CORESET0, SS0, barred, SFN). No SIB1. One entry per PCI and SCS within 300 kHz | `NMs/nr_scan.c` |
| `signal_db` | PSS power of one 1 ms burst, relative to this board and gain | `NMs/scan.c:125-131` |
| `ppb` | the crystal correction that would null the cell; contains board crystal error (about 10 ppm) and up to 730 Hz tuner residual | `NMs/scan.c:85-88` |
| Images | a strong cell 16, 32 or 48 MHz away can appear; LTE ones are removed, NR 48 MHz copies are only flagged | `NMs/scan.c:352-370`, `nr_scan.c` |

Note on the goal's "10 MHz only" assumption: the README text is older than the code; 15 and 20 MHz SIB1
exists in code (`NMs/scan.c:394`) and is untested by us.

## 6. Module contracts

### 6.1 Ownership

| Module | Writes only | Depends on |
|---|---|---|
| cell_record | `components/cell_record/src/`, `host/tests/cell_record*_test.c`, `tools/cell_record.py`, `tools/tests/` | nothing |
| sentinel_rules | `components/sentinel_rules/src/`, `host/tests/sentinel_rules*_test.c`, `host/tools/sentinel_rules_replay.c` | `cell_record.h` types; the replay tool links the codec |
| collector | `collector/` (package, `collector/tests/`) | `tools/cell_record.py` |
| city_sim | `sim/` (package, `sim/tests/`) | `tools/cell_record.py` and the replay tool, in `sim/score.py` only |
| sentinel_fw | `firmware/sentinel/`, `components/scan_plan/src/`, `host/tests/scan_plan*_test.c`, `.github/workflows/` | all C modules |

Nobody edits the headers or `host/CMakeLists.txt`. A needed change is reported, not made.

Host build: `cmd //c "tools\\hosttest.cmd build-<label>"`. While other modules are unfinished, set
`CS_ONLY`, for example `CS_ONLY=sentinel_rules cmd //c "tools\\hosttest.cmd build-rules"`. A test that
encodes or decodes needs `CS_ONLY=<module>,cell_record`. A build directory remembers nothing about `CS_ONLY`
except through the targets it last configured, so keep one directory per setting.

Python (standard library only, 3.12): `py -3 -m unittest discover -s tools/tests`,
`py -3 -m unittest discover -s collector/tests -t .`, `py -3 -m unittest discover -s sim/tests -t .`.

### 6.2 cell_record

`cell_record.h` is the specification. `tools/cell_record.py` is written from the header and this document,
not from the C source, with this API:

```python
VERSION = 1; HEADER_LEN = 28; TAG_LEN = 16; KEY_LEN = 32; FRAME_MAX = 204
OBSERVATION, COVERAGE, HEARTBEAT, EVENT, ACK = 1, 2, 3, 4, 5
class CellRecordError(ValueError):   # .status: "arg","truncated","magic","version","type",
    status: str                      # "length","auth","value","replay"
# frozen or plain dataclasses, field names exactly as in cell_record.h (without the cs_ prefix):
# Header(type, node_id, boot_id, seq, uptime_ms)
# Plmn(mcc, mnc, mnc_digits)
# Observation(...)   plmn: list of Plmn, len == nplmn
# Coverage(...)      ranges: list of (lo_khz, hi_khz), nranges == len
# Heartbeat(...)     fw_build: str
# Reason(code, points, observed, expected)
# Event(...)         plmn: Plmn (0,0,0 if none); reasons: list of Reason
# Ack(boot_id, seq)
def encode(header, body, key: bytes) -> bytes
def peek(buf: bytes) -> tuple[Header, int]          # (header, frame_len); unauthenticated
def decode(buf: bytes, key: bytes) -> tuple[Header, object]   # exactly one frame
def to_line(frame: bytes) -> str                    # "CSF <hex>\n"
def from_line(line: str) -> bytes | None            # None if the line is not a CSF line
```

`nplmn`, `nranges` and `nreasons` are attributes equal to the list lengths. `encode` and `decode` enforce the
same strict rules as C.

### 6.3 sentinel_rules and the replay tool

`sentinel_rules.h` is the API; section 8 is the behaviour.

`sentinel_rules_replay IN OUT KEYHEX LEARN_MS [--freq-check]`: IN is concatenated frames (observation and
coverage records in node time order; others ignored), decoded with the 32-byte key given as 64 hex digits. The
engine uses the default config with `learn_duration_ms = LEARN_MS`, capacity 128 and the US expected plan of
`scan_plan.h` written out as constants in the tool (it does not link scan_plan). `now_ms` is the record's
header `uptime_ms`. OUT receives one event frame per event: same node_id and boot_id, seq from 0, uptime of the
triggering record. Exit 0, or 1 with one line on stderr.

### 6.4 sentinel_fw

`firmware/sentinel/` is an ESP-IDF 6.1.1 application. It compiles by path: upstream `scan.c pss.c sss.c
synth.c sib1.c nr.c`, a wrapper `.c` that `#include`s `nr_scan.c` to reach its static results, and
`components/*/src/*.c`. It does not compile `app_main.c` or `lab_shell.c`. Settings and `REQUIRES` follow
`NM/apps/cell_scan/` (`CMakeLists.txt`, `main/CMakeLists.txt`, `sdkconfig.defaults`) and
`NM/components/modem/lte_netif/sdkconfig.lte`.

- One scan task on core 1 owns radio, rules, plan, ring and console output. No other task prints.
- Link wraps (`-Wl,--wrap`): `sdr_console_getc` returns -1 (any console byte aborts a scan,
  `NMs/scan.c:415`); the console reads `__real_sdr_console_getc` between scan steps.
  `esp_sdr_rx_capture_at` and `esp_sdr_set_freq` count failures for coverage records.
- One `scan_run` call per plan step, step 100 kHz, `shifts = 3` with a known crystal, else
  `CS_SHIFTS_WIDE`. After each call restore the node's own correction: `scan_run` may replace it
  (`NMs/scan.c:455-458`). Never call or copy `calibrate()`; use `cs_xtal_*` once, during learning, and store
  with `board_xtal_store`. Flash is written only between scans.
- `scan_run` stops when its 32-cell table is full. The firmware then calls it again from the highest
  frequency returned, at most 4 calls for one slice, all under the slice's `scan_id` and coverage record;
  `table_full` is set only if the last call filled too. `nr_scan` takes a band, so an NR step cannot resume.
- A stored baseline that exists and cannot be read is not saved over until the operator gives a `learn`
  command (`logic/sf_baseline.h`).
- Each `scan_run` or `nr_scan` step gets the next `scan_id`, except that all watch steps of one cycle share
  one id and one coverage record (ranges in chunks of 16). Observations precede their coverage.
- Mapping from `struct cell`: `signal_cdb`/`snr_cdb` = dB x 100 rounded and clamped; `xtal_ppb` = `ppb` only
  with a MIB (outside +-50000: 0 and no PRECISE); PRECISE = `xtal_ok`; a PLMN entry whose MCC or MNC is out of
  range is left out, and the SIB1 is dropped as not decoded only if no entry is left (the parser does not
  check the digits, `NMs/sib1.c:23-27`, so the transmitter controls them; a first entry without MCC gives -1,
  `NMs/sib1.c:39-42`); `sib_band` = `si.band` if below 64. NR `scs` 15 or 30, `kssb`, `coreset0`, `ss0`,
  `ssb` from `struct nr_cell`.
- Watch list: every LTE frequency in the rule table (learned or not), from `cs_rules_cell_at`.
- The engine gets 128 cells, `cs_plan_expected` as its plan, every observation and every coverage record.
  The ring gets 512 slots. Reporting rates are in section 4.2.
- Output: `CSF <hex>` lines (sealed frames, from the ring) and `CSJ <json>` lines (same content in the JSON of
  section 6.6, unauthenticated, for the bench; events as
  `{"t":"event","ms":..,"rat":..,"freq_khz":..,"pci":..,"score":..,"reasons":[[code,points,observed,expected],..]}`). Write whole lines with `sdr_console_write`, not printf. A frame
  leaves the ring when the console took all of it; serial has no ack. Without a provisioned key only `CSJ`.
- NVS: node id, 32-byte key, boot_id (incremented and stored once per boot before the radio starts), crystal
  value, rule state (saved when learning ends and then at most every 6 h).
- Console: `selftest` (upstream `scan_selftest`, one RFC 4231 HMAC case, a fixed rule sequence),
  `learn [on|off|accept <rat> <MHz> <pci>|forget <rat> <MHz> <pci>]`, `status` (mode, cells, heap, stack
  high-water marks, ring), `plan [show|add <lo> <hi>|reset]`, `node <id>`, `key <64 hex>` (never echoed),
  `xtal [set <ppb>|clear]`.
- `no_tx.cmake`, run after the link like upstream's: fail on any `T/t/W/w` symbol starting `esp_sdr_dac_`,
  `esp_sdr_tx_`, `esp_wifi_init`, `esp_wifi_start`, `esp_wifi_80211_tx`, `esp_wifi_internal_tx`,
  `esp_bt_controller_`, `esp_now_`, `esp_phy_wifi_tx`, `esp_phy_11ax_tx`, `esp_phy_ble_tx`, `esp_phy_bt_tx`,
  `esp_phy_tx_` or `esp_phy_test_start_stop`. It takes `-DNM=` as a command list so it can be tested on the
  host with a text fixture (`-DNM="cmake;-E;cat"`), both a clean and a failing one. The `esp_phy_` names are
  ESP-IDF's RF-test calls, built in because `NM/components/modem/lte_netif/sdkconfig.lte:24` turns that API on
  (names from
  https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_phy/include/esp_phy_cert_test.h); whether
  any of them is already in the image is unknown until it is linked.
- Version 1 has no Wi-Fi build option at all.

### 6.5 collector

`py -3 -m collector --keys FILE --db FILE [--ingest 127.0.0.1:7441] [--web 127.0.0.1:8441]` and
`py -3 -m collector.forward --to HOST:PORT [--input PATH] [--keys FILE]` (reads lines from stdin by default,
for example from the serial device; keeps non-`CSF` lines out; holds unacknowledged frames in a bounded queue
and reconnects).

Keys file (keep it under `private/`): `{"nodes":[{"node_id":7,"name":"window","key_hex":"<64 hex>"}]}`.

- **Protocol:** TCP stream of frames. For each frame: `peek`, look up the node's key, `decode`, replay check
  on persisted `(boot_id, seq)`, store, commit, then send an ACK frame (same key, header node_id of the sender)
  with the highest committed `(boot_id, seq)`. A replayed or duplicate frame is not stored but is acknowledged.
  A bad magic, length, unknown node or bad tag closes the connection and is counted. Bounded connections,
  bounded buffers, idle timeout.
- A node whose NVS was erased restarts boot_id and is refused until the operator runs `--reset-node ID`.
  Give it a new key at the same time: with the old key, one captured or queued old frame restores the old
  replay state and the node's new records are discarded again.
- **Storage:** raw records 30 days, hourly per-node per-cell aggregates 1 year, incidents until deleted with a
  cap of 1,000 and their evidence copied. `PRAGMA journal_mode=WAL`, `synchronous=FULL`, a page-count cap,
  bounded expiry batches. All configurable.
- **Incidents:** events with `UNUSUAL` for the same `(rat, pci, frequency within 300 kHz)` from any node
  within 48 h of its latest event are one incident; it lists the nodes and the union of reasons. (48 h, not 24:
  a node repeats a persisting cell at its first sighting after the 24 h cooldown, so a 24 h window opened a new
  incident every day. Found by the end-to-end runs on tuning seeds.) Five or more different cells from
  one node within 10 min are grouped as one "many cells changed" incident. The same `(PLMN, cell_id)` reported
  on different keys by different nodes is shown on the incident. Operator states: open, explained, dismissed.
  A closed incident absorbs repeats and is reopened by a new cell, or by a reason, identity or listed network
  that this cell has not shown before, whatever the incident's other cells have shown.
  The cell list and the evidence of an incident are bounded (200 by default), so a flood of transmitters can
  push a cell out of both: the incident counts the events whose cell it does not list, says so, and links to a
  paged view of all its events (kept as long as raw events, 30 days).
  Show incidents per node-week against the budget of one.
- **Health:** a node is silent after 5 missed heartbeats; also show ring drops, events dropped, capture
  failures, free heap, rejected frames, a full rule table (heartbeat flag) and the last scan that did not
  cover its range. Silence is never treated as cells disappearing.
- **Dashboard:** timeline, cell list, node health, one explanation page per incident with each reason,
  observed and expected values and the ordinary causes from section 8. No external resources, no inline script,
  `Content-Security-Policy: default-src 'none'; style-src 'self'; form-action 'self'`, all received text
  escaped, semantic tables and headings, readable without colour. Changes are POST with a per-process token;
  the Host header must match the bound address. Binding other than loopback needs an explicit option and prints
  a warning: there is no login, and HMAC gives integrity, not secrecy.
- No outbound connections.

### 6.6 sim (city_sim) and the JSON record form

`py -3 -m sim.run --scenario NAME --seed N --out DIR` writes `DIR/node<id>.jsonl` and `DIR/truth.json`. The
simulator is written from sections 5 and 6 only; its author does not read section 8, `sentinel_rules.h` or the
rule sources.

JSON lines (also the firmware's `CSJ` form), times in node milliseconds, non-decreasing:

```
{"t":"obs","ms":..,"scan_id":..,"rat":"lte"|"nr","freq_khz":..,"pci":..,"layout":0..3,
 "mib":bool,"sib1":bool,"precise":bool,"barred":bool,"weak":bool,"sib1_no_mem":bool,
 "nprb":..,"ports":..,"rx_gain":..,"sib_band":..,"signal_cdb":..,"snr_cdb":..,"cfo_hz":..,"xtal_ppb":..,
 "tac":..,"cell_id":..,"plmns":[[mcc,mnc,digits],..],
 "nr_scs_khz":..,"nr_kssb":..,"nr_coreset0":..,"nr_ss0":..,"nr_ssb":..}
{"t":"cov","ms":..,"scan_id":..,"rat":..,"ranges":[[lo,hi],..],"start_ms":..,"duration_ms":..,
 "points":..,"not_tunable":..,"no_capture":..,"cells":..,"xtal_ppb":..,"rx_gain":..,
 "stopped_early":bool,"table_full":bool,"xtal_known":bool}
```

Absent values are 0, false or empty and follow the strict rules of `cell_record.h`. The observations of a
`scan_id` come before its `cov` line.

`truth.json`: `{"scenario":..,"seed":..,"learn_ms":..,"duration_ms":..,"nodes":[ids],
"changes":[{"id":..,"kind":..,"rogue":bool,"rat":..,"freq_khz":..,"pci":..,"on_ms":..,"off_ms":..,
"audible_nodes":[..]}]}`, one entry per cell that changes, benign or rogue.

Scenarios: benign `stable`, `new_small_cell`, `replanning`, `outage`, `event_cell`, `node_moved`; rogue
`clone_identity`, `strong_unknown`, `odd_tac`, `drive_by` (on 10 min), `cautious_copy` (copies a neighbour's
identity, frequency and PCI at a modest level). `drive_by` uses the frequency of the node's strongest real
cell, which the node watches; `drive_by_unwatched` uses a carrier no node has heard a cell on; `drive_by_short`
and `drive_by_unwatched_short` are the same passes in 2 min. All include fading, missed detections, missing
details and crystal drift. A pass interval option (`--pass-s`) keeps week-long runs small; where the 30 s cycle
takes over around a change, each node's place in the discovery rotation is drawn at random. Fixed seed,
identical output.

`py -3 -m sim.score DIR --replay PATH` converts each node file to frames with `tools/cell_record.py`, runs the
replay tool, forms incidents as in 6.5 and reports, as JSON: per change detected or not and after how long,
false incidents (matching no change), and node-weeks simulated.

## 7. Wire format

The byte layout is in `cell_record.h`. Frame sizes: observation 124, heartbeat 96, ACK 52, coverage
76 + 8n, event 80 + 12n; maximum 204.

### Golden vectors

Produced by a separate script from the layout tables only (not by the C or Python codec). Key: bytes
`00 01 .. 1f`. Both codecs must encode to and decode from these exactly.

`observation`: node 7, boot 3, seq 41, uptime 123456. scan 5, 1940000 kHz, PCI 37, LTE FDD, flags
MIB|SIB1|PRECISE, 50 PRB, 2 ports, gain 40, SIB band 2, signal -4780, SNR 960, cfo -35, xtal 9636, TAC 4321,
cell 26113, PLMN 001/01.

```
4353010107000000030000002900000040e20100000000005000000005000000
209a1d002500010007003202280254edc0030000ddffffffa4250000e1100100
0166000000000000010001000200000000000000000000000000000000000000
000000000000000000000000e3cfabaf3c1e9d2d778e3975e3086b1c
```

`coverage`: seq 42, uptime 123500. scan 5, start 1000, 2500 ms, xtal 9636, 2 points, 1 cell, LTE, flags
XTAL_KNOWN, gain 40, ranges 1940000 and 2140000.

```
4353010207000000030000002a0000006ce20100000000003000000005000000
e803000000000000c4090000a4250000020000000000010001042802209a1d00
209a1d0060a7200060a720009fdd86b9318be67422a5ecbc0082b68d
```

`heartbeat`: seq 43, uptime 180000. reset 1, flags XTAL_STORED|PSRAM, xtal 9636, heap 100000, stack 2048,
dropped 0, scans 12, capture failures 0, cells 3 of 96, events dropped 0, build `0.1.0`.

```
4353010307000000030000002b00000020bf0200000000003400000001060000
a4250000a086010000080000000000000c000000000000000300600000000000
302e312e30000000000000000000000042e5d37a2e7b5dc0af983350c63ae112
```

`event`: seq 44, uptime 200000. scan 6, 2140000 kHz, PCI 101, LTE, UNUSUAL, score 6, mask NEW_CELL|
NEW_PLMN|NEW_TAC, TAC 7777, PLMN 999/99, cell 500, signal -4000; reasons (1,2,-4000,0), (2,2,9990992,0),
(3,2,7777,0).

```
4353010407000000030000002c000000400d0300000000004800000006000000
60a72000650001010600030007000000611ee70363000200f401000060f00000
0102000060f0ffff0000000002020000507398000000000003020000611e0000
000000008d6cf6781aa85d83b52553bcc3559dd3
```

`ack` from the collector: node 7, boot 3, seq 41.

```
4353010507000000000000000000000000000000000000000800000003000000
29000000190ea59c1e6524b887333879c56234f7
```

## 8. Rules

A cell is `(rat, PCI, frequency within 300 kHz)`. States: **learned** (baseline) and **pending** (seen after
learning, not accepted). In learning mode everything heard is learned and nothing is reported; anything
transmitting then is learned as normal, so the operator reviews the list. After learning, nothing that was
reported enters the baseline without `accept`.

Persistence: a new cell is reported once it was seen in `new_confirm` distinct scans (`new_confirm_no_mib`
without a MIB). A changed broadcast value on a learned cell (identity, width, ports, barred, NR MIB) is
reported once `change_confirm` of its last 8 sightings that carried the value differed from the baseline, and
the latest one still differs; the differing values need not be equal, and need not be consecutive. A level or
frequency change needs `change_confirm` consecutive sightings. A scan without the detail neither confirms nor
resets. All reasons that hold at that moment go into one event, sorted by code, with `score` = sum of points.
An event repeats for a cell only with a new reason or after the cooldown, except that an event at the report
score is also sent if none was sent for the cell in this cooldown. Events below the report score are still
returned (without `UNUSUAL`) for the log.

| Code | Holds when | Points | observed / expected | Ordinary causes to print |
|---|---|---:|---|---|
| 1 NEW_CELL | confirmed cell not in the baseline | 2 | level / 0 | new site or sector, small cell, replanning, distant cell in unusual propagation |
| 2 NEW_PLMN | a PLMN of its SIB1 is on no learned cell | 2 | first such PLMN / 0 | network build-out, sharing, private or test network, first decode of a weak cell |
| 3 NEW_TAC | TAC not learned for that PLMN | 2 | TAC / 0 | tracking area replanning |
| 4 STRONG_NEW | new cell at least `strong_new_cdb` above the median of the learned cells of its RAT seen in the window: those within 100 MHz if 2 or more, else all of them; with fewer than 2 seen, the learned levels of all learned cells of its RAT; at least 2, same gain | 2 | level / median | a nearby small or temporary cell |
| 5 IDENTITY_CHANGED | learned cell, other cell identity (PLMN or TAC changes add their own reasons) | 4 | new / old cell id | a farther cell with the same PCI now stronger, replanning |
| 6 PLMN_CHANGED | learned cell, a PLMN added to its list, or its first one no longer listed | 4 | added (else new first) / old first PLMN | the same, network sharing, refarming |
| 7 TAC_CHANGED | learned cell, its first PLMN still listed, other TAC | 4 | new / old TAC | tracking area replanning |
| 8 IDENTITY_REUSED | this `(PLMN, cell id)` is learned on another key | 3 | this / other frequency in kHz | PCI replanning, refarming |
| 9 LEVEL_JUMP | learned cell at least `level_jump_cdb` above its level, after common shift | 2 | level / learned | multipath, moved object or antenna, antenna retilt |
| 10 WIDTH_CHANGED | MIB bandwidth differs | 2 | nprb / old | refarming, energy saving |
| 11 PORTS_CHANGED | MIB port count differs | 2 | ports / old | maintenance, energy saving |
| 12 BARRED_CHANGED | barred flag differs (LTE: needs SIB1) | 1 | 0 or 1 | maintenance, commissioning |
| 13 NR_MIB_CHANGED | SCS, k_SSB, CORESET0 or SS0 differs | 1 | `scs<<24 \| kssb<<16 \| coreset0<<8 \| ss0`, new / old | reconfiguration |
| 14 OUTSIDE_PLAN | new cell outside `config.plan` | 2 | frequency / 0 | newly licensed or repurposed spectrum, wrong plan |
| 15 NEW_CHANNEL | known PLMN, no learned cell of it within 300 kHz | 1 | frequency / 0 | new carrier |
| 16 FREQ_OFFSET | `freq_check`: PRECISE cell whose `reference - xtal_ppb` moved more than the threshold from its learned value (new cell: from 0); reference = median `xtal_ppb` of at least 2 learned cells seen in the window | 2 | relative ppb / learned | crystal drift, tuner residual, Doppler, small cell |
| 17 ABSENT | learned cell, presence at least the threshold over 10 or more covering scans, missed `absent_misses` in a row | 1 | misses / presence % | outage, energy saving, weak signal |
| 18 SHORT_LIVED | a reported pending cell then missed `short_lived_misses` in a row; the entry is removed | previous score + 1 | sightings / 0 | temporary cell, edge of reception |
| 19 ENV_CHANGED | 3 or more learned cells seen in the window and their median level shift exceeds `env_shift_cdb` | 0 | shift / 0 | node or antenna moved, obstruction, weather |

Relative frequency sign: `ppb` is the correction that nulls a cell and is computed as `corr - cfo / f`
(`NMs/scan.c:85-88`), so `reference - cell` is positive when the cell's carrier is higher than the anchors'.

Further behaviour:

- A missing MIB or SIB1 never produces a change reason and never erases a stored value.
- A learned cell that gets its first SIB1 after learning: if NEW_PLMN, NEW_TAC or IDENTITY_REUSED applies,
  report it after `change_confirm` and do not store it; otherwise store the identity. IDENTITY_REUSED alone
  scores 3 and is only logged.
- Common shift (median of latest minus learned level over learned cells seen in the window, at least 3) is
  subtracted before LEVEL_JUMP and STRONG_NEW. A transmitter operator can move it: raising half or more of
  the learned cells seen in the window (by copying them at higher power) moves the median up, and LEVEL_JUMP
  and STRONG_NEW then stop firing. With 2 of 4 cells raised by 20 dB and another port count, nothing reaches
  the report score (host test `driven_shift`). No rule closes this.
- STRONG_NEW needs a reference: a RAT (at the present `rx_gain`) with fewer than 2 learned cells has none. A
  new cell of it without SIB1 (every NR cell) then scores only NEW_CELL, 2, plus OUTSIDE_PLAN if that applies:
  in plan it is logged and never reported, however strong. LTE levels are not used for NR: the two are
  computed differently (`NMs/scan.c:131` from PSS power, `NMs/nr.c:224` from SSS correlation, code) and
  whether they compare is not known.
- Level baseline: running mean, moving only when the residual is under half the jump threshold, by
  `residual/32` clamped to +-50 cdB, and never more than 300 cdB from the level learned or accepted, so that
  a slow rise ends in LEVEL_JUMP. A different `rx_gain` restarts the cell's level statistics.
- The PLMN list is compared as a set: order, and a dropped entry other than the first, do not count.
- A pending cell that was never confirmed is dropped silently once it was missed `short_lived_misses` times
  and not heard for `window_ms` (10 min), so that a transmitter that comes back within that is counted on and
  confirmed. One that is off for longer than 10 min between appearances, each in a single scan, is never
  reported.
- Table (128 cells): learning fills at most 7/8 of it. With no free slot a new cell replaces, in this order, a
  pending cell that is gone, a learned cell unheard for 3 days, or the weakest pending cell if the newcomer is
  stronger (or as strong, against an unconfirmed one); otherwise it is refused. Refusals and removals of
  learned or confirmed cells are counted and put a flag in the heartbeat. Many strong transmitters can still
  fill the table.

A score of 4 means two ordinary reasons or one identity change. What this gives for the hard cases:

- A new, strong cell scores 4 with or without an identity, provided its RAT has 2 learned cells to compare
  with, so a real new small cell close to the node is reported once. That is intended: it is unusual there.
- A new, weak cell without SIB1 (for example a one-port transmitter) scores 2 and is only logged.
- A software base station with default settings (one port, no SIB1) on a real cell's PCI and frequency,
  and stronger, scores PORTS_CHANGED + LEVEL_JUMP = 4.
- One that copies ports, width and identity and stays modest scores nothing.
- A stronger copy of a learned TDD cell with the same width and ports scores LEVEL_JUMP (2) and is only
  logged: no identity is read on TDD, and a different frame layout is not a reason. For an NR cell the report
  score needs level, MIB and barred all to differ.

All weights and thresholds are assumed.

## 9. Test strategy

- Expected values never come from the code under test: FIPS 180-4 SHA-256 examples, RFC 4231 HMAC cases
  (including the long-key and truncated cases), the golden vectors above, and hand-written observation
  sequences with reason masks derived from section 8.
- cell_record: every golden vector both ways in C and Python; every truncation length, every strict rule with
  a re-sealed invalid frame, flipped bits in header, payload and tag; 100,000 seeded random buffers never
  accepted and never out of bounds; ring overflow, release and wrap-around.
- sentinel_rules: for every code one suspicious sequence that yields it and one benign sequence close to it
  that does not; missing details; missed scans; learning; save and load round trip and damaged input; full
  table.
- scan_plan: exact step sequence against point counts computed by hand (15 discovery slices, 25 slow LTE
  slices); no step overlaps a refused range; crystal median.
- collector: replay, forged tag, wrong key, oversized and split reads, HTML injection strings in node names,
  expiry, ack only after commit, loopback default.
- sim: determinism, scanner limits (no SIB1 where section 5 forbids it, merges, 32-cell cap).
- System: `sim.e2e` over scenarios and seeds (gate G2): the simulator, the codec, the C rule engine through
  `sentinel_rules_replay`, the collector over loopback, then ground truth. `sim/tests/test_e2e.py` needs the
  built replay tool named in `CS_REPLAY`.

## 10. Go or no-go gates

| Gate | Go when | If no |
|---|---|---|
| G0 interfaces and host code | host tests pass with MSVC and GCC, Python tests pass, golden vectors match in both | fix before anything else |
| G1 firmware links | CI build passes `radio_guard.ld` and `no_tx.cmake`; negative `no_tx` fixture fails | move buffers to PSRAM; if still no, reduce capacity |
| G2 detection in simulation | over 20 evaluation seeds not used for tuning (1001-1020 until the first review, 3001-3020 until the second, then 7001-7020): `strong_unknown`, `clone_identity`, `odd_tac` detected in at least 90 %, `drive_by` in at least 50 %; at most 1 false incident per node-week in the benign scenarios. `cautious_copy` is reported, not gated | change rules; do not go to hardware trials |
| G3 board | `selftest` reports 0 wrong; after start largest internal free block at least 32 KB; 24 h without reset | find the cause |
| G4 site has something to watch | at least 2 cells with a MIB heard at the node's position, and the known-strong one in at least 90 % of passes | move antenna or node; if none, the device is not useful there |
| G5 measurements | level: 99th percentile of a stable cell's deviation from its median below 8 dB over 72 h (else raise the jump threshold above it); watch cycle at most 60 s | change thresholds or plan |
| G6 frequency check | 99th percentile of relative ppb of stable cells below 500 over 72 h, warm and cold | leave `freq_check` off for good |
| G7 quiet trial | no false incident in 3 calendar weeks after learning. A 95 % Poisson upper bound of 1 per node-week needs 0 in 3 node-weeks, or 1, 2 or 3 in 4.7, 6.3 or 7.8 (computed) | retune on stored data, restart the 3 weeks |

## 11. Staged roadmap

| Stage | Content | Pass or fail test |
|---|---|---|
| S0 | research, this document, headers, host build | headers compile under MSVC `/W4 /WX` |
| S1 | cell_record (C, Python), sentinel_rules, scan_plan, replay tool | G0 |
| S2 | simulator and scoring | G2 |
| S3 | collector and forwarder | unit tests; end to end on one PC: golden and simulated frames piped into the forwarder appear on the dashboard, a replayed frame does not add a row |
| S4 | firmware and CI | G1 |
| S5 | one board on the bench, serial only (flashing is done by a person) | G3, G4; a record sealed on the board is accepted by the collector |
| S6 | measurement week | G5, G6, and measured scan times replace section 4.1 |
| S7 | learning (14 days) and quiet trial | G7 |
| S8 | several nodes | each passes G3-G4; one real change heard by two nodes is one incident |
| S9 (optional) | W5500 Ethernet on the node | G1 and G3 still pass with it, and SIB1 read rate within 5 points of serial-only |
| S10 (optional) | one-port and 5 MHz SIB1, SIB2 and more SIB1 fields, on a patched copy of the decoders | decodes generated test vectors with made-up identities |

## 12. Not verified

The firmware has not run on an ESP32-S3; it compiles and starts in QEMU, which has no radio. Not measured: timing,
level and offset spread, free RAM with the radio running,
SIB1 success on US bands (upstream reports reception in bands 1, 3 and 7 only, `NM/README.md`), and the
antenna at 1.9-2.1 GHz. Weights, thresholds, record rates and learning time are assumptions. No published
false-positive rate was found for a fixed broadcast-only LTE/NR monitor (`research/rogue-indicators.md`).
