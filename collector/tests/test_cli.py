# SPDX-License-Identifier: AGPL-3.0-or-later
"""The two commands as an operator runs them, on loopback: golden lines in, dashboard out."""
import json
import queue
import re
import subprocess
import sys
import threading
import unittest
import urllib.request
from pathlib import Path

from collector.store import Store

from .support import (GOLDEN_COVERAGE, GOLDEN_EVENT, GOLDEN_HEARTBEAT, GOLDEN_OBS, KEY, frame, header, heartbeat,
                      temp_dir)

ROOT = Path(__file__).resolve().parents[2]
LINES = "boot noise\n" + "".join(
    f"CSF {f.hex()}\r\n" for f in (GOLDEN_OBS, GOLDEN_COVERAGE, GOLDEN_HEARTBEAT, GOLDEN_EVENT))


class EndToEnd(unittest.TestCase):
    def setUp(self):
        self.dir = temp_dir(self)
        self.keys = self.dir / "keys.json"
        self.keys.write_text(json.dumps({"nodes": [{"node_id": 7, "name": "window", "key_hex": KEY.hex()}]}),
                             encoding="utf-8")

    def run_module(self, *args, text=None):
        return subprocess.run([sys.executable, "-m", *args], cwd=ROOT, input=text, capture_output=True,
                              text=True, timeout=60)

    def start_collector(self):
        proc = subprocess.Popen(
            [sys.executable, "-m", "collector", "--keys", str(self.keys), "--db", str(self.dir / "c.db"),
             "--ingest", "127.0.0.1:0", "--web", "127.0.0.1:0"], cwd=ROOT, stderr=subprocess.PIPE, text=True)
        self.addCleanup(proc.stderr.close)
        self.addCleanup(proc.wait, 10)
        self.addCleanup(proc.kill)
        first = queue.Queue()
        threading.Thread(target=lambda: first.put(proc.stderr.readline()), daemon=True).start()
        found = re.search(r"ingest 127\.0\.0\.1 port (\d+); dashboard (http://\S+)", first.get(timeout=20))
        self.assertIsNotNone(found)
        return int(found.group(1)), found.group(2)

    def page(self, url):
        with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(url, timeout=10) as r:
            return r.read().decode("utf-8")

    def test_golden_lines_reach_the_dashboard_once(self):
        port, url = self.start_collector()
        args = ("collector.forward", "--to", f"127.0.0.1:{port}", "--keys", str(self.keys))
        for _ in range(2):  # the second run is a replay of the first
            done = self.run_module(*args, text=LINES)
            self.assertEqual(done.returncode, 0, done.stderr)
            self.assertIn("acknowledged 4, unsent 0, bad 0", done.stderr)
        overview = self.page(url)
        self.assertIn("Incident 1", overview)
        self.assertNotIn("Incident 2", overview)
        self.assertIn("999-99", self.page(url + "incident/1"))
        self.assertIn("001-01", self.page(url + "cells"))
        nodes = self.page(url + "nodes")
        self.assertIn("7: window", nodes.replace("Node 7", "7"))
        self.assertIn("0.1.0", nodes)
        self.assertEqual(self.page(url + "timeline").count("<tr><td>"), 1)

    def test_reset_node_and_bad_options(self):
        db = str(self.dir / "c.db")
        done = self.run_module("collector", "--db", db, "--reset-node", "7")
        self.assertEqual((done.returncode, "not in the database" in done.stdout), (1, True), done.stderr)
        store = Store(db)  # a node the collector has heard
        hdr = header(3)
        store.ingest(hdr, heartbeat(), frame(hdr, heartbeat()))
        store.close()
        done = self.run_module("collector", "--db", db, "--reset-node", "7")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn("give the node a new key", done.stdout)
        self.assertEqual(self.run_module("collector", "--db", db).returncode, 2)
        self.assertEqual(self.run_module("collector.forward", "--to", "nowhere").returncode, 2)


if __name__ == "__main__":
    unittest.main()
