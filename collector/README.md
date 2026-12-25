# collector

Receives authenticated records from the nodes over the LAN, stores them in SQLite, groups the events that
nodes marked unusual into incidents, and serves a dashboard. Python 3.12, standard library only; it imports
the codec from `tools/cell_record.py`. It does not re-run the node's rules, makes no outbound connection and
looks no cell up anywhere. The interface is `docs/ARCHITECTURE.md` section 6.5.

Run from the repository root:

```
py -3 -m collector --keys private/keys.json --db private/collector.db
py -3 -m collector.forward --to 127.0.0.1:7441 --keys private/keys.json --input PATH
```

Without `--input` the forwarder reads standard input. Reading a serial device directly has not been tried;
set the port up with your system's tools first. Keys file:

```
{"nodes": [{"node_id": 7, "name": "window", "key_hex": "<64 hex digits>"}]}
```

The dashboard is at `http://127.0.0.1:8441/`. Both listeners are loopback by default. To receive from node
hosts, give `--ingest` a private address and `--allow-lan-ingest`. `--allow-lan-web` does the same for the
dashboard, which has no login. Records are authenticated, not encrypted: they reveal where the nodes are.

Retention: raw records and the event log 30 days, hourly per-cell figures and the cell list 1 year,
incidents until deleted, at most 1,000 (closed ones are evicted first). `--raw-days`, `--aggregate-days`,
`--max-incidents` and `--max-db-mb` change these. When the size cap is reached the oldest raw records are
dropped early and counted on the Node health page. If that is not enough, records are refused (not
acknowledged) and counted as database errors. The cap does not include SQLite's write-ahead log.

After erasing a node's storage, run `py -3 -m collector --db FILE --reset-node ID`. Until then its records
are refused as replays; the forwarder is still sent an ACK for them, so **they are discarded, not held**.
Give the node a new key when you reset it, and put it in the keys file before it reconnects: with the old key
one captured or queued old frame restores the old replay state.

## Choices the architecture document does not make

- An authenticated frame whose payload breaks the strict rules is counted, acknowledged and not stored, so
  that it cannot block the node's queue.
- A closed incident absorbs repeat events. A cell it has not seen reopens it, and so does a reason, identity
  or listed network that this cell has not shown before.
- A "many cells changed" incident takes the node's events out of the single-cell incidents they were in.
- An incident keeps at most 200 events as evidence, the first 100 and the latest 100, and lists at most 200
  cells. When events come from further cells the incident says how many, and `/incident/N/events` pages
  through every event of the incident for as long as raw events are kept (30 days). After that only the
  evidence and the count remain, so a cell buried under a flood of decoys can be lost then.
- Times are estimated as the smallest (receive time - node uptime) seen in a boot, plus uptime. If the
  collector's clock is stepped forwards during a boot, times stay behind until the node restarts.

## Limits

- The forwarder sends only to loopback, private or link-local addresses.
- Anyone on the LAN can occupy the 16 ingest connections or the 16 dashboard connections.
- The forwarder's queue is in memory; restarting it loses what was not acknowledged.
- Without `--keys`, a damaged line that keeps its length holds up the forwarder until its queue overflows.
- The counts of refused frames restart with the collector.

Tests: `py -3 -m unittest discover -s collector/tests -t .`
