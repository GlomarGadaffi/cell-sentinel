# SPDX-License-Identifier: AGPL-3.0-or-later
"""The dashboard. Server-rendered HTML and one stylesheet; no script and nothing from elsewhere.

There is no login. It binds to loopback unless the operator asks otherwise (see __main__). Every value put
into a page goes through esc(). Changes are POSTs carrying a token made for this process, and a request
whose Host header is not the bound address is refused, which stops DNS rebinding.
"""
import datetime
import hmac
import html
import ipaddress
import json
import re
import secrets
import socket
import sqlite3
import threading
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from . import reasons
from .health import REJECTIONS
from .ingest import on_lan
from .store import EVENT_PAGE, QUERY_LIMIT, STATES, UNUSUAL

CSP = "default-src 'none'; style-src 'self'; form-action 'self'"
MAX_BODY = 4096
MAX_DISCARD = 65536
MAX_CONNECTIONS = 16
TABLE_FULL = 0x08            # CS_HB_TABLE_FULL
COV_TABLE_FULL = 0x02        # CS_COV_TABLE_FULL
_INCIDENT_PATH = re.compile(r"/incident/([0-9]{1,12})")
_EVENTS_PATH = re.compile(r"/incident/([0-9]{1,12})/events")
_PAGE_QUERY = re.compile(r"(?:page=([1-9][0-9]{0,8}))?")

CSS = """:root { color-scheme: light dark; --line: #8a8a8a; }
body { font: 1rem/1.5 system-ui, sans-serif; margin: 0 auto; max-width: 80rem; padding: 0 1rem 2rem; }
nav ul { display: flex; flex-wrap: wrap; gap: 1.25rem; list-style: none; padding: 0; }
a:focus-visible, button:focus-visible, select:focus-visible, .scroll:focus-visible { outline: 3px solid;
  outline-offset: 2px; }
.skip { position: absolute; left: -999rem; }
.skip:focus { position: static; }
.scroll { overflow-x: auto; }
table { border-collapse: collapse; margin: 0.5rem 0 1.5rem; }
caption { text-align: left; font-weight: 600; padding: 0.25rem 0; }
th, td { border: 1px solid var(--line); padding: 0.25rem 0.6rem; text-align: left; vertical-align: top; }
th[aria-current], nav a[aria-current] { font-weight: 700; }
form { margin: 0.75rem 0; }
button, select { font: inherit; padding: 0.2rem 0.6rem; }
footer { border-top: 1px solid var(--line); margin-top: 2rem; }
"""


def esc(value):
    text = "".join(c if c.isprintable() else "\ufffd" for c in str(value))
    return html.escape(text, quote=True)


def when(ms):
    if ms is None:
        return "never"
    try:
        t = datetime.datetime.fromtimestamp(ms / 1000, datetime.timezone.utc)
    except (ValueError, OverflowError, OSError):
        return "unknown time"
    return f'<time datetime="{t:%Y-%m-%dT%H:%M:%SZ}">{t:%Y-%m-%d %H:%M:%S} UTC</time>'


def table(caption, columns, rows, empty="Nothing yet."):
    """rows hold ready-made HTML cells; callers escape."""
    if not rows:
        return f"<h3>{esc(caption)}</h3><p>{esc(empty)}</p>"
    head = "".join(f'<th scope="col">{esc(c)}</th>' for c in columns)
    body = "".join("<tr>" + "".join(f"<td>{c}</td>" for c in row) + "</tr>" for row in rows)
    return (f'<div class="scroll" role="region" tabindex="0" aria-label="{esc(caption)}"><table>'
            f"<caption>{esc(caption)}</caption><thead><tr>{head}</tr></thead><tbody>{body}</tbody></table></div>")


