# SPDX-License-Identifier: AGPL-3.0-or-later
import contextlib
import dataclasses
import http.client
import io
import re
import unittest
import urllib.parse

from collector import __main__ as cli
from collector.health import Counters
from collector.keys import NodeKey
from collector.record import cr
from collector.store import Limits, Store
from collector.web import WebServer

from .support import (GOLDEN_COVERAGE, KEY, Clock, event, frame, header, heartbeat, observation, plmn,
                      temp_dir)

EVIL = '<script>alert("x")</script>\'&'
BUILD = "<img src=x>"
CSP = "default-src 'none'; style-src 'self'; form-action 'self'"


class Base(unittest.TestCase):
    def setUp(self):
        self.clock = Clock()
        self.start = self.clock.ms
        self.store = Store(temp_dir(self) / "c.db", clock=self.clock)
        self.addCleanup(self.store.close)
        keys = {7: NodeKey(7, EVIL, KEY), 8: NodeKey(8, "spare", KEY)}
        for seq, (rtype, body) in enumerate(((3, heartbeat(build=BUILD)), (1, observation()),
                                             (4, event()))):
            hdr = header(rtype, seq=seq, uptime=1000 + seq)
            self.store.ingest(hdr, body, frame(hdr, body))
        self.server = WebServer(("127.0.0.1", 0), self.store, keys, Counters())
        self.server.start()
        self.addCleanup(self.server.stop)
        self.port = self.server.address[1]
        self.incident = self.store.incidents()[0]["id"]

    def request(self, method, path, body=None, headers=None, host=None):
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
        try:
            conn.putrequest(method, path, skip_host=True)
            conn.putheader("Host", host if host is not None else f"127.0.0.1:{self.port}")
            for k, v in (headers or {}).items():
                conn.putheader(k, v)
            if body is not None:
                conn.putheader("Content-Type", "application/x-www-form-urlencoded")
                conn.putheader("Content-Length", str(len(body)))
            conn.endheaders(body)
            r = conn.getresponse()
            return r.status, dict(r.getheaders()), r.read().decode("utf-8")
        finally:
            conn.close()

    def pages(self):
        return ["/", "/timeline", "/cells", "/nodes", f"/incident/{self.incident}"]


class Pages(Base):
    def test_pages_are_served_with_policy_and_escaped(self):
        for path in self.pages():
            status, headers, text = self.request("GET", path)
            self.assertEqual(status, 200, path)
            self.assertEqual(headers["Content-Security-Policy"], CSP)
            self.assertEqual(headers["X-Content-Type-Options"], "nosniff")
            self.assertNotIn("<script", text.lower(), path)
            self.assertNotIn("<img", text.lower(), path)
            self.assertNotRegex(text, r"(?i)\s(on\w+|style)\s*=")
            self.assertNotRegex(text, r"(?i)(href|src|action)\s*=\s*\"(https?:)?//")
            self.assertNotIn("imsi", text.lower())
            self.assertIn('<html lang="en">', text)
            self.assertIn("<h1", text)
            for table in re.findall(r"<table.*?</table>", text, re.S):
                self.assertIn("<caption>", table)
                self.assertIn('scope="col"', table)

    def test_injection_strings_appear_escaped(self):
        _, _, nodes = self.request("GET", "/nodes")
        self.assertIn("&lt;script&gt;alert(&quot;x&quot;)&lt;/script&gt;&#x27;&amp;", nodes)
        self.assertIn("&lt;img src=x&gt;", nodes)

    def test_explanation_has_reasons_values_and_ordinary_causes(self):
        _, _, text = self.request("GET", f"/incident/{self.incident}")
        self.assertIn("unusual", text.lower())
        self.assertIn("New cell", text)
        self.assertIn("-40.00 dB", text)
        self.assertIn("TAC not seen before", text)
        self.assertIn("7777", text)
        self.assertIn("999-99", text)
        self.assertIn("tracking area replanning", text)
        self.assertIn("distant cell in unusual propagation", text)

    def test_health(self):
        _, _, text = self.request("GET", "/nodes")
        self.assertIn("reporting", text)
        self.assertIn("never heard", text)
        self.clock.ms = self.start + 299_000
        self.assertNotIn(">silent", self.request("GET", "/nodes")[2])
        self.clock.ms = self.start + 301_000
        self.assertIn(">silent", self.request("GET", "/nodes")[2])
        self.assertEqual(self.store.count("cells"), 1)

    def test_stylesheet_and_unknown_paths(self):
        status, headers, _ = self.request("GET", "/style.css")
        self.assertEqual((status, headers["Content-Type"]), (200, "text/css; charset=utf-8"))
        for path in ("/incident/999", "/incident/x", "/incident/" + "9" * 40, "/../c.db", "/nope"):
            self.assertEqual(self.request("GET", path)[0], 404, path)

    def test_host_header_must_match(self):
        for host in ("evil.example", "127.0.0.1:1", ""):
            self.assertEqual(self.request("GET", "/", host=host)[0], 403, host)
        self.assertEqual(self.request("GET", "/", host=f"localhost:{self.port}")[0], 200)


