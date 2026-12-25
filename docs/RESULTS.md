# Results from simulation

Measured 2026-12-25 on one Windows 11 PC (MSVC 19.44, Python 3.12.10), code at commit `0b537e2`.

**Everything here is simulated.** The radio model, decode probabilities, fading, city, transmitter placement
and crystal behaviour are assumed (`sim/`); the scanner's limits are copied from reading NoModem's source, not
from running it. No board has run. None of these figures is a field false-alarm or detection rate.

## What ran

```
sim.run (made-up city, 3 nodes) -> tools/cell_record.py -> sentinel_rules_replay (the C rule engine)
  -> collector.ingest over loopback TCP -> collector.store (incidents) -> ground truth
```

`sim/e2e.py` does this for every scenario and seed. Each run is 9 days: 48 h learning, then 7 days watching,
so 3 node-weeks per run. The event frames sealed by the C tool go to the collector unchanged. Observation,
coverage and heartbeat frames are left out of these runs (incidents are formed from events only); the tests in
`sim/tests/test_e2e.py` send them through the forwarder.

Terms: a **change** is detected when an unusual event on its cell comes from a node that could hear it. An
incident is **rogue** if an event in it matches a rogue change, else **benign** if one matches a benign change,
else **false**. A node-week is one node watching for one week after learning.

| Run | Seeds | Seconds between passes | Learning | Command options | Data |
|---|---|---|---|---|---|
| evaluation | 1001-1020 | 600 | 48 h | `--seeds 1001-1020` | [eval-pass600.json](results/eval-pass600.json) |
| held out | 3001-3020 | 600 | 48 h | `--seeds 3001-3020` | [heldout-pass600.json](results/heldout-pass600.json) |
| real cadence | 1001-1005 | 30 | 48 h | `--seeds 1001-1005 --pass-s 30` | [eval-pass30.json](results/eval-pass30.json) |
| long learning, benign only | 1001-1010 | 600 | 14 days | `--seeds 1001-1010 --learn-h 336 --days 21 --scenarios ...` | [eval-learn14d.json](results/eval-learn14d.json) |
| tuning (old incident window) | 1-20 | 600 | 48 h | `--seeds 1-20` | [tuning-pass600-24h-window.json](results/tuning-pass600-24h-window.json) |

A node is assumed to make one scan cycle about every 30 s (ARCHITECTURE.md 4.1). With 600 s between passes it
looks far less often than that (about 33,000 observations per node-week against 305,000), except from 10 min
before a change to 2 h after it, where the 30 s cycle is simulated. The real-cadence run checks that this
thinning does not change the picture.

## Tuning and evaluation

Seeds 1-20 were used for tuning and 1001-1020 for evaluation.

One thing was changed after looking at the tuning seeds: the collector's incident window, from 24 h to 48 h.
The node repeats a persisting cell at its first sighting after a 24 h cooldown, so with a 24 h window every
such cell opened a new incident each day (53 incidents for 20 new small cells). The tuning figures were made
before it: 0.26 false incidents per node-week in the benign scenarios, 1.23 in `node_moved`, which would not
have met the gate.

