# Fleet design input: nodes and collector

Written 2026-12-24. This is design input, not a description of anything built. No node firmware has been compiled
or run. Code references are to `third_party/NoModem` at commit `9d2c0de`; `NM/` below means that folder, and
`scan.c` and its neighbours are in `NM/apps/cell_scan/main/`.

Labels used:

- **Code**: read from the pinned upstream source.
- **Upstream**: stated in upstream's documentation, not checked by us.
- **Sourced**: from the cited web page.
- **Computed**: arithmetic.
- **Measured**: run on the development PC. Nothing was measured on an ESP32-S3.
- **Proposed**: a design choice.
- **Assumed**: our judgement, not verified.

See [us-bands.md](us-bands.md) for which spectrum a node can hear.

## Problems to settle first

1. **Reporting over Wi-Fi is not free.** The scanner drives the Wi-Fi radio as its receiver. It powers the PHY up
   "without the driver" (Code, `NM/components/common/esp_sdr/src/esp_sdr.c:175-188`) and locks interrupts while it
   captures (Code, `NM/components/common/esp_sdr/include/esp_sdr/esp_sdr_rx.h`, `esp_sdr_rx_capture_at`). Running
   the Wi-Fi driver in the same image is not shown anywhere upstream and may not work. It would also make the node
   transmit at 2.4 GHz. Options, in the order we would try them:
   - SPI Ethernet (for example a W5500 module). No radio conflict. RAM cost unmeasured, and the static image must
     end below `0x3fcb0000` (Code, `NM/components/common/esp_sdr/radio_guard.ld`).
   - USB serial to a small host that forwards to the collector. Simplest; needs a host per node.
   - Wi-Fi in alternating phases (receive, shut the PHY down, start Wi-Fi, send, stop). Unproven.
