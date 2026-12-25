# Fake base station indicators: what a receive-only S3 node can see

Research survey, written 2026-12-24. Nothing here was measured by this project and nothing has run
on hardware. Claims are marked where it matters:

- **Sourced**: from a paper, specification or source file that is cited.
- **Code**: read in the pinned NoModem submodule (commit `9d2c0de`), not run.
- **Judgement**: this survey's own reasoning. Treat it as a design hypothesis.

A node can report that something is **unusual**, with reasons. It cannot show that a cell is an
IMSI catcher.

## 1. What the node receives

| Source | Fields | Limits (code) |
|---|---|---|
| LTE PSS/SSS | PCI, duplex mode, CP length, relative signal level, SNR, carrier offset | TDD and extended-CP cells get no MIB or SIB1 (`apps/cell_scan/main/scan.c:375`). Level is relative to the board's input, not dBm (`docs/getting-started.md:47`). |
| LTE MIB | bandwidth, PHICH configuration, SFN, antenna ports ([36.331 ASN.1][asn], `esp_sdr/dl_decode.h:130`) | The scanner keeps bandwidth, ports and SFN, not PHICH. |
| LTE SIB1, sometimes | PLMN list, TAC, cell identity, barred, band, TDD flag (`scan.c`, `sib1.c:29-58`) | Only 10, 15 and 20 MHz cells with 2 or 4 ports; 15 and 20 MHz need PSRAM (`scan.c:243-247`, `scan.c:390-395`). |
| LTE SIB2, not yet | access barring, random-access and uplink common settings, timers, uplink carrier ([36.331 ASN.1][asn]) | The only SIB2 read is a diagnostic written for NoModem's own test cell (`scan.c:330-351`). Its parser requires SIB2 to be first and rejects some options (`components/common/lte_phy/system_info.c:66-126`). Reading SIB2 on real cells is work not done. |
| NR SSB and MIB | SSB frequency, PCI, beam index, SFN, SIB1 subcarrier spacing, k_SSB, CORESET0, search space 0, barred (`cell_search.h:79-86`, `nr_scan.c:129-132`) | No NR SIB1, so **no PLMN, TAC or cell identity for NR**. |

Paths in this table and below are relative to `third_party/NoModem/`; bare file names are in
`apps/cell_scan/main/`.

Fields that are in SIB1 but that the scanner's parser currently skips or stops before:
`cellReservedForOperatorUse`, `intraFreqReselection`, `csg`, `q-RxLevMin`, `p-Max`,
`schedulingInfoList`, `si-WindowLength`, `systemInfoValueTag` ([36.331 ASN.1][asn], `sib1.c:45-57`).
NoModem already has a second parser that extracts the first SI period, the SI window and the value
tag (`components/common/lte_phy/system_info.c:13-64`), but the scanner does not call it.

Coverage limits (sourced from `README.md`, "Bands"): about 1840-2780 MHz only. LTE bands below that,
and NR n28 and n78, are not received. **2G is not received at all.** Much published IMSI-catcher
work concerns 2G ([SeaGlass][sg], [Dabrowski][dab]), so a 2G-only fake station is invisible to this
project.

## 2. Indicators

Verdicts: **Yes** = from data in section 1 (parser work may be needed). **Partly** = a weaker form.
**Not read** = broadcast, but in messages outside sync/MIB/SIB1/SIB2. **Phone** = needs an attached
phone, out of reach. **Hardware** = needs something the node lacks.

### 2.1 Identity and presence