class WhatTheNodeCouldNotDo(Base):
    def put(self, seq, rtype, body):
        hdr = header(rtype, seq=seq, uptime=2000 + seq)
        self.assertTrue(self.store.ingest(hdr, body, frame(hdr, body)).stored)

    def test_every_listed_network_is_shown(self):
        body = dataclasses.replace(observation(), plmn=[plmn(), plmn(999, 99)])
        self.put(3, 1, body)
        _, _, text = self.request("GET", "/cells")
        self.assertIn("001-01, 999-99", text)

    def test_a_full_rule_table_is_a_warning(self):
        _, _, text = self.request("GET", "/nodes")
        self.assertNotIn("rule table has been full", text)
        self.put(3, 3, heartbeat(flags=0x0E))
        _, _, text = self.request("GET", "/nodes")
        self.assertIn("rule table has been full", text)

    def test_a_scan_that_stopped_early_is_shown(self):
        _, _, text = self.request("GET", "/nodes")
        self.assertNotIn("did not look everywhere", text)
        golden = cr.decode(GOLDEN_COVERAGE, KEY)[1]
        self.put(3, 2, golden)
        _, _, text = self.request("GET", "/nodes")
        self.assertNotIn("did not look everywhere", text)
        self.put(4, 2, dataclasses.replace(golden, flags=0x06))
        _, _, text = self.request("GET", "/nodes")
        self.assertIn("did not look everywhere", text)
        self.assertIn("scanner&#x27;s cell table filled", text)


class CellsLeftOut(Base):
    def flood(self):
        self.store.limits = Limits(max_evidence=6)
        for i in range(250):
            hdr = header(4, seq=10 + i, uptime=2000 + i)
            body = event(pci=i, cell_id=424242 if i == 220 else 1000 + i, net=plmn(999, 99))
            self.store.ingest(hdr, body, frame(hdr, body))
        return max(i["id"] for i in self.store.incidents() if i["kind"] == "many")

    def test_the_incident_says_what_it_does_not_list_and_links_to_all_events(self):
        incident = self.flood()
        _, _, text = self.request("GET", f"/incident/{incident}")
        self.assertIn(f'href="/incident/{incident}/events"', text)
        self.assertIn("further cells", text)
        self.assertNotIn("424242", text)
        status, headers, first = self.request("GET", f"/incident/{incident}/events")
        self.assertEqual(status, 200)
        self.assertEqual(headers["Content-Security-Policy"], CSP)
        self.assertNotIn("424242", first)
        self.assertIn(f'href="/incident/{incident}/events?page=2"', first)
        status, _, second = self.request("GET", f"/incident/{incident}/events?page=2")
        self.assertEqual(status, 200)
        self.assertIn("424242", second)

    def test_a_page_that_does_not_exist(self):
        for path in (f"/incident/{self.incident}/events?page=2", f"/incident/{self.incident}/events?page=x",
                     f"/incident/{self.incident}/events?page=0", "/incident/999/events"):
            self.assertEqual(self.request("GET", path)[0], 404, path)
        self.assertEqual(self.request("GET", f"/incident/{self.incident}/events")[0], 200)


class Changes(Base):
    def post(self, **fields):
        return self.request("POST", f"/incident/{self.incident}",
                            body=urllib.parse.urlencode(fields).encode())

    def test_token_required(self):
        self.assertEqual(self.post(state="dismissed")[0], 403)
        self.assertEqual(self.post(state="dismissed", token="wrong")[0], 403)
        self.assertEqual(self.store.incidents()[0]["state"], "open")

    def test_change_and_delete(self):
        _, _, text = self.request("GET", f"/incident/{self.incident}")
        token = re.search(r'name="token" value="([^"]+)"', text).group(1)
        status, headers, _ = self.post(state="explained", token=token)
        self.assertEqual((status, headers["Location"]), (303, f"/incident/{self.incident}"))
        self.assertEqual(self.store.incidents()[0]["state"], "explained")
        self.assertEqual(self.post(state="bogus", token=token)[0], 400)
        self.assertEqual(self.post(delete="yes", token=token)[0], 303)
        self.assertEqual(self.store.incidents(), [])

    def test_oversized_body(self):
        self.assertEqual(self.request("POST", f"/incident/{self.incident}", body=b"a" * 5000)[0], 413)


class Binding(unittest.TestCase):
    def test_defaults_are_loopback(self):
        args = cli.parse_args(["--keys", "k", "--db", "d"])
        self.assertEqual((args.ingest, args.web), (("127.0.0.1", 7441), ("127.0.0.1", 8441)))

    def refused(self, *extra):
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            cli.parse_args(["--keys", "k", "--db", "d", *extra])

    def test_non_loopback_needs_the_option(self):
        self.refused("--web", "192.168.1.5:8441")
        self.refused("--ingest", "192.168.1.5:7441")
        self.refused("--ingest", "0.0.0.0:7441")
        self.refused("--web", "0.0.0.0:8441", "--allow-lan-web")
        self.refused("--ingest", "8.8.8.8:7441", "--allow-lan-ingest")
        self.refused("--ingest", "example.com:7441", "--allow-lan-ingest")
        self.refused("--web", "192.168.1.5:8441", "--allow-lan-ingest")

    def test_allowed_with_the_option_and_warns(self):
        args = cli.parse_args(["--keys", "k", "--db", "d", "--web", "192.168.1.5:8441",
                               "--allow-lan-web"])
        self.assertTrue(any("no login" in w for w in cli.warnings_for(args)))
        self.assertEqual(cli.warnings_for(cli.parse_args(["--keys", "k", "--db", "d"])), [])


if __name__ == "__main__":
    unittest.main()
