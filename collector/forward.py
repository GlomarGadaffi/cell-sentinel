# SPDX-License-Identifier: AGPL-3.0-or-later
"""Runs beside a node: reads "CSF <hex>" lines and forwards the frames to the collector.

    py -3 -m collector.forward --to HOST:PORT [--input PATH] [--keys FILE]

Frames stay in a bounded queue until the collector acknowledges them; when it is full the oldest is dropped
and counted. The queue is in memory only. Lines that are not CSF lines are ignored. With --keys, frames with
a bad tag are dropped here and ACKs are authenticated. Without it, a line damaged on the way from the node
in a way that keeps its length is refused by the collector every time and holds up the queue until the
queue overflows, so give --keys where lines can be damaged.
"""
import argparse
import collections
import itertools
import socket
import struct
import sys
import threading
import time

from .endpoint import parse_endpoint
from .ingest import on_lan
from .keys import KeysError, load_keys
from .record import cr

MAX_LINE = 1024
WINDOW = 64          # frames sent before waiting for their ACKs
ACK_FRAME_LEN = 52


class Forwarder:
    def __init__(self, address, keys=None, capacity=4096, ack_timeout=10.0, retry_min=1.0, retry_max=30.0):
        if capacity < 1:
            raise ValueError("capacity must be at least 1")
        self.address = address
        self._keys = keys
        self._capacity = capacity
        self._ack_timeout = ack_timeout
        self._retry = (retry_min, retry_max)
        self._queue = collections.deque()  # (node_id, boot_id, seq, frame)
        self._changed = threading.Condition()
        self._stop = threading.Event()
        self.sent = self.bad = self.dropped = self.ignored = 0
        self.refused_address = False
        self._sender = threading.Thread(target=self._run, daemon=True)
        self._sender.start()

    @property
    def queued(self):
        with self._changed:
            return len(self._queue)

    def feed_line(self, line):
        """Queue the frame on one input line. False: the line was ignored or refused."""
        if len(line) > MAX_LINE:
            self.ignored += 1
            return False
        try:
            frame = cr.from_line(line.decode("ascii").rstrip("\r\n") + "\n")
            if frame is None:
                self.ignored += 1
                return False
            header, frame_len = cr.peek(frame)
            if frame_len != len(frame) or header.type == cr.ACK or header.boot_id < 1:
                raise ValueError("not a data frame")
            if self._keys is not None:
                self._check(frame, self._keys[header.node_id].key)
        except UnicodeDecodeError:
            self.ignored += 1
            return False
        except (ValueError, KeyError):  # CellRecordError is a ValueError
            self.bad += 1
            return False
        with self._changed:
            if len(self._queue) >= self._capacity:
                self._queue.popleft()
                self.dropped += 1
            self._queue.append((header.node_id, header.boot_id, header.seq, bytes(frame)))
            self._changed.notify_all()
        return True

    @staticmethod
    def _check(frame, key):
        try:
            cr.decode(frame, key)
        except cr.CellRecordError as e:
            if e.status != "value":  # an authentic frame with a bad value is the collector's to count
                raise

    def drain(self, timeout):
        """Wait until every queued frame is acknowledged. False on timeout."""
        with self._changed:
            return self._changed.wait_for(lambda: not self._queue, timeout)

    def close(self):
        self._stop.set()
        with self._changed:
            self._changed.notify_all()
        self._sender.join(self._ack_timeout + 5)

    def _run(self):
        sock = None
        delay = self._retry[0]
        while not self._stop.is_set():
            with self._changed:
                if not self._queue:
                    self._changed.wait(0.2)
                batch = list(itertools.islice(self._queue, WINDOW))
            if not batch:
                continue
            try:
                if sock is None:
                    sock = socket.create_connection(self.address, timeout=self._ack_timeout)
                    sock.settimeout(self._ack_timeout)
                    if not on_lan(sock.getpeername()[0]):  # node records stay on the LAN
                        self.refused_address = True
                        raise OSError("the collector address is not on the LAN")
                self._exchange(sock, batch)
                delay = self._retry[0]
            except (OSError, ValueError, KeyError):  # CellRecordError is a ValueError
                if sock is not None:
                    sock.close()
                    sock = None
                self._stop.wait(delay)
                delay = min(delay * 2, self._retry[1])
        if sock is not None:
            sock.close()

    def _exchange(self, sock, batch):
        sock.sendall(b"".join(item[3] for item in batch))
        deadline = time.monotonic() + self._ack_timeout
        waiting = batch
        while waiting and not self._stop.is_set():
            if time.monotonic() > deadline:
                raise OSError("no ACK in time")
            node_id, ack = self._read_ack(sock)

            def covered(item):
                return item[0] == node_id and (item[1], item[2]) <= ack

            left = [item for item in waiting if not covered(item)]
            if len(left) < len(waiting):
                deadline = time.monotonic() + self._ack_timeout
            waiting = left
            with self._changed:
                kept = [item for item in self._queue if not covered(item)]
                self.sent += len(self._queue) - len(kept)
                self._queue.clear()
                self._queue.extend(kept)
                self._changed.notify_all()

    def _read_ack(self, sock):
        buf = bytearray()
        while len(buf) < ACK_FRAME_LEN:
            part = sock.recv(ACK_FRAME_LEN - len(buf))
            if not part:
                raise OSError("connection closed")
            buf += part
        data = bytes(buf)
        header, frame_len = cr.peek(data)
        if header.type != cr.ACK or frame_len != ACK_FRAME_LEN:
            raise ValueError("not an ACK frame")
        if self._keys is None:
            return header.node_id, struct.unpack_from("<II", data, cr.HEADER_LEN)
        _, ack = cr.decode(data, self._keys[header.node_id].key)
        return header.node_id, (ack.boot_id, ack.seq)