| Indicator | Verdict | Who used it | Common benign causes (judgement unless cited) |
|---|---|---|---|
| New PCI + frequency not in the local baseline | Yes (LTE, NR) | [SeaGlass][sg] 5.2; [Dabrowski][dab] | New site or sector, small cell, temporary cell, PCI replanning, distant cell during ducting, receiver artefact (section 4) |
| New cell identity, TAC or PLMN | Yes (LTE with SIB1) | [Dabrowski][dab] 4.2 | Network build-out, re-homing to a new tracking area, a first successful SIB1 decode of an old weak cell |
| Same cell identity with a different TAC | Yes | [Crocodile Hunter][cw] `check_changed_tac` | Tracking area replanning |
| Same cell identity with a different PCI, frequency or bandwidth | Yes | [SeaGlass][sg] 5.4 (channel changes) | PCI replanning, refarming, carrier re-configuration |
| Same PCI + frequency now carrying a different cell identity | Yes | Judgement | PCI reuse by a farther cell that became the stronger one |
| Two cells with one PCI on one carrier | **Partly** | Literature: a careful attacker reuses a legitimate PCI ([Park et al.][park]) | The scanner merges candidates by PCI (`candidates.h:18-23`, `scan.c:444`), so a same-carrier clone is not listed twice. Only its side effects show (changed level, offset or SIB1) |
| MCC or MNC that is unassigned or unexpected for the place | Yes (LTE with SIB1) | [FBS-Radar][fbs] (invalid IDs), [Crocodile Hunter][cw] `check_mcc`/`check_mnc` | Private or test networks, border areas, a bad decode. Crocodile Hunter itself warns that a wrong configuration of this check causes false positives ([source][cw]) |
| Short-lived cell | Yes, limited by revisit time | [SeaGlass][sg] 5.2; [Dabrowski][dab] | Temporary cells, maintenance, marginal reception. See section 3 |
| Cell absent from an online database (WiGLE, OpenCellID) | Not used | [Crocodile Hunter][cw] `check_wigle` | Excluded by this project's scope: no lookups of real cells |
| Known cell disappears | Yes | Judgement | Outage, energy-saving carrier shutdown, refarming, weak signal |

A full LTE scan takes about 7 minutes and one band about 1.5 minutes (NoModem `README.md`, "Try
it"; not measured here). A station that is on for less than the revisit time can be missed.

### 2.2 Radio measurements

| Indicator | Verdict | Who used it | Common benign causes |
|---|---|---|---|
| Known cell much stronger than its history | Yes, relative dB only | [Crocodile Hunter][cw] `check_existing_rssi`; [SeaGlass][sg] 5.1 (with position models) | Multipath, weather, moved antenna or node, antenna retilt, a vehicle or door near the node |
| Very strong cell by absolute level (above -40 dBm) | **Hardware** (no calibrated dBm) | [FBS-Radar][fbs] V-A, for SMS-spam stations | Standing next to a real site |
| Cell seen from an implausible place ("moved") | Partly: fixed nodes can compare which of them hear a cell and how strongly | [SeaGlass][sg] 5.1 used moving sensors with GPS | Propagation change, ducting. SeaGlass could not detect an injected point 1 km or less from the mimicked site (simulation) |
| Carrier frequency offset differs from other cells measured by the same node | Partly (LTE with a MIB) | Judgement; this survey found no published evaluation for a receiver of this class | Home eNBs are allowed wider error; node crystal drift during a scan; Doppler; a poor offset estimate on a weak cell |
| Frame timing of a cell jumps relative to other cells | Partly (cycle timestamps exist, `scan.c`) | Judgement | Cell restart, unsynchronised FDD cells drifting, node clock drift |
| Sudden level step or alternating SIB1 content on one PCI (signal overshadowing) | Partly | Attack: [SigOver][sigover], which needs only 3 dB over the real cell | Collision between two real cells with one PCI, decode errors |
| Channel outside the operator's usual block, or in a guard band | Partly (LTE with SIB1: learned per PLMN) | [SeaGlass][sg] 5.4; [Dabrowski][dab] 4.1 | Refarming, newly licensed spectrum ([Dabrowski][dab] saw both a new allocation and an error in the regulator's published plan) |
| Radio-frequency fingerprint of the transmitter | **Hardware** (judgement: needs signal fidelity this radio is not known to have) | Feature class in [Devilray][dev] | Not assessed |
| Jamming of real carriers | Partly: all cells on a band vanish together | [Dabrowski][dab] 4.5 | Outage, local interference, node fault |