def layout(title, body, current=""):
    links = "".join(
        f'<li><a href="{href}"{" aria-current=" + chr(34) + "page" + chr(34) if href == current else ""}>'
        f"{label}</a></li>"
        for href, label in (("/", "Incidents"), ("/timeline", "Timeline"), ("/cells", "Cells"),
                            ("/nodes", "Node health")))
    return ('<!doctype html>\n<html lang="en"><head><meta charset="utf-8">'
            '<meta name="viewport" content="width=device-width, initial-scale=1">'
            f"<title>{esc(title)} - cell-sentinel</title>"
            '<link rel="stylesheet" href="/style.css"></head><body>'
            '<a class="skip" href="#main">Skip to content</a>'
            f'<header><p>cell-sentinel</p><nav aria-label="Pages"><ul>{links}</ul></nav></header>'
            f'<main id="main"><h1>{esc(title)}</h1>{body}</main>'
            "<footer><p>Each node hears only part of the cellular spectrum. A quiet log does not clear an "
            "area. \"Unusual\" means different from what a node learned, not proof of anything.</p></footer>"
            "</body></html>")


def _cell(c):
    return esc(f"{reasons.RAT_NAMES.get(c['rat'], c['rat'])} {reasons.mhz(c['freq_khz'])} PCI {c['pci']}")


def _reason_names(mask):
    return "<br>".join(esc(reasons.name(c)) for c in reasons.mask_codes(mask))


