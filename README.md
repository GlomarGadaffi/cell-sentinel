# cell-sentinel

Cheap ESP32-S3 nodes that listen to the LTE and 5G NR cells around them, learn what is normal where they
stand, and report cells that are new, moved or inconsistent, with an explained score. A small collector on the
LAN groups the reports into incidents and serves a dashboard. It is a basic rogue-tower detector and an RF
change log. It is built on [NoModem](https://github.com/jonathanmuller/NoModem)'s receive-only cell scanner.

**Status, 2026-12-25: never run on a board.** The firmware compiles with ESP-IDF 6.1.1 and boots in QEMU as far as
the radio's calibration; QEMU has no radio. Nothing has been flashed or measured on air. Every detection figure in
this repository comes from a simulator.

It cannot tell you an area is clear. It never says "IMSI catcher detected": it says "unusual", with reasons and
the ordinary explanations.

## Proven so far

"Proven" means a test or a simulation run on a PC (Windows with MSVC; the tests also with GCC on Ubuntu, in GitHub
Actions). Figures and commands: [docs/RESULTS.md](docs/RESULTS.md).

- The record codec: C and Python both reproduce golden frames made by a separate script; HMAC-SHA-256 passes
  RFC 4231 and SHA-256 the RFC 6234 vectors used.
- The rule engine, the scan plan and the firmware's portable logic pass their host tests.
- The firmware links with ESP-IDF 6.1.1 (about 400 KB), and `radio_guard.ld` and `no_tx.cmake` accept the image.
- Booted in QEMU with 8 MB PSRAM, the scanner's large buffers all fit in internal RAM, with about 26 KB left
  before the radio starts (`tools/qemu_boot.sh`, checked in GitHub Actions). In the first version that compiled
  they did not fit, and the node would never have scanned.
- Records go through the real C rule engine into the real collector, its forwarder and dashboard.
- In simulation gate G2 of the architecture is met: a strong unknown cell, a cloned identity, an odd tracking
  area and a 10-minute drive-by on a watched frequency were each detected 20 of 20 times on each of three sets
  of seeds, the last one run after the last change to the code. The benign scenarios gave 0.08, 0.11 and 0.07
  false incidents per node-week. **Those are averages over three nodes of which only one has anything happen to
  it.** For that node the rate was 0.20, 0.28 and 0.15, and its worst single week had 7 false incidents,
  against a budget of 1. In the run at the real scan cadence (5 seeds) and the one with 14 days of learning
  (10 seeds), a moved node averaged 1.40 false incidents in that week, over the budget.
- A 2-minute drive-by was detected 10, 7 and 9 of 20 times on a watched frequency and 5, 4 and 4 of 20 on an
  unwatched one. A careful copy of a neighbouring cell was detected 1, 1 and 3 of 20 times, and never by being
  recognised as a copy. A cell that disappears never raises an incident.

## Not proven

- **The firmware has never run on an ESP32-S3.** Nothing after the start of the radio has been executed.
- Whether internal RAM still suffices once the radio runs: the largest free block before it starts is about 7.5 KB.
- Scan times, signal levels and their spread, frequency offsets, stack use, SIB1 success on US
  bands, and the antenna at 1.9-2.1 GHz are all unmeasured.
- The simulator's radio model is assumed. Its false-alert and detection figures are not field figures.
- All rule weights and thresholds are assumed. None was fitted to real data.
- No published false-positive rate was found for a fixed broadcast-only LTE/NR monitor
  ([docs/research/rogue-indicators.md](docs/research/rogue-indicators.md)).

## Known gaps

- After a node's storage is erased, the collector refuses its records as replays but still acknowledges them,
  so they are discarded until `--reset-node` is run. Give the node a new key then: with the old key a captured
  old frame puts it back into that state.
- A clone of a learned TDD cell that only is stronger is logged and never reported, and an NR cell needs
  level, MIB and barred all to differ. A change of frame layout is not a rule.
- A changed identity, width or port count needs 2 differing sightings among the last 8; a transmitter seen
  less often than that against the real cell is not reported. Level and frequency changes need 2 in a row.
- A new cell that is on for one scan at a time and off for more than 10 minutes in between is forgotten each
  time and never reported.
- A transmitter that copies half or more of the cells a node hears, at higher power, moves the level shift the
  node treats as a change of surroundings, and the level rules stop firing.
- "Strong" needs something to compare with: with fewer than 2 learned cells of a RAT at a node, a new cell of
  that RAT without a readable identity (so any NR cell) is only logged, however strong.
- Two real cells that share a frequency and a physical cell ID and arrive at similar strength look like one
  cell whose identity keeps changing, and raise identity alerts again and again. The simulator does not
  produce this; how often a real position hears such a pair is not known.
- Enough strong transmitters fill the 128-cell rule table and hide weaker new cells; the node then says so.
  An NR band with more than 32 cells is not searched past them.
- The node sends no heartbeat during an NR scan step, which may take minutes; the collector may show it as
  silent.
- The crystal correction needs 3 cells with a precise measurement; with fewer it must be set by hand.
- With a UART console, frames are lost while the host is down.
- Acknowledgements carry no freshness of their own. This does not matter for serial, which has none, and must
  be settled before a node talks to the collector directly.

## What a node can and cannot see

From the pinned NoModem source and its README, detailed in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md):