Frequency accuracy required of LTE base stations over 1 ms (sourced, [TS 36.104][ts104] table
6.5.1-1): wide area ±0.05 ppm, medium range and local area ±0.1 ppm, home ±0.25 ppm. A software
radio without a disciplined reference may be off by far more, but that is an assumption about the
attacker's equipment. At 2.1 GHz 0.1 ppm is about 210 Hz. The accuracy of the S3's offset estimate
is **unknown** and must be measured before this indicator gets any weight. Compare cells with each
other in the same scan; the board's own crystal error is in every reading.

### 2.3 Broadcast configuration

| Indicator | Verdict | Who used it | Common benign causes |
|---|---|---|---|
| MIB or SIB1 fields of a known cell change | Yes | [SeaGlass][sg] 5.3 (BCCH outliers, on GSM) | Operator reconfiguration, refarming |
| SIB1 content changes but `systemInfoValueTag` does not | Yes, after parser work | Judgement; check TS 36.331 before relying on what the tag must cover | Some fields may be exempt; node missed intermediate versions; tag wraps (0..31) |
| Parameters unlike the same operator's other cells | Yes, for read fields | [Dabrowski][dab] 4.4 (found most parameters uniform per operator, GSM); [SeaGlass][sg] 5.3 | Small cells and special sites are configured differently |
| SIB1 schedules fewer than two SI messages | Yes, after parser work | [Rayhunter][rhsib] "Incomplete SIB" (flags `schedulingInfoList` shorter than 2; informational severity) | Misconfigured or minimal cell, lab or private network ([Rayhunter docs][rhd]) |
| Very low `q-RxLevMin` (cell accepts very weak phones) | Yes, after parser work | Judgement | Rural coverage settings |
| `cellBarred`, reserved for operator use, or `intraFreqReselection` change | Yes (barred now, others after parser work) | Judgement | Commissioning, maintenance, test |
| CSG cell (closed subscriber group) | Yes, after parser work | Judgement | Home or enterprise small cell |
| SIB2 access barring or other common settings change | Partly (SIB2 reader not built) | [SeaGlass][sg] 5.3 by analogy | Congestion control during crowds or emergencies |
| Capabilities differ from before (antenna ports, bandwidth) | Yes | [Dabrowski][dab] 4.3 (GSM analogue) | Upgrade, carrier partly shut down to save energy |
| SIB3 reselection settings, empty or odd neighbour lists (SIB4, SIB5) | **Not read** | [Dabrowski][dab] 4.8 | Normal network planning |
| SIB6/SIB7 give 3G or 2G higher priority than LTE | **Not read** | [Rayhunter][rh67] "SIB6/7 Downgrade" | Legitimate legacy neighbours. See section 3 |
| NR MIB fields of a known NR cell change | Yes | Judgement | Reconfiguration, refarming |

### 2.4 Needs an attached phone: out of reach

None of these can be observed, and the project must not try.

| Indicator | Source |
|---|---|
| IMSI or IMEI requested without or before authentication | [Rayhunter][rhd] "IMSI Requested" |
| Connection release redirecting to 2G | [Rayhunter][rhd] |
| Null cipher in RRC or NAS security mode command | [Rayhunter][rhd]; [Dabrowski][dab] 4.7 |
| Attach or tracking-area reject causes, forced detach | [Devilray][dev] |
| Silent SMS, fraud SMS content | [SeaGlass][sg] 2.3; [FBS-Radar][fbs] |
| Measurement reports checked by the network | [Park et al.][park]; [TR 33.809 draft][tr] |
| Handover or reselection behaviour of a bait phone | [SeaGlass][sg] 5.5 |

Paging-based indicators are excluded by scope as well. A relay that forwards everything and changes
only unicast messages looks like the real cell on the broadcast channel, apart from level, timing
and frequency offset (judgement).

## 3. Published false-positive experience

