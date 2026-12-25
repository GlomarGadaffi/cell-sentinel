# SPDX-License-Identifier: AGPL-3.0-or-later
"""py -3 -m collector --keys FILE --db FILE [--ingest 127.0.0.1:7441] [--web 127.0.0.1:8441]

Makes no outbound connections and looks nothing up anywhere.
"""
import argparse
import ipaddress
import sqlite3
import sys
import time

from .endpoint import parse_endpoint
from .health import Counters
from .ingest import IngestServer
from .keys import KeysError, load_keys
from .store import Limits, Store
from .web import WebServer

EXPIRE_EVERY_S = 60.0
PAGE_BYTES = 4096


def _loopback(host):
    return ipaddress.ip_address(host).is_loopback


def parse_args(argv):
    ap = argparse.ArgumentParser(prog="collector", description="cell-sentinel LAN collector.")
    ap.add_argument("--keys", metavar="FILE", help="keys file (keep it under private/)")
    ap.add_argument("--db", required=True, metavar="FILE")
    ap.add_argument("--ingest", default="127.0.0.1:7441", metavar="IP:PORT")
    ap.add_argument("--web", default="127.0.0.1:8441", metavar="IP:PORT")
    ap.add_argument("--allow-lan-ingest", action="store_true", help="let --ingest be a LAN or wildcard address")
    ap.add_argument("--allow-lan-web", action="store_true",
                    help="let --web be a LAN address. The dashboard has no login")
    ap.add_argument("--raw-days", type=int, default=30)
    ap.add_argument("--aggregate-days", type=int, default=365)
    ap.add_argument("--max-incidents", type=int, default=1000)
    ap.add_argument("--max-db-mb", type=int, default=1024)
    ap.add_argument("--reset-node", type=int, metavar="ID",
                    help="forget the replay state of a node whose storage was erased, then exit")
    args = ap.parse_args(argv)
    for name in ("raw_days", "aggregate_days", "max_incidents", "max_db_mb"):
        if getattr(args, name) < 1:
            ap.error(f"--{name.replace('_', '-')} must be at least 1")
    if args.reset_node is None and not args.keys:
        ap.error("--keys is required")
    try:
        args.ingest = parse_endpoint(args.ingest)
        args.web = parse_endpoint(args.web)
    except ValueError as e:
        ap.error(str(e))
    for option, allowed in (("ingest", args.allow_lan_ingest), ("web", args.allow_lan_web)):
        host = getattr(args, option)[0]
        ip = ipaddress.ip_address(host)
        if ip.is_loopback:
            continue
        if not allowed:
            ap.error(f"--{option} {host} is not loopback; it needs --allow-lan-{option}")
        if ip.is_unspecified:
            if option == "web":
                ap.error("--web needs one address, not a wildcard: the Host header is checked against it")
        elif not (ip.is_private or ip.is_link_local):
            ap.error(f"--{option} {host} is not a private address; the collector is for a LAN only")
    return args


def warnings_for(args):
    out = []
    if not _loopback(args.web[0]):
        out.append("WARNING: the dashboard has no login. Anyone on this network can read where the nodes "
                   "are and change incidents. The traffic is not encrypted.")
    if not _loopback(args.ingest[0]):
        out.append("WARNING: ingest is open to the network. Records are authenticated (integrity) but not "
                   "encrypted (no secrecy).")
    return out


def main(argv=None):
    args = parse_args(sys.argv[1:] if argv is None else argv)
    limits = Limits(raw_days=args.raw_days, aggregate_days=args.aggregate_days,
                    max_incidents=args.max_incidents, max_pages=args.max_db_mb * 1024 * 1024 // PAGE_BYTES)
    try:
        keys = load_keys(args.keys) if args.reset_node is None else {}
        store = Store(args.db, limits=limits)
    except (KeysError, sqlite3.Error, OSError) as e:
        print(f"collector: {e}", file=sys.stderr)
        return 1
    if args.reset_node is not None:
        found = store.reset_node(args.reset_node)
        store.close()
        print(f"node {args.reset_node}: " + ("replay state cleared" if found else "not in the database"))
        if found:
            print("If its storage was erased, give the node a new key, and put it in the keys file, before it "
                  "reconnects. With the old key one captured or queued old frame restores the old replay state, "
                  "and the node's new records are then discarded.")
        return 0 if found else 1
    counters = Counters()
    ingest = IngestServer(args.ingest, store, keys, counters)
    web = None
    try:
        ingest.start()
        web = WebServer(args.web, store, keys, counters)
        web.start()
        for line in warnings_for(args):
            print(line, file=sys.stderr)
        print(f"ingest {ingest.address[0]} port {ingest.address[1]}; dashboard http://{web.authority}/",
              file=sys.stderr, flush=True)
        while True:  # until interrupted
            try:
                store.expire()
            except sqlite3.Error as e:
                counters.add("store_error")
                print(f"collector: expiry failed: {e}", file=sys.stderr)
            time.sleep(EXPIRE_EVERY_S)
    except KeyboardInterrupt:
        return 0
    except OSError as e:
        print(f"collector: {e}", file=sys.stderr)
        return 1
    finally:
        if web is not None:
            web.stop()
        ingest.stop()
        store.close()


if __name__ == "__main__":
    sys.exit(main())
