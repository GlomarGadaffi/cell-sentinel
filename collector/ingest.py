# SPDX-License-Identifier: AGPL-3.0-or-later
"""TCP ingest: a stream of authenticated frames in, one ACK frame per accepted frame out.

The ACK is sent only after the database commit. A bad magic, length, unknown node or bad tag closes the
connection and is counted. Buffers are one frame at most; connections and their idle time are bounded.
"""
import ipaddress
import socket
import sqlite3
import threading
import time

from .record import cr

_STATUS_COUNTER = {"auth": "bad_tag"}


def on_lan(host):
    """True for a loopback, private or link-local peer address."""
    try:
        ip = ipaddress.ip_address(host.split("%")[0])
    except ValueError:
        return False
    ip = getattr(ip, "ipv4_mapped", None) or ip
    return ip.is_loopback or ip.is_private or ip.is_link_local


class _Closed(Exception):
    pass


def _read(sock, n, deadline):
    buf = bytearray()
    while len(buf) < n:
        left = deadline - time.monotonic()
        if left <= 0:
            raise _Closed(len(buf))
        sock.settimeout(left)
        try:
            part = sock.recv(n - len(buf))
        except socket.timeout:
            raise _Closed(len(buf)) from None
        if not part:
            raise _Closed(0)
        buf += part
    return bytes(buf)


class IngestServer:
    def __init__(self, address, store, keys, counters, idle_timeout=180.0, max_connections=16):
        self._requested = address
        self._store = store
        self._keys = keys
        self._counters = counters
        self._idle = idle_timeout
        self._slots = threading.BoundedSemaphore(max_connections)
        self._lock = threading.Lock()
        self._open = {}
        self._stop = threading.Event()
        self._listener = None
        self._acceptor = None
        self.address = None

    def start(self):
        host = self._requested[0]
        family = socket.AF_INET6 if ":" in host else socket.AF_INET
        self._listener = socket.create_server(self._requested, family=family)
        self._listener.settimeout(0.2)
        self.address = self._listener.getsockname()[:2]
        self._acceptor = threading.Thread(target=self._accept, daemon=True)
        self._acceptor.start()

    def stop(self):
        if self._listener is None or self._stop.is_set():
            return
        self._stop.set()
        self._acceptor.join(5)
        self._listener.close()
        with self._lock:
            workers = list(self._open.items())
        for sock, _ in workers:
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        for _, worker in workers:
            worker.join(5)

    def _accept(self):
        while not self._stop.is_set():
            try:
                sock, peer = self._listener.accept()
            except socket.timeout:
                continue
            except OSError:
                self._stop.wait(0.2)
                continue
            if not on_lan(peer[0]):
                self._counters.add("not_lan")
                sock.close()
                continue
            if not self._slots.acquire(blocking=False):
                self._counters.add("too_many")
                sock.close()
                continue
            worker = threading.Thread(target=self._serve, args=(sock,), daemon=True)
            with self._lock:
                self._open[sock] = worker
            worker.start()

    def _serve(self, sock):
        try:
            while not self._stop.is_set() and self._one_frame(sock):
                pass
        except _Closed as e:
            if e.args[0]:  # part of a frame was waiting
                self._counters.add("timeout")
        except OSError:
            pass
        finally:
            with self._lock:
                self._open.pop(sock, None)
            sock.close()
            self._slots.release()

    def _one_frame(self, sock):
        """Handle one frame. False: close the connection."""
        deadline = time.monotonic() + self._idle
        head = _read(sock, cr.HEADER_LEN, deadline)
        try:
            header, frame_len = cr.peek(head)
        except cr.CellRecordError:
            self._counters.add("bad_frame")
            return False
        if header.type == cr.ACK or not cr.HEADER_LEN + cr.TAG_LEN <= frame_len <= cr.FRAME_MAX:
            self._counters.add("bad_frame")
            return False
        node = self._keys.get(header.node_id)
        if node is None:
            self._counters.add("unknown_node")
            return False
        try:
            frame = head + _read(sock, frame_len - cr.HEADER_LEN, deadline)
        except _Closed:
            raise _Closed(frame_len) from None
        body = None
        try:
            header, body = cr.decode(frame, node.key)
        except cr.CellRecordError as e:
            if e.status != "value":
                self._counters.add(_STATUS_COUNTER.get(e.status, "bad_frame"), node.node_id)
                return False
            # The tag was right, so the node really sent this. Resending cannot fix it: count and pass it.
            self._counters.add("bad_value", node.node_id)
        try:
            result = self._store.skip(header) if body is None else self._store.ingest(header, body, frame)
        except (sqlite3.Error, OverflowError, ValueError):
            self._counters.add("store_error")
            return False
        if result.boot_id < 1:  # nothing committed for this node, so there is nothing to acknowledge
            return False
        if result.replay:
            self._counters.add("replayed", node.node_id)
            if result.boot_went_back:
                self._counters.add("boot_went_back", node.node_id)
        ack = cr.encode(cr.Header(type=cr.ACK, node_id=node.node_id, boot_id=0, seq=0, uptime_ms=0),
                        cr.Ack(boot_id=result.boot_id, seq=result.seq), node.key)
        sock.settimeout(self._idle)
        sock.sendall(ack)
        return True