- **SeaGlass** (two US cities, about two months each, GSM, moving sensors; [paper][sg]):
  - Signal-model outliers: 13 of 1137 base stations in Seattle. After inspection the authors thought
    none was likely a simulator; they named water paths, cells on wheels and multipath, and six were
    clearly interference, shadowing or a poor model fit.
  - With injected fake measurements (simulation), 53 of 66 flags were injected ones; the authors give
    a 20 % false-positive rate, meaning the share of flags, not of all base stations.
  - Short-lived filter: 10 cells in Seattle and 4 in Milwaukee lasted a week or less. Nine of
    Seattle's ten were artefacts of the start or end of the deployment or of rare reception.
    Turnover was about 5 base stations per week.
  - They found anomalies but could not call any of them a cell-site simulator without ground truth
    and several independent signatures.
- **Dabrowski et al.** (Vienna, GSM; [paper][dab]): very short-lived cells were mostly far cells
  received through tropospheric ducting or scattering, at very low level and high bit error rate.
  One operator's overnight reorganisation made many cells appear briefly. An unassigned network code
  was put down to a transmission error or maintenance.
- **Rayhunter** (phone-side, LTE):
  - SIB6/7 v1 fired on 2G or 3G entries at priority 0, the lowest, including every few minutes for
    one user in Australia. It was changed to compare against LTE priority
    ([issue 784][i784]). The "legacy neighbours but no LTE neighbours" case is still described by the
    maintainers as prone to false positives.
  - EFF states that some signatures that work in the US give false positives elsewhere, naming the 2G
    signature where 2G is still in service ([EFF, September 2025][eff]). No rates are published.
  - "IMSI Requested" can fire on an aircraft coming in to land ([docs][rhd]).
- **FBS-Radar** (China, SMS stations; [paper][fbs]): 0.05 % false positives measured from user
  corrections. That rate is for quarantined SMS using databases and message content, and does not
  carry over to this design.
- **Crocodile Hunter** ([repository][cr]) is unmaintained since December 2022. No false-positive
  study for it was found. Its score adds fixed points per check with a threshold of 20
  ([source][cw]); those weights were not evaluated in anything found.
- **Detector evaluations**: [Devilray][dev] tested seven public detectors and found coverage gaps in
  all of them (abstract only was read).

## 4. Typical benign causes and how to treat them

| Cause | What it looks like | Handling (judgement) |
|---|---|---|
| Carrier refarming (for example [EE refarming 3G spectrum, 2024][ee]) | Cells of one operator vanish and appear elsewhere, bandwidth changes, often many at once | Score a simultaneous multi-cell change as one network change; allow an operator to re-baseline |
| Small, home and enterprise cells | New weak or strong cell, unusual settings, may be powered off at times | Keep reasons separate; a stable new cell ages into the baseline |
| Temporary cells at events and disasters ([AT&T][att], [Vodafone UK][vf]) | New identity, strong, lives days | Cannot be told apart from a fake by broadcast alone; report it as new and short-lived |
| PCI replanning, including automatic (SON) | PCI changes while cell identity and TAC stay | Track cells by (PLMN, cell identity) when SIB1 is known, not by PCI alone |
| Tracking area replanning | TAC changes on many cells | Same as refarming |
| Propagation: ducting, weather, seasons, new buildings | Distant cells appear, levels shift, often together and at night or dawn | Require low-SNR new cells to persist; note changes common to several cells or nodes |
| Operator maintenance or energy saving | Barred flag, carrier disappears, ports or bandwidth drop | Keep time-of-day history |
| Node changes (moved, new antenna, reboot) | Every level or offset shifts at once | Detect a common shift and do not score individual cells |
| This receiver's artefacts | Images of strong cells 16, 32 or 48 MHz away (`scan.c:354`), wrong PCI from a weak synchronisation signal (`cell_search.h`, `CS_SSS_WEAK`), a cell dropping in and out near the decode limit | Require a MIB and repeated sightings before a cell counts as new; a missing SIB1 is not a changed SIB1. NR copies 48 MHz away are flagged, not removed (`nr_scan.c`) |