- 1840-2780 MHz only. Low band, mid band above 2.78 GHz, 2G and 3G are invisible: about 34 % of licensed US
  MHz is visible (computed, [docs/research/us-bands.md](docs/research/us-bands.md)).
- Identity (network, tracking area, cell identity) is read only for some LTE FDD cells. Not for TDD, NR,
  1.4/3/5 MHz or one-port cells.
- A copy of a real cell on its own frequency and physical cell ID is not seen as a second cell.
- Uplink is never tuned by the US scan plan, and nothing about phones or subscribers is read or stored.

## Parts

| Path | What |
|---|---|
| `components/cell_record` | wire format, HMAC, store-and-forward ring (C11) |
| `components/sentinel_rules` | baseline and rules, runs on the node (C11) |
| `components/scan_plan` | what to tune, in which order (C11) |
| `firmware/sentinel` | the ESP32-S3 application, [its README](firmware/sentinel/README.md) |
| `collector` | LAN ingest, SQLite, incidents, dashboard, [its README](collector/README.md) |
| `sim` | made-up city, scanner model, scoring and end-to-end runs |
| `tools/cell_record.py` | the codec in Python |

## Run the tests

Clone with `git submodule update --init` if you want to build the firmware; the host tests do not need it.
Python 3.12, standard library only.

Windows (Visual Studio 2022 Build Tools, CMake, Ninja), from the repository root:

```
tools\hosttest.cmd build-host
set CS_REPLAY=build-host\sentinel_rules_replay.exe
py -3 -m unittest discover -s tools/tests
py -3 -m unittest discover -s collector/tests -t .
py -3 -m unittest discover -s sim/tests -t .
```

Linux (GCC; this is what CI runs):

```
cmake -S host -B build-host -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-host -j 2
ctest --test-dir build-host --output-on-failure
export CS_REPLAY=$PWD/build-host/sentinel_rules_replay
python3 -m unittest discover -s tools/tests
python3 -m unittest discover -s collector/tests -t .
python3 -m unittest discover -s sim/tests -t .
```

Without `CS_REPLAY` the tests of the chain through the C rule engine are skipped and say so.

Measure in simulation (20 seeds took about 20 minutes with 6 jobs on a shared 12-thread PC):

```
py -3 -m sim.e2e --replay build-host\sentinel_rules_replay.exe --seeds 1001-1020 --jobs 6 --out out.json
```

## Run the collector

See [collector/README.md](collector/README.md). It listens on loopback unless told otherwise, has no login,
makes no outbound connection and looks no cell up anywhere.

## Limits and rules of use

- Receive only. The build is meant to fail if transmit code of the SDR, Wi-Fi, Bluetooth or ESP-NOW is linked.
  `force_txon_mode` is linked and called by the receive path, only to force transmit off; the call that turns
  it on is in code the build check rejects. Whether the PHY calibration at boot radiates has not been
  measured.
- Scan data says where your nodes are. Keep it on your LAN.
- Check what the law where you are says about receiving cell broadcasts before you run a node. This project
  has not looked into it.

## Licence

AGPL-3.0-or-later ([LICENSE](LICENSE)), because the scanner uses srsRAN-derived code. `esp_sdr`, linked into
the firmware, is GPL-3.0-or-later.
