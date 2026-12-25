# sentinel: the node firmware

Receive-only cell monitor for an ESP32-S3 board with PSRAM. It scans with NoModem's scanner
(`third_party/NoModem`), feeds `components/sentinel_rules`, and reports on the serial console.
No transmit code, Wi-Fi, Bluetooth or network option is built in; `no_tx.cmake` checks the linked image.

**Status: compiles with ESP-IDF 6.1.1, never run on a board.** The portable logic in `logic/` and `components/` is
host tested. The files in `main/` have no tests of their own; `tools/qemu_boot.sh` runs their start-up in QEMU as far
as the radio's calibration and checks that the scanner's memory fits.

## Build (ESP-IDF 6.1.1)

    git submodule update --init
    cd firmware/sentinel
    idf.py -B build set-target esp32s3
    idf.py -B build build

For a board whose USB port is a USB-UART bridge, add `-D CONSOLE_UART=1` to both `idf.py` commands.

## First start

On the node's console (nothing typed is echoed; turn on local echo in the terminal if wanted):

    node 7
    key <64 hex digits, the same as this node's entry in the collector's keys file>
    selftest
    status

Without a node id and a key the node prints only the unauthenticated `CSJ` lines.

## Output

- `CSF <hex>`: one sealed record frame, for `collector.forward`.
- `CSJ {...}`: observations, coverage and events as JSON, unauthenticated, for the bench.
- `unusual: ...`: an event that reached the report score, with its reasons.
- Other lines are the scanner's and the node's own messages.

## Commands

| Command | Effect |
|---|---|
| `selftest` | the scanner's synthetic cell search, one RFC 4231 HMAC case, a fixed rule sequence |
| `status` | provisioning, radio, memory, ring, and every cell the rules hold |
| `learn` | shows the mode |
| `learn on`, `learn off` | (re)start learning; watch |
| `learn accept <lte\|nr> <MHz> <pci>`, `learn forget ...` | take a cell into the baseline; remove it |
| `plan`, `plan add <lo> <hi>`, `plan reset` | show the scan plan; add a range (MHz, until reset of the board); back to the US set |
| `node <id>`, `key <64 hex>` | provision; the key is never printed |
| `xtal`, `xtal set <ppb>`, `xtal clear` | the stored crystal correction |

## Behaviour to know

- Learning starts on a node with no stored baseline and ends after 14 days of learning time or with
  `learn off`. **Whatever is on air while it learns becomes normal**: read the `status` list afterwards.
- The baseline is saved when learning ends, after each `learn` command, and every 6 hours (also while
  learning, so that a power cut does not lose it).
- If a stored baseline cannot be read, the node watches with an empty one, says so, and does not save over the
  stored copy (it may be read again after a reset) until a `learn` command says the table in memory is wanted.
- The rule table holds 128 cells and learning fills at most 112. With no slot left a new cell displaces one that
  is gone or weaker, or is refused; the node then warns on the console and in its heartbeat.
- The LTE scanner stops at 32 cells in one call. The node resumes above the stop, at most 4 calls a range; an NR
  band has no such resume, so more than 32 cells in one band hide the rest of it.
- The crystal correction is derived once, while learning, from at least 3 cells with a precise
  measurement. A site with fewer needs `xtal set`; until then every search is the slow, wide one.
- Commands are collected during a scan and run after the current step. An NR step can take minutes, and
  no heartbeat or command is handled during it.
- With a UART console there is no way to tell whether a host is listening: frames leave the ring anyway.
- NVS is never erased automatically. If it cannot be opened, nothing is stored and no frames are sealed.