**Seeds 1001-1020 are no longer held out.** A review read their first results and then changed the rules (how
changed values are counted, PLMN lists, level drift, the full table, repeated events), the simulator (more
drive-bys, a random place in the scan rotation) and the collector. The changes answer ways found to evade the
rules, not particular seeds; no weight or point threshold changed. Seeds 3001-3020 were run after the last
change to the code, and nothing was changed after seeing them. (An earlier start of that run was stopped half
way, when the simulator's slow-sweep model was found wrong; none of its figures were used.)

The same benign scenarios of seeds 3001-3020 were also run with the engine from before the review
(`52fdcce`) and the present simulator: 37 false incidents with both, 201 benign ones before and 199 now.

## Rogue scenarios

Detected, of 20 seeds. "Delay" is from the transmitter coming on to the first unusual event.

| Scenario | 1001-1020 | 3001-3020 | 30 s cycle (5 seeds) | Median / max delay, 1001-1020 | Gate G2 |
|---|---|---|---|---|---|
| `strong_unknown` | 20/20 | 20/20 | 5/5 | 30 s / 30 s | at least 90 %: **met** |
| `clone_identity` | 20/20 | 20/20 | 5/5 | 30 s / 19 min | at least 90 %: **met** |
| `odd_tac` | 20/20 | 20/20 | 5/5 | 30 s / 60 s | at least 90 %: **met** |
| `drive_by` (10 min, watched frequency) | 20/20 | 20/20 | 5/5 | 195 s / 5 min | at least 50 %: **met** |
| `drive_by_unwatched` (10 min) | 19/20 | 19/20 | 5/5 | 150 s / 7.5 min | not gated |
| `drive_by_short` (2 min, watched) | **10/20** | **7/20** | 3/5 | 53 s / 90 s | not gated |
| `drive_by_unwatched_short` (2 min) | **5/20** | **4/20** | 0/5 (heard 1) | 60 s / 90 s | not gated |
| `cautious_copy` | **1/20** | **1/20** | 0/5 | 35 min (the one) | not gated |

**A drive-by figure depends on the frequency and the duration.** A node watches the frequencies it has heard a
cell on every cycle; any other is looked at once per discovery round, about 7.5 min, and not during a slow
sweep (14.5 min in every 45, computed from the plan). `drive_by` uses the frequency of the node's strongest
real cell, the easiest case. In the 2-minute pass on a watched frequency the transmitter was heard by some node
20 of 20 times and reported 10 and 7 times; on an unwatched one it was heard only 6 of 20 times.

Controls, using the `stable` run of the same seed, where the rogue is not on air:

- any unusual event from a node that heard the rogue, in the time window a detection is counted in: none, in
  160 cases for each set of 20 seeds (none of 40 in the 30 s run). This is the control that could have failed.
- an unusual event on the rogue's own cell: none. Only `cautious_copy` has a real cell there, so for the other
  scenarios this one cannot fail.

20 of 20 still allows a miss rate of about 14 % (one-sided 95 % bound, computed).

**These rogues are not hard ones.** All are LTE FDD transmitters that the scanner can read in full (MIB and
SIB1), placed 40-400 m from node 1 (the drive-bys pass within 40 m), and apart from `cautious_copy` well above
the noise, `strong_unknown` 8-15 dB above the strongest real cell. See `sim/scenarios.py`.

Neither `cautious_copy` detection is the copy being recognised. In seed 1010 node 2 had never heard the real
cell, so the copy was, to it, a new cell with a new tracking area. In seed 3018 node 2 had heard the real cell
but never read its identity (the reasons, new tracking area and level jump, arise only then): the copy made it
stronger and readable.

## False alerts

Incidents that match no change, per node-week. Gate G2 and the alert budget allow 1.

| Benign scenario | 1001-1020 | worst seed | 3001-3020 | worst seed | 30 s cycle, 5 seeds | 14 days learning, 10 seeds |
|---|---:|---:|---:|---:|---:|---:|
| `stable` | 0.02 | 0.33 | 0.00 | 0.00 | 0.00 | 0.00 |
| `new_small_cell` | 0.00 | 0.00 | 0.00 | 0.00 | 0.07 | 0.00 |
| `replanning` | 0.02 | 0.33 | 0.00 | 0.00 | 0.00 | 0.00 |
| `outage` | 0.13 | **1.33** | 0.35 | **1.33** | 0.13 | 0.10 |
| `event_cell` | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| `node_moved` | 0.25 | **2.33** | 0.27 | **1.67** | 0.33 | 0.43 |
| **all benign** | **0.069** (25 in 360) | | **0.103** (37 in 360) | | **0.089** (8 in 90) | **0.089** (16 in 180) |

Gate G2 ("at most 1 false incident per node-week in the benign scenarios") is **met** pooled and for the mean of
every scenario in all these runs. Single seeds exceed it in `outage` and `node_moved`.

In the 1001-1020 and 14-day runs every false incident was a cell the node **had not heard while learning**; in
the 3001-3020 run all but 2 of 37 were. Most were in `outage` or `node_moved`: a weaker cell became audible when
a site went off or the node moved. 14 days of learning did not remove them.

**False is not the whole load.** A real new cell also raises an incident, as it should. In the benign scenarios
an operator had 0.66 incidents per node-week to look at (false and benign together) on seeds 1001-1020 and 0.66
on 3001-3020, 0.81 in the 30 s run; 1.95 in `replanning` on seeds 1001-1020.

## Benign changes: what is flagged

Seeds 1001-1020, changes some node could hear.

| Change | Flagged |
|---|---|
| new small cell | 20 of 20 |
| temporary event cell | 40 of 40 |
| replanning, new PCI | 67 of 87 |
| replanning, new tracking area | 47 of 71 |
| node moved, cell appears | 24 of 140 |
| node moved, level changes | 24 of 257 |
| replanning, old PCI gone; outage; node moved, cell gone | 0 of 89, 0 of 106, 0 of 138 |

A cell that goes away scores 1 (`ABSENT`), below the report score of 4, so it **never raises an incident** on
its own. Whether it reached the event log was not measured here.

## What is missed

- **A careful copy of a real neighbour** (same identity, frequency and PCI, a similar level, a good
  oscillator). The scanner merges it with the real cell. This is the main hole, and no rule in version 1 closes
  it.
- **Anything that disappears**: outages, a cell switched off, a jammed or shielded node. It is at most a log
  entry. A silent node appears on the health page.
- **A transmitter that is on briefly**: less than a discovery round (about 7.5 min, longer during a slow
  sweep) on a frequency that is not watched. At 2 minutes, a pass on a watched frequency is missed about half
  the time or more too.
- **A stronger copy of a real TDD cell** with the same width and ports: it is logged, never reported (from the
  rules, not simulated). An NR copy is reported only if level, MIB and barred all differ.
- **A change seen too rarely**: a changed identity, width or port count needs 2 differing sightings among the
  last 8; level and frequency changes need 2 in a row.
- **A cell behind very many others**: enough strong transmitters fill the 128-cell table (the node then says
  so), and an NR band is not searched past 32 cells.
- **Anything on air during learning** is learned as normal.
- **Many real changes**: about a quarter to a third of replanned cells that a node could hear, and most level
  changes after a node was moved.

Not simulated, so nothing is known about detection:

- a rogue on NR, on TDD, on 1.4, 3 or 5 MHz, or with one antenna port: no SIB1 is read, so no identity reason
  can apply. By the rules (ARCHITECTURE.md section 8) such a cell scores 4 only if it is also strong; a weak
  one scores 2 and is only logged;
- a rogue far from every node, or barely above the noise;
- a strong transmitter on a real cell's frequency and PCI;
- anything below 1.84 GHz or above 2.78 GHz, and 2G or 3G, which the hardware cannot receive at all;
- the frequency-offset check, which was off.

## Checks of the method

- `sim/score.py` groups events into incidents with its own code. Its counts differed from the collector's in
  1 of 280 runs of seeds 1001-1020, 9 of 280 of seeds 3001-3020 (6 `replanning`, 2 `node_moved`, 1 `outage`)
  and 1 of 70 real-cadence runs. Why they differ on 3001-3020 was not looked into. The figures above
  are the collector's.
- The wider incident window can also absorb a false event into a rogue incident on the same cell within 48 h.
- The nodes of one run share one city, so their results are not independent. Three node-weeks per run is not
  three separate trials.
- The collector's clock was the simulated time, with no delay, outage or clock error.
- Frames used the golden-vector key and made-up identities (PLMN 001-01, 001-02, 999-99).

## Reproduce

```
tools\hosttest.cmd build-host
py -3 -m sim.e2e --replay build-host\sentinel_rules_replay.exe --seeds 1001-1020 --jobs 6 --out out.json
```

The output is deterministic for one Python version. On a 12-thread PC shared with other work a 600 s run of 20
seeds took about 20 minutes with 6 jobs. A 30 s job held about 0.9 GB of memory (observed once).