def pump(stream, forwarder):
    """Feed every line of a binary stream, discarding the whole of an over-long one."""
    skipping = False
    while True:  # ends at end of input
        chunk = stream.readline(MAX_LINE)
        if not chunk:
            return
        complete = chunk.endswith(b"\n")
        if not skipping and (complete or len(chunk) < MAX_LINE):
            forwarder.feed_line(chunk)
        elif not skipping:
            forwarder.ignored += 1
        skipping = not complete


def main(argv=None):
    ap = argparse.ArgumentParser(prog="collector.forward", description="Forward node records to the collector.")
    ap.add_argument("--to", required=True, metavar="HOST:PORT")
    ap.add_argument("--input", metavar="PATH", help="file or serial device to read (default: standard input)")
    ap.add_argument("--keys", metavar="FILE", help="keys file, to check frames and ACKs")
    ap.add_argument("--queue", type=int, default=4096, help="frames held while unacknowledged (default 4096)")
    ap.add_argument("--drain-timeout", type=float, default=30.0,
                    help="seconds to wait for ACKs after the input ends (default 30)")
    args = ap.parse_args(argv)
    try:
        address = parse_endpoint(args.to, names=True)
        keys = load_keys(args.keys) if args.keys else None
        if args.queue < 1:
            raise ValueError("--queue must be at least 1")
        stream = open(args.input, "rb", buffering=0) if args.input else sys.stdin.buffer
    except (ValueError, KeysError, OSError) as e:
        ap.error(str(e))
    forwarder = Forwarder(address, keys=keys, capacity=args.queue)
    try:
        pump(stream, forwarder)
    except KeyboardInterrupt:
        pass
    except OSError as e:  # the input went away
        print(f"collector.forward: {e}", file=sys.stderr)
    finally:
        done = forwarder.drain(args.drain_timeout)
        forwarder.close()
        if args.input:
            stream.close()
    if forwarder.refused_address:
        print("collector.forward: nothing sent: --to is not a loopback or private address", file=sys.stderr)
    print(f"acknowledged {forwarder.sent}, unsent {forwarder.queued}, bad {forwarder.bad}, "
          f"dropped {forwarder.dropped}, ignored lines {forwarder.ignored}", file=sys.stderr)
    return 0 if done else 1


if __name__ == "__main__":
    sys.exit(main())