class Pages:
    def __init__(self, store, keys, counters, token):
        self.store = store
        self.keys = keys
        self.counters = counters
        self.token = token

    def node(self, node_id):
        key = self.keys.get(node_id)
        return esc(f"{node_id}: {key.name}" if key and key.name else str(node_id))

    def _nodes(self, ids):
        return "<br>".join(self.node(n) for n in ids)

    def overview(self):
        b = self.store.budget()
        if b["node_weeks"] >= 1:
            rate = (f"{b['incidents']} incidents in {b['node_weeks']:.1f} node-weeks: "
                    f"{b['incidents'] / b['node_weeks']:.2f} per node-week.")
        else:
            rate = (f"{b['incidents']} incidents. Only {b['node_weeks']:.2f} node-weeks of data, "
                    "too little for a rate.")
        rows = []
        for i in self.store.incidents():
            cells = "<br>".join(_cell(c) for c in i["cells"][:8])
            if i["ncells"] > 8:
                cells += f"<br>and {i['ncells'] - 8} more"
            if i["unlisted"]:
                cells += "<br>and further cells that are not listed"
            kind = "Many cells changed" if i["kind"] == "many" else "Unusual cell"
            rows.append((f'<a href="/incident/{i["id"]}">Incident {i["id"]}</a>', esc(i["state"]), kind, cells,
                         self._nodes(i["nodes"]), _reason_names(i["mask"]), when(i["first_ms"]),
                         when(i["last_ms"]), esc(i["nevents"])))
        return layout("Incidents", (
            f"<h2>Alert budget, last 28 days</h2><p>{esc(rate)} The target is at most 1 per node-week when "
            "nothing really changed. Only you know which incidents followed a real change.</p>"
            "<h2>Incident list</h2>" + table(
                "Incidents, open ones first",
                ("Incident", "State", "Kind", "Cells", "Nodes", "Reasons", "First", "Last", "Events"), rows,
                "No incidents. This is not evidence that nothing unusual is on air.")), "/")

    def timeline(self):
        rows = []
        for e in self.store.events():
            link = (f'<a href="/incident/{e["live_incident"]}">Incident {e["live_incident"]}</a>'
                    if e["live_incident"] is not None else "none")
            rows.append((when(e["t_ms"]), self.node(e["node_id"]), _cell(e),
                         "unusual" if e["flags"] & UNUSUAL else "logged only", esc(e["score"]),
                         _reason_names(e["mask"]), link))
        return layout("Timeline", "<p>Events from the nodes, newest first. Times are estimated by the "
                      "collector: the nodes have no clock.</p>" + table(
                          "Latest events", ("Time", "Node", "Cell", "Result", "Score", "Reasons", "Incident"),
                          rows, "No events."), "/timeline")

    def cells(self):
        rows = []
        stored = self.store.cells()
        cut = f"<p>Only the first {QUERY_LIMIT} cells are shown.</p>" if len(stored) == QUERY_LIMIT else ""
        for c in stored:
            identity = c["mnc_digits"] != 0
            listed = json.loads(c["plmns"]) if c["plmns"] else [[c["mcc"], c["mnc"], c["mnc_digits"]]]
            rows.append((self.node(c["node_id"]), _cell(c),
                         esc(", ".join(reasons.plmn_text(*p) for p in listed) if identity else "not read"),
                         esc(c["tac"] if identity else "not read"), esc(c["cell_id"] if identity else "not read"),
                         esc(c["nprb"] or "not read"), esc(c["ports"] or "not read"),
                         esc(reasons.level(c["signal_cdb"])), when(c["first_ms"]), when(c["last_ms"])))
        return layout("Cells", "<p>What each node has reported, with the latest values. Levels are relative to "
                      "that node's receiver and cannot be compared between nodes. A node that is silent says "
                      "nothing about its cells.</p>" + cut + table(
                          "Cells by node", ("Node", "Cell", "PLMN", "TAC", "Cell ID", "PRB", "Ports", "Level",
                                            "First seen", "Last seen"), rows, "No cells."), "/cells")

    def nodes(self):
        state = self.store.nodes()
        counts = self.counters.snapshot()
        body = ["<p>A node is silent after 5 missed heartbeats (5 minutes). Refused-frame counts restart with "
                "the collector.</p>"]
        for node_id in sorted(set(self.keys) | set(state)):
            body.append(self._node_table(node_id, state.get(node_id), counts))
        rows = [(esc(label), esc(counts.get((name, 0), 0))) for name, label in (
            ("unknown_node", "Frames from a node with no key"), ("bad_frame", "Malformed frames"),
            ("timeout", "Connections closed mid-frame"), ("too_many", "Connections over the limit"),
            ("not_lan", "Connections from outside the LAN"), ("store_error", "Database errors"))]
        rows.append(("Raw records dropped early: database size cap", esc(self.store.early_expired)))
        body.append(table("Collector", ("Item", "Count"), rows))
        return layout("Node health", "".join(body), "/nodes")

    def _node_table(self, node_id, state, counts):
        key = self.keys.get(node_id)
        caption = f"Node {node_id}" + (f": {key.name}" if key and key.name else "")
        hb = state and state["heartbeat"]
        if state is None or state["last_recv_ms"] is None:
            status = "never heard"
        else:
            status = "silent" if state["silent"] else "reporting"
        refused = sum(counts.get((name, node_id), 0) for name in REJECTIONS)
        rows = [("Status", f"<strong>{status}</strong>"),
                ("Last record received", when(state["last_recv_ms"] if state else None)),
                ("Last heartbeat received", when(state["hb_recv_ms"] if state else None)),
                ("Frames refused (bad tag or value)", esc(refused)),
                ("Replayed or duplicate frames", esc(counts.get(("replayed", node_id), 0)))]
        if key is None:
            rows.append(("Warning", "No key for this node: its records are refused."))
        if counts.get(("boot_went_back", node_id), 0):
            rows.append(("Warning", "Records with an older boot number were refused. Either old traffic was "
                         "replayed or the node's storage was erased; if erased, run the collector with "
                         f"--reset-node {int(node_id)} and give the node a new key."))
        if hb and hb["flags"] & TABLE_FULL:
            rows.append(("Warning", "The node&#x27;s rule table has been full since it started: a cell was refused "
                         "or a tracked one was removed to make room. Cells can go unreported. Run "
                         "<code>status</code> on its console."))
        if state and state["partial_ms"] is not None:
            why = ("the scanner&#x27;s cell table filled" if state["partial_flags"] & COV_TABLE_FULL
                   else "the scan was stopped early")
            rows.append(("Last scan that did not look everywhere", f"{when(state['partial_ms'])}: {why}. "
                         "Cells above the stop were not searched."))
        if hb:
            rows += [("Mode", "learning" if hb["flags"] & 0x01 else "watching"),
                     ("Records dropped from the node's ring", esc(hb["ring_dropped"])),
                     ("Events dropped", esc(hb["events_dropped"])),
                     ("Capture failures", esc(hb["capture_failures"])),
                     ("Free heap", esc(f"{hb['free_heap']} bytes")),
                     ("Smallest free stack", esc(f"{hb['min_free_stack']} bytes")),
                     ("Cells in the rule table", esc(f"{hb['rules_cells']} of {hb['rules_cells_max']}")),
                     ("Scans", esc(hb["scans"])), ("Reset reason code", esc(hb["reset_reason"])),
                     ("Firmware", esc(hb["fw_build"]))]
        return table(caption, ("Item", "Value"), rows)

    def _event_table(self, caption, events):
        rows = [(when(e["t_ms"]), self.node(e["node_id"]), _cell(e),
                 esc(reasons.plmn_text(e["mcc"], e["mnc"], e["mnc_digits"])),
                 esc(e["tac"] if e["mnc_digits"] else "not read"),
                 esc(e["cell_id"] if e["mnc_digits"] else "not read"), esc(reasons.level(e["signal_cdb"])),
                 esc(e["score"])) for e in events]
        return table(caption, ("Time", "Node", "Cell", "PLMN", "TAC", "Cell ID", "Level", "Score"), rows,
                     "No stored events.")

    def incident_events(self, incident_id, page):
        events, total = self.store.incident_events(incident_id, page)
        pages = max(1, -(-total // EVENT_PAGE))
        if page > pages or self.store.incident(incident_id) is None:
            return None
        base = f"/incident/{int(incident_id)}"
        links = [f'<a href="{base}">Back to the incident</a>']
        if page > 1:
            links.append(f'<a href="{base}/events?page={page - 1}">Earlier events</a>')
        if page < pages:
            links.append(f'<a href="{base}/events?page={page + 1}">Later events</a>')
        body = (f"<p>{esc(total)} stored events, oldest first. Page {page} of {pages}.</p>"
                f"<p>{' '.join(links)}</p>" + self._event_table("Events of this incident", events))
        return layout(f"Incident {int(incident_id)}: all events", body)

    def incident(self, incident_id):
        inc = self.store.incident(incident_id)
        if inc is None:
            return None
        many = inc["kind"] == "many"
        parts = [f"<p>State: <strong>{esc(inc['state'])}</strong>. {esc(inc['nevents'])} events between "
                 f"{when(inc['first_ms'])} and {when(inc['last_ms'])}. Highest score {esc(inc['max_score'])}.</p>"]
        if many:
            parts.append("<p>Five or more different cells from one node within 10 minutes are shown as one "
                         "incident. Ordinary causes: the node or its antenna was moved, something now blocks "
                         "it, weather, or a network change covering several cells.</p>")
        every = f'<a href="/incident/{int(inc["id"])}/events">All events of this incident</a>'
        if inc["unlisted"]:
            parts.append(f"<p><strong>Not everything is shown here.</strong> The cell list holds "
                         f"{esc(inc['ncells'])} cells. {esc(inc['unlisted'])} events came from further cells "
                         f"({esc(inc['unlisted_cells'])} among the events still stored), which are not listed and "
                         f"may be missing from the reasons and the evidence below. {every}, page by page, for as "
                         "long as raw events are kept.</p>")
        else:
            parts.append(f"<p>{every}.</p>")
        parts.append("<h2>Why this is unusual</h2>")
        latest, codes, named = {}, set(), 0
        for e in inc["evidence"]:  # oldest first, so the latest value per (reason, node, cell) stays
            named |= e["mask"]
            for code, points, observed, expected in json.loads(e["reasons"]):
                codes.add(code)
                latest[(code, e["node_id"], e["rat"], e["pci"], e["freq_khz"])] = (e, points, observed, expected)
        rows = [(esc(reasons.name(k[0])), self.node(k[1]), _cell(e), esc(points),
                 esc(reasons.observed_text(k[0], observed)), esc(reasons.expected_text(k[0], expected)),
                 when(e["t_ms"])) for k, (e, points, observed, expected) in sorted(latest.items())]
        parts.append(table("Reasons, latest values per node and cell",
                           ("Reason", "Node", "Cell", "Points", "Observed", "Baseline", "When"), rows))
        unvalued = [c for c in reasons.mask_codes(named) if c not in codes]
        if unvalued:
            parts.append("<p>Also reported, without values: " +
                         esc("; ".join(reasons.name(c) for c in unvalued)) + ".</p>")
        causes = "".join(f"<li><strong>{esc(reasons.name(c))}:</strong> {esc(reasons.REASONS[c][3])}</li>"
                         for c in reasons.mask_codes(inc["mask"]))
        parts.append(f"<h2>Ordinary explanations to rule out first</h2><ul>{causes}</ul>")
        if inc["identity_elsewhere"]:
            rows = [(self.node(c["node_id"]), _cell(c),
                     esc(reasons.plmn_text(c["mcc"], c["mnc"], c["mnc_digits"])), esc(c["cell_id"]),
                     when(c["last_ms"])) for c in inc["identity_elsewhere"]]
            parts.append("<h2>Same identity on another cell</h2><p>Another node reported this PLMN and cell ID "
                         "on a different PCI or frequency.</p>" +
                         table("Same PLMN and cell ID elsewhere",
                               ("Node", "Cell", "PLMN", "Cell ID", "Last seen"), rows))
        parts.append("<h2>Evidence</h2>" + self._event_table("Events kept with this incident", inc["evidence"]))
        options = "".join(f'<option value="{s}"{" selected" if s == inc["state"] else ""}>{s}</option>'
                          for s in STATES)
        action = f"/incident/{int(inc['id'])}"
        token = f'<input type="hidden" name="token" value="{esc(self.token)}">'
        parts.append(f'<h2>Your decision</h2><form method="post" action="{action}">{token}'
                     f'<label for="state">State</label> <select id="state" name="state">{options}</select> '
                     '<button type="submit">Save state</button></form>'
                     f'<form method="post" action="{action}">{token}<input type="hidden" name="delete" '
                     'value="yes"><button type="submit">Delete this incident and its evidence</button></form>'
                     "<p>This changes the collector's list only. To accept a cell into a node's baseline, use "
                     "that node's console.</p>")
        title = f"Incident {inc['id']}: " + ("many cells changed" if many else "unusual cell")
        return layout(title, "".join(parts))


class _Handler(BaseHTTPRequestHandler):
    timeout = 10

    def version_string(self):
        return "cell-sentinel"

    def log_message(self, *_args):
        pass

    def _send(self, status, body, content_type="text/html; charset=utf-8", location=None):
        data = body.encode("utf-8", "replace")
        self.send_response(status)
        for name, value in (("Content-Type", content_type), ("Content-Length", str(len(data))),
                            ("Content-Security-Policy", CSP), ("X-Content-Type-Options", "nosniff"),
                            ("X-Frame-Options", "DENY"), ("Referrer-Policy", "no-referrer"),
                            ("Cache-Control", "no-store"), ("Connection", "close")):
            self.send_header(name, value)
        if location:
            self.send_header("Location", location)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(data)

    def send_error(self, code, message=None, explain=None):
        """Replaces the base page, which would lack the headers and could repeat request text."""
        self.close_connection = True
        phrase = self.responses.get(code, ("Error",))[0]
        self._send(code, layout(f"{int(code)} {phrase}", "<p>The request was not served.</p>"))

    def _host_ok(self):
        return self.headers.get("Host", "").lower() in self.server.hosts

    def do_GET(self):
        if not self._host_ok():
            self.send_error(403)
            return
        path, _, query = self.path.partition("?")
        pages = self.server.pages
        try:
            if path == "/style.css":
                self._send(200, CSS, "text/css; charset=utf-8")
                return
            match = _INCIDENT_PATH.fullmatch(path)
            build = {"/": pages.overview, "/timeline": pages.timeline, "/cells": pages.cells,
                     "/nodes": pages.nodes}.get(path)
            events, number = _EVENTS_PATH.fullmatch(path), _PAGE_QUERY.fullmatch(query)
            body = build() if build else pages.incident(int(match.group(1))) if match else None
            if events and number:
                body = pages.incident_events(int(events.group(1)), int(number.group(1) or 1))
        except sqlite3.Error:
            self.send_error(503)
            return
        if body is None:
            self.send_error(404)
        else:
            self._send(200, body)

    do_HEAD = do_GET

    def do_POST(self):
        length = self.headers.get("Content-Length", "")
        if not (length.isascii() and length.isdigit() and len(length) <= 9):
            self.send_error(411)
            return
        size = int(length)
        if size > MAX_BODY:
            self.rfile.read(min(size, MAX_DISCARD))  # read it so the reply is not lost to a reset
            self.send_error(413)
            return
        data = self.rfile.read(size)
        match = _INCIDENT_PATH.fullmatch(self.path)
        if not self._host_ok():
            self.send_error(403)
            return
        if not match:
            self.send_error(404)
            return
        try:
            form = dict(urllib.parse.parse_qsl(data.decode("ascii"), max_num_fields=8))
        except (UnicodeDecodeError, ValueError):
            self.send_error(400)
            return
        if not hmac.compare_digest(form.get("token", "").encode(), self.server.pages.token.encode()):
            self.send_error(403)
            return
        incident = int(match.group(1))
        store = self.server.pages.store
        try:
            if form.get("delete") == "yes":
                done, location = store.delete_incident(incident), "/"
            elif form.get("state") in STATES:
                done, location = store.set_state(incident, form["state"]), self.path
            else:
                self.send_error(400)
                return
        except sqlite3.Error:
            self.send_error(503)
            return
        if done:
            self._send(303, "", location=location)
        else:
            self.send_error(404)


class _Server(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, address, max_connections):
        self.address_family = socket.AF_INET6 if ":" in address[0] else socket.AF_INET
        self._slots = threading.BoundedSemaphore(max_connections)
        super().__init__(address, _Handler)

    def server_bind(self):
        # HTTPServer.server_bind does a reverse name lookup; this process makes no lookups.
        self.socket.bind(self.server_address)
        self.server_address = self.socket.getsockname()

    def verify_request(self, request, client_address):
        return on_lan(client_address[0])

    def process_request(self, request, client_address):
        if not self._slots.acquire(blocking=False):
            self.shutdown_request(request)
            return
        super().process_request(request, client_address)

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self._slots.release()

    def handle_error(self, request, client_address):
        pass  # a client that went away


class WebServer:
    def __init__(self, address, store, keys, counters):
        self.token = secrets.token_urlsafe(32)
        self._requested = address
        self._pages = Pages(store, keys, counters, self.token)
        self._server = None
        self._thread = None
        self.address = None
        self.authority = None

    def start(self):
        self._server = _Server(self._requested, MAX_CONNECTIONS)
        host, port = self._server.server_address[:2]
        self.address = (host, port)
        names = [f"[{host}]" if ":" in host else host]
        if ipaddress.ip_address(host).is_loopback:
            names.append("localhost")
        self.authority = f"{names[0]}:{port}"
        self._server.hosts = {f"{n}:{port}" for n in names} | (set(names) if port == 80 else set())
        self._server.pages = self._pages
        self._thread = threading.Thread(target=self._server.serve_forever, args=(0.1,), daemon=True)
        self._thread.start()

    def stop(self):
        if self._server is None:
            return
        self._server.shutdown()
        self._server.server_close()
        self._thread.join(5)
        self._server = None
