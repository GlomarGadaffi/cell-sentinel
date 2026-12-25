# Reusing the NoModem cell scanner

Source read: `third_party/NoModem` at commit `9d2c0de`. All `file:line` references below are relative to
that directory. Nothing here has run on hardware, and no firmware was compiled (ESP-IDF 6.1.1 is not
installed on the research machine).

Claim labels: **code** = read from the pinned source; **upstream** = stated in upstream docs or comments,
not reproduced; **simulated** = measured in a PC simulation for this note; **assumed** = inference.

## Findings that change the plan

1. **SIB1 is not limited to 10 MHz two-port cells.** At the pinned commit it is read on FDD, normal-CP
   cells of 10, 15 or 20 MHz with 2 or 4 ports; 15 and 20 MHz need PSRAM (code:
   `apps/cell_scan/main/scan.c:245`, `:390`, `:394`; upstream: `docs/getting-started.md`). The example
   table in the upstream README still says "10 MHz cells only" (`README.md:199`, `:202`).
2. **One-port cells never give SIB1** (`scan.c:390`, `:394`). srsRAN's eNB defaults to one port and
   50 PRB ([enb.conf.example](https://raw.githubusercontent.com/srsran/srsRAN_4G/master/srsenb/enb.conf.example)).
   A rogue cell built with defaults would show PCI, width, ports and signal, but no PLMN, TAC or cell
   identity.
3. **A cell that copies the PCI of another on the same frequency is merged with it.** Candidates are
   de-duplicated by PCI, keeping the higher SSS metric (`apps/cell_scan/main/candidates.h:18`), and by
   PCI within 300 kHz across raster points (`scan.c:444`). The detector can only see the change in
   signal, offset or SIB1, not two cells.
4. **Nothing upstream runs Wi-Fi alongside the SDR.** Treat alternation as unproven (see below).
5. **Upstream allocates heap after init** (see Memory). Reusing it unmodified cannot meet a strict
   "no heap after init" rule.

## What a scan yields

### LTE (`struct cell`, `apps/cell_scan/main/scan.h:23`)

`scan_run()` (`scan.c:422`) fills a caller array, sorted by frequency and PCI. Limits: 32 cells per scan
(`scan.h:38`; the scan stops when full) and 6 per raster point (`scan.c:438`).

| Field | Meaning | Present when |
|---|---|---|
| `khz` | 100 kHz raster point | always |
| `pci`, `sf`, `layout` | PCI; subframe of the PSS; FDD/TDD and CP type | always |
| `band` | band from frequency (`scan.c` table); the printed value prefers SIB1's band | always |
| `signal_db` | PSS power, relative dB, not dBm | always |
| `snr_db` | from the PSS correlation metric m as m/(1-m) | always |
| `cfo_hz` | offset from the raster point, relative to the crystal correction in force | always |
| `sss`, `weak` | SSS metric; weak hits are kept only if the MIB decodes (`scan.c:450`) | always |
| `nprb`, `ports`, `sfn` | from the MIB | MIB decoded (`nprb != 0`) |
| `ppb`, `xtal_ok` | crystal correction that would null this cell; `xtal_ok` = from the precise CRS sync | MIB decoded |
| `si.plmn[1..6]`, `si.tac`, `si.cell_id`, `si.barred`, `si.band`, `si.tdd` | SIB1 (`apps/cell_scan/main/sib1.c:29`) | `sib1` true |
| `sib1_no_mem` | 15/20 MHz decoder had no memory | - |

The `JSON` console line (`scan.c:581-`) omits `sfn`, `sss`, `weak`, `xtal_ok`. It emits `xtal_ppb` even
when `xtal_ok` is false, so an app must use the struct, not the JSON.

### When details are missing

| Case | What you get | Why (code) |
|---|---|---|
| TDD or extended CP | PCI, signal, SNR, offset only | `details()` returns at once (`scan.c:375`). Weak ones are dropped entirely. |
| MIB not decoded in 8 tries | same | `scan.c:204` |
| 1.4, 3 or 5 MHz | MIB fields, no SIB1 | `scan.c:390`, `:394` |
| 1 port | MIB fields, no SIB1 | same |
| 15/20 MHz without PSRAM | MIB fields, `sib1_no_mem` | `scan.c:245` |
| SIB1 not decoded in 8 tries, or parse failed | MIB fields, no SIB1 | `scan.c:259`, `:297` |
| Cell near -4 dB SNR or lower | no MIB | upstream: `docs/roadmap.md:13` |

"Missing SIB1" is therefore normal and must not score as unusual on its own. SIB1 that was present before
and is now absent is weak evidence at most.

Not extracted from SIB1: q-RxLevMin, p-Max, scheduling information (the parser skips or stops before
them). PHICH configuration from the MIB is used but not stored in `struct cell`. SIB1 is read with the
SI-RNTI only (0xFFFF); the scan path does not look for any phone's RNTI.

### 5G NR (`nr_scan.c`)

Per cell: frequency, band, PCI, SSB index, SCS, SFN, k_SSB, CORESET0, SS0, barred, `mib` flag, SSS
metric, offset, signal, SNR. No SIB1, so **no PLMN, TAC or cell identity** (upstream:
`docs/roadmap.md`). One entry per PCI and SCS within 300 kHz (strongest beam). Limit 32. Results are
printed only; they sit in a file-static array (`nr_scan.c:41`). n78 and n28 are out of the radio's range
(upstream: `README.md`, Bands).

### Coverage

FDD ranges: 1840-1880, 1930-2020, 2110-2200, 2350-2360, 2620-2690 MHz (`app_main.c`, `all_ranges`).
No coverage below 1840 MHz or above 2690 MHz, so most low-band and mid-3 GHz cells are invisible to the
detector. `scan <band>` picks ranges through `scan_band()`, where overlapping bands are shadowed by the
first table entry (for example 2110-2170 MHz always counts as band 1); pass explicit ranges instead.

## Durations

| Operation | Time | Label |
|---|---|---|
| `scan 1`, crystal stored / unknown | about 1.5 / 3 min | upstream (`README.md:160-162`) |
| all ranges, crystal stored / unknown | about 7 / 14 min | upstream (same) |
| example full scan: 3005 points, 4 cells | 455 s, about 150 ms per point | upstream (`README.md:196`) |
| self-test, per burst: search / identify | 41 ms / 534 ms | upstream example (`README.md:157`) |
| NR scan | no figure found; about 10 times slower without a stored crystal (`nr_scan.c`, printed warning) | - |

A watch list is possible: `scan_run()` with ranges `{f, f}` visits one point. A point with no cell costs
about 150 ms; a point with a cell adds the image check, MIB and SIB1 captures (**assumed** well under a
few seconds; not measured). This would let a node revisit known frequencies often and sweep the whole
spectrum rarely.

## Repeatability of signal and offset

**No repeatability measurement exists** in the upstream repo (searched docs and source comments). What
the code says:

- `signal_db` is relative to the receiver's input at a fixed gain table index (40, `app_main.c:199`). Do
  not compare it between boards, antennas or gain settings. PHY PLL tracking is disabled
  (`components/modem/lte_netif/sdkconfig.lte`). Temperature behaviour is unknown.
- It comes from **one** 1 ms burst: of 6 bursts in a round, the one with the best SSS (`scan.c:26`,
  `candidates.h:18`). There is no averaging over fading.
- `cfo_hz` is relative to whatever correction was set. During a scan with an unknown crystal the
  correction changes after the first good cell (`scan.c:457`), so offsets in one scan have two
  references. Store the crystal first and pass `shifts = 3`.
- The PLL leaves up to 730 Hz at RF (`components/common/esp_sdr/include/esp_sdr/esp_sdr.h:67`), which
  differs per frequency and correction. The scanner does not add it back into `cfo_hz` or `ppb`.
  `esp_sdr_get_lo_residual_hz()` reports it for the last tune.
- `ppb` contains the board's own crystal error (about 10 ppm, `scan.h:39`), which drifts. Compare a
  cell's `ppb` with other cells measured in the same scan, not with an absolute value. Use only
  `xtal_ok` values.

For scale: 3GPP base station frequency accuracy is ±0.05 ppm wide area, ±0.1 ppm local area and medium
range, ±0.25 ppm home ([TS 36.104 table 6.5.1-1, mirror](https://itecspec.com/spec/3gpp-36-104-6-5-transmitted-signal-quality);
the mirror does not state its release). At 2140 MHz, 0.25 ppm is 535 Hz.

### PC simulation (static channel, noise only)

Method: upstream `pss.c`, `sss.c`, `synth.c` built with MSVC (with a local 1024-point FFT in place of the
S3 kernel); 200 rounds of 6 bursts per SNR; one cell, offset +4.3 kHz, amplitude 150, search ±3 shifts;
per-burst values computed as `burst_cells()` does. SNR is per 16 MS/s sample. The synthetic burst holds
only PSS and SSS, so there is no traffic or other cell. The harness was temporary and is not in the repo.

| input SNR | detected | `signal_db` sd | `snr_db` mean / sd | offset sd, one burst | offset sd, best of 6 |
|---|---|---|---|---|---|
| +15 dB | 1200/1200 | 0.17 dB | 15.9 / 5.5 dB | 185 Hz | 116 Hz |
| +10 dB | 1200/1200 | 0.18 dB | 14.9 / 4.2 dB | 189 Hz | 170 Hz |
| +5 dB | 1200/1200 | 0.20 dB | 13.0 / 2.9 dB | 218 Hz | 205 Hz |
| 0 dB | 1200/1200 | 0.26 dB | 9.9 / 1.7 dB | 285 Hz | 270 Hz |
| -3 dB | 1200/1200 | 0.34 dB | 7.9 / 1.2 dB | 341 Hz | 324 Hz |

These are best-case floors for the PSS estimate. Real fading and interference will be much worse (by how
much is unknown). The CRS-based offset used when `xtal_ok` is set was **not** simulated. `snr_db` is a
poor scoring input: it neither tracks the input SNR linearly nor repeats well when strong.

Before choosing score thresholds, record on a bench: the same cells over hours and temperature, per
board (`lock <MHz>` prints signal and offset about once a second).

## Memory

All figures are from code; none were measured.

| Item | Size | Source |
|---|---|---|
| Radio dump banks, removed from the heap at link time | 192 KB at 0x3FCB0000-0x3FCE0000; `.data`/`.bss` must end below | `esp_sdr.c:24`, `radio_guard.ld` |
| Scan buffers (`SCAN_FLOATS`), may be static, caller-provided | 64 KB | `scan.h`, `scan.c:47` |
| "scan" task stack | 16 KB (upstream choice; high-water mark unknown) | `app_main.c:213` |
| PHY worker stack (static) | 6 KB | `phy_worker.c:7` |
| Decoder work arena (heap, once) | 27 KB | `vecstub.c:18` |
| 15/20 MHz tables and buffers (heap, on first such cell, kept) | about 31 KB plus REG tables | `lte20.h:62` |
| 15/20 MHz turbo workspace (heap, **per decode**, freed) | 128 KB, PSRAM preferred | `lte20_pdsch.c:215` |

Heap use after init: the turbo workspace above; `cell_regs.c:17-18` (malloc/free per 10 MHz cell);
lazy one-time blocks in `lte20` and `dl_rar.c`; console lines over 160 bytes (`sdr_console.c:152`).
`nr.c:82` (`polar`) is recursive, depth about 10. Run the radio buffers statically where the API allows
(`scan_init(mem)`), reserve the rest at boot by scanning once if possible, and record the exception.
The `heap` console command reports free heap and unused stack on a real board.

## Reusing the scanner without editing upstream

Recommended: our own app under `firmware/` that compiles the upstream sources by path.

- `EXTRA_COMPONENT_DIRS` = upstream `components/common` and `components/modem`; `MINIMAL_BUILD ON`, as
  `apps/cell_scan/CMakeLists.txt` does.
- `SDKCONFIG_DEFAULTS` = upstream `components/modem/lte_netif/sdkconfig.lte`, then ours (copy the
  settings from `apps/cell_scan/sdkconfig.defaults`, including `CONFIG_LTE_PHY_ANY_CELL=y` and PSRAM).
- Component sources: `scan.c pss.c sss.c synth.c sib1.c nr.c` from `apps/cell_scan/main`; not
  `app_main.c` and not `lab_shell.c`. Same `REQUIRES`, private include paths and per-file flags as
  upstream `main/CMakeLists.txt`.
- Start sequence as `app_main.c:191-200`: `sdr_os_init`, `pusch_arena_init`, crystal correction,
  `esp_sdr_init`, `esp_sdr_rx_set_lpf(0)`, `esp_sdr_rx_set_gain(40)`, `scan_init`. Scan task on core 1.
- LTE results: call `scan_run()` and convert `struct cell` to our own portable record. `calibrate()` is
  static in `app_main.c`; reimplement it with the public `scan_xtal_measure()`.
- NR results: a wrapper source that `#include`s `nr_scan.c` (instead of listing it) can read `g_found`
  and `g_n` after `nr_scan()`.
- Optional link-time `--wrap` hooks (they work only because caller and callee are separate files):
  `sib1_cell` (raw SIB1 bytes), `esp_sdr_mib_decode` (PHICH settings), `esp_sdr_set_freq_corr_ppb`
  (the correction in force, for the LO residual), `sdr_console_getc` (see next point).

Traps:

- **Any received console byte stops a scan** (`scan.c:415`). If reporting shares the serial console,
  host traffic aborts scans. Wrap `sdr_console_getc` to return -1, or never send during a scan.
- `sdr_console` writes the USB or UART FIFO directly; our framed output must go through the same writer
  or the scanner's progress lines will interleave with it. Use line framing with a prefix and a checksum.
- Keep upstream headers out of `components/`. `esp_sdr_tx.h` (pulled in by `scan.h`) uses GCC
  `__attribute__`, which MSVC rejects. The plain-C search and `candidates_test.c` did compile and pass
  with MSVC when `__attribute__` was defined away.
- Each image needs its own no-transmit check. `apps/cell_scan/no_tx.cmake` matches only `esp_sdr_dac_*`
  and `esp_sdr_tx_*`. It does not cover Wi-Fi or Bluetooth transmit, and `force_txon_mode` stays linked.
- Licences: `esp_sdr` is GPL-3.0-or-later, the rest AGPL-3.0-or-later (`third_party/README.md`).

## Reporting: Wi-Fi, Ethernet or serial

**Can the radio alternate with Wi-Fi in one boot? Not established.** Evidence against relying on it
(code):

- `esp_sdr_init()` powers the PHY without the Wi-Fi driver (`esp_sdr.c:176`) and there is no de-init.
- It leaves forced receive gain, a forced low-pass code, a custom LO frequency and divider
  (`esp_sdr_rx.c`, `rx_front_end`). Whether `esp_wifi_start()` restores all of this is unknown.
- The 192 KB bank reservation also applies while Wi-Fi runs, leaving roughly 160 KB of the main data RAM
  window below the banks for code in IRAM, static data and heap (**assumed** from the link script
  addresses). Whether the Wi-Fi driver and lwIP fit beside the scanner is unmeasured.
- Neither the NoModem sources nor the [esp-sdr README](https://raw.githubusercontent.com/ESPARGOS/esp-sdr/main/README.md)
  describe running both.

| Option | Assessment |
|---|---|
| Serial (USB or UART) to a host at the node | Works with existing code; needs the `getc` wrap. Good for the bench and first release. Needs a host per node. |
| SPI Ethernet, W5500 ([driver](https://raw.githubusercontent.com/espressif/esp-eth-drivers/master/README.md)) | Recommended for deployed nodes: no radio conflict. Extra module and wiring. RAM cost and any timing effect on captures are unmeasured; keep its task on core 0. |
| Wi-Fi after a reboot | Scan, keep results in RTC memory, `esp_restart()`, report over Wi-Fi with the SDR never initialised, restart. Avoids shared PHY state. Still carries the bank reservation unless built as a second app image. Needs a bench test. |
| Wi-Fi and SDR in one boot | Experiment only. |

Wi-Fi reporting transmits on 2.4 GHz. The project must state that "receive-only" means no transmission by
the cellular scanner; otherwise only the wired options qualify.

## SIB1 on 5, 15 and 20 MHz

**15 and 20 MHz: already implemented** by the `lte20` receive path (`scan.c:291`). Needs a PSRAM board
and hardware validation by us. No code work.

**5 MHz (25 PRB): not implemented.** Two routes, both require copying files into our tree and patching
them, including `scan.c`, whose dispatch is `scan.c:390-395`.

1. **Recommended: generalise `lte20` to 25 PRB** (a 5 MHz carrier occupies the central 300 subcarriers of
   the same 30.72 MS/s grid; **assumed** to decode correctly, untested).
   - `lte20_cell_set()` rejects anything but 75 and 100 (`lte20_pdcch.c:41`).
   - `L20_RIV_BITS` returns 12 for every width of 90 PRB or less (`lte20_priv.h:26`); 25 PRB needs 9.
   - DCI 1A is `15 + RIV bits` (`lte20_pdcch.c:36`). That gives 24 for 25 PRB, one of the ambiguous
     sizes, so 36.212 5.3.3.1.3 pads it to 25.
   - REG tables already handle 6 to 100 PRB (`components/common/lte_phy/cell_regs.c`); the CRS generator
     is written in terms of the width (`lte20_front.c`, `l20_crs`).
   - Audit every other use of `L20_NPRB` and `LTE20_NPRB`, PDSCH rate matching around PSS/SSS/PBCH, and
     capture filtering with a strong neighbour. Still needs PSRAM.
2. Generalise the 10 MHz decoder in `dl_rar.c`: it is fixed to 50 PRB (`NUSED 600`, `NCRS 100`,
   `nprb > 50` checks, a static assert on the 43-bit DCI word at `dl_rar.c:1588`). More invasive.

**One-port SIB1** matters more for detection than 5 MHz. It needs single-port equalisation in place of
the two-port (SFBC) combining, and different PDSCH resource-element mapping, because a one-port cell
reserves no REs for a second port's reference signals (36.211 6.3.5; not checked against the text here).
It applies to both decoders.

**Test vectors without a radio:** srsRAN's
[`pdsch_enodeb`](https://github.com/srsran/srsRAN_4G/blob/master/lib/examples/pdsch_enodeb.c) example can
write a downlink signal to a file (**assumed** suitable; not tried, and it may need changes to carry a
SIB1 on the SI-RNTI). Use made-up identities (PLMN 001 or 999) only.

## Open questions for the bench

1. Repeatability of `signal_db` and `ppb` on real cells, over hours and temperature.
2. Actual time per watched frequency with a cell present.
3. Free internal RAM and largest block after `scan_init`, and with Ethernet or Wi-Fi added.
4. Whether Wi-Fi works after SDR use, with and without a reboot.
5. Whether 15/20 MHz SIB1 decodes on the chosen board.
6. What two equal-PCI cells on one frequency produce.