2. **Upstream's crystal calibration trusts the cells it hears.** With no stored value, a scan applies the correction from
   the first cell with a precise result (Code, `scan.c:455-458`), and `calibrate()` stores the value from the strongest cell
   in flash when it differs by more than 1 ppm (Code, `app_main.c:39-60`). A strong transmitter with a wrong carrier
   frequency could therefore rewrite the node's reference and hide its own error. The node firmware must not use
   this policy (see [Frequency error](#frequency-error)).
3. **The fields we would compare across time exist only for some cells.** PLMN, TAC and cell identity need SIB1,
   which the scanner reads only for FDD, normal CP, 10/15/20 MHz, 2 or 4 ports (15/20 MHz needs PSRAM) (Code,
   `scan.c`, `details()`). TDD cells give PCI and level only. NR gives a MIB and no identity. A one-port
   transmitter shows PCI, width and port count but no identity. The alerting must work from what is present and must
   not treat a missing SIB1 as normal.
4. **Neighbour lists are not available.** The scanner parses SIB1, and SIB2 only in diagnostic mode (Code,
   `scan.c`). Checks that compare a cell with its neighbour list need a new decoder. Leave them out of version 1.
5. **Timing needs a value the scanner does not export.** See [Relative timing](#relative-timing).

## Shape

```
node (ESP32-S3)                              collector (one LAN host)
scan -> observation records -> RAM ring  ->  verify -> SQLite -> baseline -> detectors -> incidents -> report
```

Proposed rule: **nodes measure, the collector decides.** A node sends raw observations and coverage. It holds no
baseline and raises no cell alert. Detectors can then be changed and re-run over stored data without reflashing.

## Record format

Proposed: a fixed little-endian binary record, encoded by a portable C11 module and decoded in Python with
`struct`. A fixed layout gives the authentication tag one unambiguous byte string and needs no parser on the node.

Header, 24 bytes:

| Field | Type | Meaning |
|---|---|---|
| magic | u16 | constant |
| version | u8 | layout version; unknown versions are rejected and counted |
| type | u8 | observation, scan summary, heartbeat, ack |
| node_id | u32 | assigned at provisioning |
| boot_id | u32 | increases at every boot, kept in NVS |
| seq | u32 | per boot, starts at 0, no gaps at the source |
| uptime_ms | u64 | node time when the record was queued |

Observation body, 76 bytes (computed):

| Field | Type | Meaning |
|---|---|---|
| scan_id | u32 | groups the observations of one pass |
| freq_khz | u32 | raster point |
| pci | u16 | 0-503 LTE; NR 0-1007 |
| rat | u8 | LTE or NR |
| layout | u8 | FDD/TDD, normal/extended CP |
| flags | u16 | has MIB, has SIB1, barred, precise frequency, precise timing, weak |
| band | u8 | derived from the application's own table (us-bands.md) |
| nprb | u8 | 0 without MIB |
| ports | u8 | 0 without MIB |
| rx_gain | u8 | gain table index in force |
| signal_cdb | i16 | relative level, 0.01 dB |
| snr_cdb | i16 | 0.01 dB |
| cfo_hz | i32 | offset as measured |
| xtal_ppb | i32 | crystal value this cell implies; valid only with "precise frequency" |
| frame_phase_cyc | u32 | subframe 0 start, cycle counter modulo 10 ms (0 to 2,399,999) |
| phase_t_ms | u32 | node uptime of that timing capture |
| tac | u16 | SIB1 |
| cell_id | u32 | SIB1, 28 bits |
| nplmn | u8 | 0-6 |
| reserved | u8 | zero |
| plmn[6] | 6 x (u16 mcc, u16 mnc, u8 digits) | unused entries zero |

With a 16-byte tag the record is 116 bytes (computed).

The **scan summary** record is as important as the observations. Without it "not seen" cannot be told apart from
"not looked for". It carries: ranges and step, start and end uptime, points visited, points not tunable, points
with no capture, stopped early, cell table overflow, gain, crystal value in force, records dropped from the ring,
reset reason, firmware build stamp. Upstream already counts the middle group (Code, `scan.c`, `scan_run`).

Two upstream limits to report as flags: the table holds 32 cells and 6 per raster point (Code, `scan.h:38`,
`scan.c:438`), and two cells with the same PCI within 300 kHz are merged into one (Code, `candidates.h:18-21`,
`scan.c:444`). The merge means a same-frequency clone of a real PCI is not seen as a second cell.

The record holds only cell broadcast fields. It must never grow a field about phones.

## Clock and ordering

A node has no battery-backed clock. Proposed: do not give it wall time at all.

- A node orders its own records by `(boot_id, seq)`.
- The collector stamps arrival time `recv`. Estimated observation time = `recv - (send_uptime - record_uptime)`,
  with `send_uptime` carried in each transmitted batch. The error is the network delay, which is far below what the
  alerting needs.
- Records queued in an outage keep correct times as long as the node did not reboot. Records lost in a reboot are
  lost; the new `boot_id` shows it.
- The collector host should use NTP if it has it. It should store a monotonic sequence of its own, so a wall-clock
  step does not reorder data.
- No decision may depend on two nodes' clocks agreeing closely.

## Authentication on a LAN

Threat (assumed): another device on the LAN injects, replays or alters records to create or hide alerts. A person
with physical access to a node is out of scope: the key can be read from flash unless flash encryption is used.

Proposed:

- A random 32-byte key per node, written at provisioning, never in the repository or the firmware image.
- Tag = HMAC-SHA-256 over header and body, truncated to 16 bytes (truncation to half the hash length is the floor
  given by [RFC 2104 section 5](https://www.rfc-editor.org/rfc/rfc2104#section-5)). Compare in constant time
  (`hmac.compare_digest` in Python).
- Replay: the collector keeps the last accepted `(boot_id, seq)` per node and accepts only larger ones.
- Acks from the collector carry the highest contiguous seq and a tag, so a forged ack cannot empty the ring.
- A rejected record increments a counter shown in the health report.
- Test vectors from [RFC 4231](https://www.rfc-editor.org/rfc/rfc4231), not from our own code.

HMAC gives integrity, not secrecy. Records reveal where the nodes are, so anyone who can sniff the LAN can learn
that. Use wired links or a segment you trust, or add TLS. TLS with pre-shared keys needs `ssl.HAS_PSK`, added in
Python 3.13 ([ssl docs](https://docs.python.org/3/library/ssl.html)); the PC used here has 3.12.10. Certificate
TLS works on 3.12 but adds certificate handling on the node. Which HMAC call ESP-IDF 6.1.1 offers was not checked.

The collector binds one configured LAN address, makes no outbound connections, and does no lookup of cells
anywhere.

## Node loss and buffering

- Ring of records in static RAM, fixed capacity, drop oldest, count what was dropped. 512 records x 116 bytes is
  58 KiB (computed), about 8.5 hours at 10 cells every 10 minutes (computed). Whether 58 KiB of internal RAM is
  available beside the scanner is unmeasured; size it from a measured heap, or use PSRAM.
- No observation buffering in flash: flash writes stall the CPU (Code, `NM/components/common/board_xtal/include/board_xtal.h`)
  and wear out. The one flash write per boot is `boot_id`, done before the radio starts.
- Heartbeat every 60 s, sent between raster points. A full scan takes about 7 minutes, about 14 without a known
  crystal (Upstream, `NM/README.md`), so a heartbeat cannot wait for the end of a pass.
- "Node silent" after 5 missed heartbeats is a health event with its own list. It never counts as cells
  disappearing: absence is only evaluated from a completed scan summary whose ranges cover the cell.

## Storage bounds

Measured: SQLite 3.49.1, an observation table of 16 columns, `WITHOUT ROWID`, plus two indexes, 200,000 synthetic
rows: 110.5 bytes per row. The real schema will differ; measure it again.

At 4 nodes x 10 cells x 144 scans a day (assumed load): 5,760 rows a day; 30 days is about 19 MB; a year without
thinning is about 2.1 million rows, about 230 MB (computed).

Proposed, all limits configurable:

| Data | Kept |
|---|---|
| raw observations and summaries | 30 days |
| hourly per-node per-cell aggregates (count, median level, spread) | 1 year |
| baseline (one row per node per cell) | while the cell is known |
| incidents and their evidence rows (copied, so raw expiry cannot remove them) | until the operator deletes them, capped count |

Cap the file with `PRAGMA max_page_count`, expire in bounded batches, and raise a health event near the cap. Use
WAL mode. `synchronous=NORMAL` in WAL mode can lose the latest transactions on power loss without corrupting the
database ([SQLite WAL docs](https://www.sqlite.org/wal.html)); since acks let the node discard data, use
`synchronous=FULL`, and ack only after commit.

## Baseline learning

Key: `(node, rat, freq_khz, pci)`. Keep the SIB1 identity as an attribute of that key, not part of it, so a changed
identity is visible as a change. Also index by identity `(PLMN, cell_id)` to find one identity on two keys.

Per entry: scans that covered it, scans that saw it, hours of day and days seen, median and MAD of level and SNR,
the set of identity tuples seen, width and ports, frequency error against anchors, timing against anchors.

Proposed rules:

- Learn for at least 14 days (two weekly cycles; assumed adequate) before any alert. Report "learning" until then.
- After learning, the baseline does not absorb anything that alerted. An operator accepts it or not.
- Slow adaptation of level statistics only, with a bounded step per day.
- Anything transmitting during learning is learned as normal. The collector must show the learned list for review.
- Robust statistics (median and MAD, with a floor of about 2 dB, assumed), because fading gives outliers.
- Presence probability per key from a Beta-Bernoulli count. A cell seen in 30 % of scans going missing says
  nothing; one seen in 99 % missing for a day does.

## Cross-node comparison at uncalibrated levels

`signal_db` is relative (Upstream, `NM/README.md`), depends on board, antenna and gain index, and upstream notes a
forced gain can be lost, raising the noise floor by up to 30 dB until re-forced (Code,
`NM/components/common/esp_sdr/src/esp_sdr_rx.c:45-47`). Proposed:

- Never compare raw dB between nodes. Compare each node with its own baseline, giving a residual per cell.
- **Common-mode removal:** in one scan, subtract the median residual of that node's established cells. A shift of
  everything is the node (antenna, gain, obstruction), and is a health event. A shift of one cell is about that
  cell.
- **Node moved:** if most established cells change level, disappear or are replaced in the same scan, raise one
  "node environment changed" event, suppress per-cell alerts and ask for relearning.
- **Agreement:** when several nodes cover the same frequency, record how many see the new or changed cell. It
  separates a local oddity from a real change and groups the event into one incident. Seen by only one node is not
  evidence against it: a weak transmitter may reach only one.
- With nodes in one building the levels will not locate a transmitter. At most report which node hears it best
  relative to that node's own offset, estimated from cells both hear (median of the differences).

## Relative timing

Can the hardware measure it?

- The PSS time the scanner keeps (`t_pss`) comes from a 1 MS/s search with two phases, so it moves in steps of 8
  raw samples, 0.5 us (Code, `scan.c:129`; computed). Upstream notes the PSS time of a weak cell can sit about 210
  samples (about 14 us) off (Code, `scan.c`, `capture_sf`).
- With a decoded MIB, the frame start is refined on a 15.36 MS/s grid, 65 ns a step (Code, `scan.c`, `read_mib`,
  `cycle_of_start`). It is a local variable of `details()` and is not stored in `struct cell`. The node firmware
  must export it, from its own copy or wrapper of that code.
- The counter is the CPU cycle counter at 240 MHz extended to 64 bits (Code,
  `NM/components/common/sdr_os/sdr_os.c:21`), with power management off (Code,
  `NM/components/modem/lte_netif/sdkconfig.lte:9`). It shares the crystal with the radio (assumed, standard for the
  chip).
- A fixed trigger latency of 2100 cycles is assumed by upstream (Code, `scan.c:161`). Its jitter is unmeasured.

So a step of 65 ns (20 m) is possible; the real repeatability is **unknown** and is the first thing to measure.
1 us of path is about 300 m (computed).

Proposed use: only differences between two cells on the same node. Choose a stable anchor cell. Measure anchor,
target, anchor, and interpolate the anchor's phase to the target's time. This removes a constant node clock error
without needing its value. At 10 ppm the anchor phase stays unambiguous (under half a frame) for gaps under 500 s
(computed), but curvature from temperature grows with the gap, so aim for seconds.

What it can tell:

- A known `(frequency, PCI, identity)` whose offset to the anchor jumps is transmitting from a different place or
  from different equipment. A copy of a real cell is unlikely to reproduce the timing (assumed).
- It is not a position. One difference gives at most a hyperbola, and only if the transmitters' own offsets were
  known, which they are not. Differences between co-located nodes (tens of metres, under 0.1 us) are too small.
- FDD needs a frequency reference and no common phase, TDD needs both
  ([CEPT](https://docdb.cept.org/download/1160); taken from a search summary, the PDF text was not read). Two FDD cells may drift against each other: at 0.05 ppm each,
  worst case 100 ns a second, 8.6 ms a day (computed). Learn each pair's stability and use timing only for pairs
  that hold still.

## Frequency error

Base station carrier accuracy is +-0.05 ppm (wide area), +-0.1 ppm (medium range, local area) and +-0.25 ppm
(home) ([3GPP TS 36.104 6.5.1](https://itecspec.com/spec/3gpp-36-104-6-5-transmitted-signal-quality), secondary
copy). The node's crystal is around +-10 ppm
([Espressif guidelines](https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp32s3/schematic-checklist.html))
and moves as it warms: upstream saw +1 to +3 kHz on its lab board (Upstream, `NM/docs/getting-started.md:221`),
which is about 0.5 to 1.4 ppm at 2.1 GHz (computed).

The crystal therefore swamps an absolute measurement, and cancels in a relative one taken close in time:
`cell error relative to anchor = xtal_ppb(anchor) - xtal_ppb(target)` (sign convention to be verified by test,
`scan.c`, `ppb_for`).

Proposed:

- Reference = median of `xtal_ppb` over established anchor cells, never the strongest or first cell. A new cell
  never contributes.
- Compare only precise results, bracketed by anchor measurements as for timing.
- Store the node's crystal value only from anchors, and report any step in it.
- Do not run frequency detectors in the first minutes after boot.
- Threshold to start: 0.25 ppm beyond the learned value of that cell, or 0.5 ppm from the anchors for a new cell
  (assumed). Replace both after measuring repeatability. If repeatability is worse than about 0.5 ppm, drop the
  detector.
- A transmitter on an undisciplined SDR oscillator would show it; a disciplined one would not (assumed). Absence of
  a frequency anomaly means nothing.

## Detectors and score

An incident carries reasons, each with the observed value, the baseline value, the nodes and the sample count.
Weights are **assumed** starting values; there is no data to fit them.

| Reason | Points |
|---|---|
| Same PLMN and cell identity on a second frequency or PCI | 3 |
| Known frequency and PCI, different PLMN, TAC or cell identity | 4 |
| New cell (frequency, PCI) after learning | 2 |
| ... and a PLMN not seen before at this site | +2 |
| ... and a TAC not seen before for that PLMN | +2 |
| ... and level well above the other cells of that band on that node | +1 |
| Frequency error outlier | 2 |
| Timing jump on a stable pair | 2 |
| Level jump after common-mode removal | 1 |
| Barred flag, width or port count changed | 1 |
| Established cell absent from completed scans | 1 |

Report as "unusual" at 4 points or more; list lower ones in a log only. No report wording may claim an identified
attack. Ordinary causes must be printed with the alert: new or reconfigured sites, temporary cells for events,
maintenance, weather, a moved antenna, a weak cell near the decoding limit. SeaGlass, a city-wide study, used
similar ideas (identity reuse, channel use, broadcast properties, change over time) and states it could not
confirm that its anomalies were caused by IMSI-catchers ([project page](https://seaglass.cs.washington.edu),
[paper](https://www.petsymposium.org/popets/2017/popets-2017-0027.php)).

## Alert statistics

Define first. Target: **at most one reported incident without a real change in the broadcast environment, per node
per week.** An incident is one episode of one cell, merged across nodes, with a cooldown, not one per scan. A real
new tower is not a false alert, though it is not an attack either; count it separately as "explained".

The budget is small. 10 cells x 1,008 scans a week is about 10,000 evaluations per node (computed), so the chance
of a false incident per evaluation must be near 1 in 10,000 over all detectors together.

Proposed controls:

- Require persistence: the condition in at least k of the last n covering scans (start 3 of 5, assumed). Scans
  are correlated, so do not compute the gain as independent probabilities.
- For level-only and absence reasons require two separate hours.
- A new cell with a decoded identity may be reported after 2 observations; do not make a short-lived transmitter
  wait hours. State the shortest transmission that can be caught: with 7-minute passes, one active for a few
  minutes can be missed entirely.
- One incident per cell per 24 hours; new reasons update it.

Showing that the target is met takes time. If incidents arrive as a Poisson process (assumed), zero false
incidents bounds the rate at one per week with 95 % confidence only after 3.0 node-weeks; one after 4.7, two
after 6.3, three after 7.8 (computed). Nodes at one site share their environment, so count calendar weeks, not
node-weeks: plan **at least 3 quiet weeks after learning**, then keep counting.

Keep raw observations from the trial and replay them when thresholds change. Do not tune and evaluate on the same
weeks.

A low false alert rate is easy with a deaf detector. Also test detection by injecting synthetic records (PLMN 001
and 999 only) for: cloned identity on a new frequency, identity change on a known PCI, new PCI with a new TAC,
brief transmission, strong cell with a frequency offset present during a scan. Injection tests the collector, not
the radio.

## What this cannot see

- Bands outside the radio's reach, and 2G/3G entirely (us-bands.md).
- Identity on TDD, NR, narrow or one-port cells.
- A clone on the same frequency and PCI as a real cell, unless it changes level, timing, frequency or identity.
- A transmitter active only between scans.
- Anything aimed at one phone that leaves the broadcast unchanged.
- Jamming is visible only as cells disappearing.

## Order of work

1. Record codec, tags and collector ingest, host-tested with vectors.
2. Coverage-aware presence baseline and the identity detectors. These need no new measurement.
3. Level detectors with common-mode removal.
4. Measure on hardware, on one node for a few days: level spread, `xtal_ppb` repeatability, frame-phase
   repeatability of a cell pair, scan duration, free RAM with the chosen backhaul.
5. Enable frequency and timing detectors only if step 4 supports them.

## Not verified

- Nothing here ran on hardware.
- No backhaul option was tried.
- The 3GPP figures come from a secondary copy. The CEPT statement was not read in the source document.
- The SeaGlass paper's text was not read; the statements come from its project page.
- Weights, thresholds, learning time and load figures are assumptions.
