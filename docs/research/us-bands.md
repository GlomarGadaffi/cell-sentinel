# US downlink spectrum against what a node can hear

Written 2026-12-24. Nothing here was measured on hardware. Upstream code references are to
`third_party/NoModem` at commit `9d2c0de`.

Claims are marked as follows.

- **Code**: read from the pinned upstream source.
- **Upstream**: stated in upstream's documentation, not checked by us.
- **Sourced**: from the cited web page.
- **Computed**: arithmetic on the above.
- **Assumed**: our judgement, not verified.

## Summary

- A node can see the US PCS (1930-1995 MHz), AWS (2110-2200 MHz), WCS (2350-2360 MHz) and 2.5 GHz (2496-2690 MHz)
  downlinks. It cannot see anything below 1 GHz, or CBRS, 3.45 GHz, C-band or millimetre wave.
- By licensed megahertz that is about one third of US downlink and TDD spectrum below 6 GHz (computed, see
  [How much is visible](#how-much-is-visible)). This is not a measure of coverage, cells or traffic.
- Upstream's default `scan` is not a good US plan. It spends time on 1840-1880 MHz, which in the US is phone
  uplink and not a downlink, and it misses LTE band 41 below 2620 MHz.
- Upstream labels US AWS and PCS cells with band numbers that can be wrong. The application should derive the band
  from its own US table.
- **A transmitter on 600, 700 or 850 MHz, or above 3 GHz, is invisible to this system.** The reports and the README
  should say so. No "nothing unusual" result covers those bands.

## What the code tunes

| What | Ranges (MHz) | Source |
|---|---|---|
| Stated radio reach | about 1840-2780 | Upstream, `README.md:67` |
| LTE `scan`, default | 1840-1880, 1930-2020, 2110-2200, 2350-2360, 2620-2690, every 100 kHz | Code, `apps/cell_scan/main/app_main.c:31-32` |
| LTE `scan <band>` | bands 1, 2, 3, 4, 7, 23, 25, 30, 66, 70 only | Code, `apps/cell_scan/main/scan.c:35-38`, `app_main.c:77-83` |
| LTE `scan <from> <to>` | any range given | Code, `app_main.c` (`cmd_scan`) |
| NR `nr` | sync-raster points of n3, n39, n25, n70, n34, n66, n40, n30, n41, n38, n7 | Code, `apps/cell_scan/main/nr_scan.c:23-28` |

2496-2620 MHz lies inside the stated reach but is not in the default LTE ranges. It can be scanned with
`scan 2496 2620` (code). Whether the radio actually locks at every one of these frequencies on a given board is not
verified. Upstream says its scanner has received cells in bands 1, 3 and 7 only, and calls the other ranges untested
(`README.md:420-421`). **US PCS (band 2/25), WCS and 2.5 GHz below 2620 MHz are therefore untested on hardware.**

## What a node reads from a cell

The often-repeated "10 MHz limit" does not match the pinned code.

| Cell type | What is obtained | Source |
|---|---|---|
| LTE FDD, normal CP, any width | PCI, signal, SNR, frequency offset, then width and port count from the MIB | Code, `scan.c:375` and the MIB read that follows |
| ... 10 MHz, 2 or 4 ports | plus SIB1: PLMNs, TAC, cell identity, barred, band | Code, `scan.c:390` |
| ... 15 or 20 MHz, 2 or 4 ports | plus SIB1, **only on a board with PSRAM** | Code, `scan.c:394`; `docs/getting-started.md:48-49` |
| ... 1.4, 3 or 5 MHz, or 1 port | MIB only | Code, `scan.c:390-394` |
| LTE TDD | PCI and signal only | Code, `scan.c:375`, `scan.c:557` |
| 5G NR | SSB frequency, PCI, beam index, signal, MIB. **No SIB1, so no PLMN, TAC or cell identity** | Upstream, `docs/getting-started.md:37` |

Upstream's documentation disagrees with itself about the 15/20 MHz path. `README.md:422` says operator details come
from 10 MHz cells and `README.md:381` lists 20 MHz details as not done. The code and `docs/getting-started.md:48`
include it. `apps/cell_scan/sdkconfig.defaults` enables PSRAM. Treat 15/20 MHz SIB1 as present in code and untested
by us.

## US bands

Band numbers and edges are 3GPP's, checked against a secondary table
([Wikipedia, LTE frequency bands](https://en.wikipedia.org/wiki/LTE_frequency_bands), not against TS 36.101
itself). US block edges are from
[47 CFR 27.5](https://www.law.cornell.edu/cfr/text/47/27.5),
[24.229](https://www.law.cornell.edu/cfr/text/47/24.229),
[22.905](https://www.law.cornell.edu/cfr/text/47/22.905),
[90.613](https://www.law.cornell.edu/cfr/text/47/90.613),
[96.11](https://www.law.cornell.edu/cfr/text/47/96.11) and
[30.4](https://www.law.cornell.edu/cfr/text/47/30.4).

### Visible

| LTE / NR | Downlink (MHz) | US use | Visibility |
|---|---|---|---|
| B2, B25 / n2, n25 | 1930-1995 | PCS A-G blocks | Full range scanned. LTE FDD: full detail subject to width. NR: MIB only |
| B4, B66 / n66 (lower) | 2110-2180 | AWS-1 and AWS-3 | Full range scanned. Same as above |
| B66 / n66 (upper), n70 (1995-2020) | 2180-2200 and 1995-2020 | AWS-4 and H block | Scanned. Use is changing, see below |
| B30 / n30 | 2350-2360 | WCS A/B | Full range scanned |
| B41 / n41 | 2496-2690 | BRS/EBS, TDD | NR: whole band in `nr`. LTE: only 2620-2690 by default, PCI only |

US band 7 does not exist in this range: 2496-2690 MHz is licensed as BRS/EBS (47 CFR 27.5(i)). A cell reported as
"band 7" by upstream in the US is in band 41 spectrum.

**AWS-4 and H block.** EchoStar sold its AWS-4, H-block and unpaired AWS-3 licences to SpaceX for direct-to-device
use. The licences moved to a trust on 2026-05-22, with final closing targeted for 2027
([EchoStar 10-Q](https://www.sec.gov/Archives/edgar/data/0001415404/000110465926121675/sats-20260930x10q.htm), as
summarised by search. We did not read the filing itself). Boost moved its customers off its own radio network in
November 2025 (secondary reports,
[US Mobile](https://www.usmobile.com/blog/what-network-does-boost-mobile-use/)). Our inference, **assumed**: a
terrestrial cell in 1995-2020 MHz is now unexpected. Do not alert on that alone, but it is worth a reason in the
score.

### Blind

| LTE / NR | Downlink (MHz) | US use | Why blind |
|---|---|---|---|
| B71 / n71 | 617-652 | 600 MHz | Below 1840 |
| B12, B17 / n12 | 729-746 | Lower 700 A-C | Below 1840 |
| B29 | 717-728 | Lower 700 D/E, downlink only | Below 1840 |
| B13 | 746-756 | Upper 700 C | Below 1840 |
| B14 | 758-768 | FirstNet (public safety) | Below 1840 |
| B5, B26 / n5 | 869-894 | Cellular 850 | Below 1840 |
| B26 | 862-869 | 800 MHz SMR | Below 1840 |
| B106 / B8 | 935-940 | 900 MHz private broadband | Below 1840 |
| n77 (part) | 3450-3550 | 3.45 GHz | Above 2780 |
| B48 / n48 | 3550-3700 | CBRS | Above 2780 |
| n77 | 3700-3980 | C-band | Above 2780 |
| B46 | 5150-5925 | Unlicensed LAA | Above 2780 |
| n258, n260, n261 | 24-48 GHz | Millimetre wave | Above 2780 |

The CFR's 3.7 GHz section now lists blocks up to 4140 MHz. We did not check the status of anything above 3980 MHz.
It is above the radio's reach either way.

### Ranges that must not be part of a US plan

| MHz | US use | Why skip |
|---|---|---|
| 1840-1850 | Not a mobile downlink | Nothing to find (assumed from the tables above) |
| 1850-1915 | PCS **uplink** (phones) | Phone transmissions. Nothing broadcast by a cell belongs here |
| 2305-2315 | WCS uplink (phones) | Same. Upstream does not scan it by default |

Upstream's default `scan` tunes 1840-1880 MHz. The scanner only looks for cell synchronisation signals there, but a
US node should not capture phone uplink at all. Do not call `scan` with no arguments, or `scan 3`, on a US node.

A TDD band (2496-2690 MHz) carries phone uplink on the same frequencies in other time slots. A capture can contain
it. The scanner decodes only cell broadcast, and cell-sentinel must keep it that way and must not store samples.

## Per carrier

Which carrier holds which layer changes by market. The list below of carriers actually seen on air comes from one
study of one venue (Notre Dame Stadium, Indiana, August to October 2025,
[arXiv 2604.04371](https://arxiv.org/html/2604.04371v2), Table II). It is an example, **not a national figure**. It
is a dense venue, and rural sites are likely to use narrower carriers and more low band (assumed).

| Operator | Visible carriers seen (downlink MHz, width) | What a node gets | Blind carriers seen |
|---|---|---|---|
| Verizon | B66 2120, 20 MHz | SIB1 with PSRAM | B13 751, B5 885 (10 MHz each); n77 3700 and 3800 (100 MHz each) |
| | B2 1962, 5 MHz | MIB only | |
| T-Mobile | n25 1974, 20 MHz | NR MIB only | n71 631, 20 MHz |
| | n41 2500 (100 MHz) and 2600 (90 MHz) | NR MIB only | |
| | B66 2147, 15 MHz | SIB1 with PSRAM | |
| | B2 1955, 10 MHz | SIB1 | |
| AT&T | B2 1940, 20 MHz | SIB1 with PSRAM | n5 873, B12 739 (10 MHz each) |
| | B66 2135, 10 MHz | SIB1 | |
| | B30 2355, 10 MHz | SIB1 | |

Computed from that table, for the seven visible LTE FDD carriers: 3 are 10 MHz (SIB1 on any supported board), 3 are
15 or 20 MHz (SIB1 needs PSRAM) and 1 is 5 MHz (no SIB1). All of this assumes at least 2 antenna ports.
**Recommendation: use PSRAM boards.**

Other sourced changes since that study, none of which we have mapped to specific frequencies:

- AT&T closed its purchase of EchoStar's nationwide 600 MHz and 3.45 GHz licences on 2026-07-28
  ([EchoStar 10-Q](https://www.sec.gov/Archives/edgar/data/0001415404/000110465926121675/sats-20260930x10q.htm),
  via search summary). Both are blind here.
- T-Mobile closed its purchase of UScellular's wireless operations on 2025-08-01
  ([press release](https://www.nasdaq.com/press-release/uscellular-completes-sale-wireless-operations-2025-08-01)).
  Cells in former UScellular areas may change identity. A baseline there may see a wave of real changes.

## How much is visible

**Computed**, from the block edges above. It counts licensed downlink and TDD spectrum from 600 MHz to 3.98 GHz. It
excludes 1995-2020 and 2180-2200 MHz because their use is changing, the unpaired WCS C/D blocks, unlicensed
spectrum, satellite and millimetre wave. The inventory is: 600 (35 MHz), lower 700 D/E (12), lower 700 A-C (18),
upper 700 C (11), band 14 (10), cellular (25), SMR (7), 900 (5), PCS with G (65), AWS-1/3 (70), WCS (10), BRS/EBS
(194), 3.45 GHz (100), CBRS (150), C-band (280).

| Group | MHz | Share |
|---|---|---|
| Visible | 339 of 992 | 34 % |
| Below 1 GHz, blind | 123 | 12 % |
| Above 3 GHz, blind | 530 | 53 % |
| FDD downlink below 3 GHz (excluding BRS/EBS), visible | 145 of 268 | 54 % |

These shares say nothing about how often a node will hear a given cell. We found no usable current data on the
share of US cells or connection time per band, so we give **no coverage percentage for the network**.

Our expectation, **assumed**: most urban and suburban sites of the three national carriers have at least one PCS,
AWS or 2.5 GHz carrier, so a node will usually have something from each nearby carrier to baseline. Rural and indoor
positions, where only low band arrives, may see few cells or none. A first survey with a real node should settle
this. The antenna is a further unknown: a board's 2.4 GHz antenna is off its design frequency at 1.9-2.1 GHz.

For detection this matters more than the percentage. Someone operating a false cell chooses the band. Low band is a
plausible choice because it carries far and into buildings, and this system would not see it. The system detects
changes in the bands it hears. It does not clear an area.

## Band labels need correcting

Code: without a usable SIB1 band, upstream labels a cell by the first matching row of its table (`scan.c:35-46`,
`scan.c:540`). It reads only the 6-bit SIB1 band field, so band 66 shows as the value 64 and falls back to the table
(`sib1.c:56`). For the US this gives:

| Frequency (MHz) | Upstream label | US reading |
|---|---|---|
| 1930-1990 | 2 | n2/B2, or B25 |
| 2110-2170 | 1 | B4 or B66. Band 1 is not a US band |
| 2180-2200 | 66 | B66 |
| 2620-2690 | 7 | B41 |

cell-sentinel should keep the SIB1 band (when below 64) and the frequency as separate fields, and apply its own US
table to the frequency. It should not use the band label as part of a cell's identity.

## Scan plan

### Timing basis

Upstream states about 7 minutes for a full LTE `scan` and about 1.5 minutes for `scan 1`, about twice that before
the crystal is calibrated (Upstream, `README.md:160-163`). The default ranges hold 3005 raster points (computed),
so that is about **0.15 s per point**. We use this figure below. It is **not measured by us**, it was stated for
upstream's own environment, and each newly decoded cell adds MIB and SIB1 time that we do not know.

For NR, upstream publishes no duration. Code: each tuning takes 22 captures on a 20 ms period (`nr_scan.c:18`, the
capture loop in `nr_scan`), so at least 0.44 s plus processing, which is probably the larger part.

### LTE point counts (computed)

| Set | Ranges (MHz) | Points | At 0.15 s |
|---|---|---|---|
| Upstream default | five ranges above | 3005 | 7.5 min |
| US discovery | 1930-1995, 2110-2180, 2350-2360 | 1453 | 3.6 min |
| Adds, low priority | 1995-2020, 2180-2200 | about 450 | about 1.1 min |
| B41 LTE | 2496-2690 | 1941 | 4.9 min |

### NR tunings (computed by replaying the grouping in `nr_scan.c`)

| Bands | Tunings | Lower bound of one sweep |
|---|---|---|
| n25, n66, n30, n41 (15 and 30 kHz) | 57 | 25 s of capture time alone |
| n70 (optional) | 3 | about 1.3 s more |

### Proposed schedule (assumed, to be tuned on hardware)

1. **Start-up.** Run `scan 1930 1995` first. It should find a cell to calibrate the crystal, which narrows the LTE
   search and is required for a usable NR sweep (`nr_scan.c` prints that NR is 10 times slower without it). If PCS
   is quiet, try `scan 2110 2180`.
2. **Survey** (learning period). US discovery ranges, then NR, then LTE 2496-2690 once. Repeat. A round is roughly
   10 to 15 minutes if NR takes a few minutes. The NR share is unknown.
3. **Watch** (normal operation), in three tiers:

| Tier | Content | Target revisit |
|---|---|---|
| 1 | Each carrier frequency already in the baseline, one raster point each | 30-60 s |
| 2 | US discovery ranges in slices of 10 MHz (101 points, about 15 s), one slice after each tier 1 pass | every point within about 10 min |
| 3 | NR sweep, and LTE TDD 2496-2690 | about every 30-60 min |

With 12 known carriers, a tier 1 pass is perhaps 2 to 15 s, depending on how often SIB1 is re-read (**assumed**, one
point costs 0.15 s without details). With a 15 s slice the cycle is about 30 s, and 1453 points make 15 slices, so a
new carrier is found within about 8 minutes, plus any NR sweep that interrupts.

A transmitter that is on for less than the revisit time can be missed. A new cell on a known carrier frequency is
caught by tier 1, and a new cell on a new frequency only by tier 2 or 3.

Notes for the application:

- Calling `scan_run` with one-point ranges gives tier 1 without changing upstream (code, `scan.c:420` onwards). We
  have not built or run this.
- A missing cell in one pass is weak evidence. Require several misses before reporting a change. TDD and weak cells
  come and go.
- Several nodes at different places hear different cells, so each should run tier 1 itself. Nodes close together
  could split tiers 2 and 3.

## Not verified

- No hardware run: tunability, sensitivity, timing and the 15/20 MHz SIB1 path on US bands.
- Band edges against the 3GPP specifications themselves.
- National distribution of channel widths per carrier. The only widths given are from one venue.
- The SpaceX and AT&T transaction details, which come from search summaries of the filings.
- Whether any US operator still runs terrestrial cells in 1995-2020 or 2180-2200 MHz.