## 5. Consequences for the scorer (judgement)

1. No single indicator above justifies an alarm. SeaGlass reached the same position for its own
   signatures. Score several independent reasons and print each one.
2. Strongest observable combination: a new cell identity or TAC that is also short-lived, strong and
   configured unlike its operator's other cells. Each part alone has common benign causes.
3. Distinguish "not decoded" from "absent" and "unchanged". Weak cells often have no SIB1.
4. Learning mode records whatever is on air, including a fake station already there.
5. Fixed nodes lose SeaGlass's movement-based localisation. Several nodes help mostly to separate
   node-local effects from cell changes.
6. A quiet log is not evidence that no simulator is present: 2G, bands out of reach, stations on
   between scans, same-carrier clones and phone-side attacks are all blind spots.

Work needed before the "after parser work" rows exist: parse the rest of SIB1, schedule and parse
SIB2 and record PHICH. Before the offset and level indicators get weight: measure their spread on
lab signals.

## 6. 3GPP material

3GPP treats false base stations mainly from the side of phones and the network. TR 33.809 studies
protections such as signed system information and richer measurement reports (seen here only through
search summaries and a [draft][tr]; not read in full). Informative network-side detection from
measurement reports is described in TS 33.501 Annex E (cited second-hand, not read). This survey
found no deployed broadcast signature a passive node could verify.

## 7. What was not checked

- The full texts of TR 33.809, TS 33.501 Annex E, TS 36.304 and TS 36.331 procedures. SIB field lists
  come from Wireshark's copy of the 36.331 ASN.1.
- Newer Rayhunter or EFF findings after those cited. Rayhunter code was read from `main` around commit
  `e9332b3`.
- No study was found that measures false-positive rates for a fixed, broadcast-only LTE/NR monitor.
- NR-specific fake station detection work was barely searched.

[sg]: https://crysp.petsymposium.org/popets/2017/popets-2017-0027.pdf
[dab]: https://eprints.cs.univie.ac.at/6489/1/DabrowskiEtAl-IMSI-Catcher-Catcher-ACSAC2014.pdf
[fbs]: https://ccs.neu.edu/home/cbw/static/pdf/li-ndss17.pdf
[cr]: https://github.com/EFForg/crocodilehunter
[cw]: https://github.com/EFForg/crocodilehunter/blob/master/src/watchdog.py
[rhd]: https://efforg.github.io/rayhunter/heuristics.html
[rhsib]: https://github.com/EFForg/rayhunter/blob/main/lib/src/analysis/incomplete_sib.rs
[rh67]: https://github.com/EFForg/rayhunter/blob/main/lib/src/analysis/priority_2g_downgrade.rs
[i784]: https://github.com/EFForg/rayhunter/issues/784
[eff]: https://www.eff.org/deeplinks/2025/09/rayhunter-what-we-have-found-so-far
[sigover]: https://www.usenix.org/conference/usenixsecurity19/presentation/yang-hojoon
[park]: https://arxiv.org/pdf/2207.10999
[dev]: https://arxiv.org/abs/2605.19232
[tr]: https://www.3gpp.org/ftp/Inbox/SA3/Inbox/drafts/draft_S3-190960-TR33.809%20rev.doc
[asn]: https://gitlab.com/wireshark/wireshark/-/blob/master/epan/dissectors/asn1/lte-rrc/EUTRA-RRC-Definitions.asn
[ts104]: https://arib.or.jp/english/html/overview/doc/STD-T104v4_00/5_Appendix/Rel13/36/36104-d30.pdf
[ee]: https://www.ispreview.co.uk/index.php/2024/11/ee-uk-boosts-4g-and-5g-mobile-by-refarming-more-3g-spectrum.html
[att]: https://about.att.com/innovationblog/pop_up_cities
[vf]: https://www.vodafone.co.uk/newscentre/our-network/how-cows-support-festivals-and-special-events/
