# SPDX-License-Identifier: AGPL-3.0-or-later
"""Counters for things the collector refused. Held in memory: they restart with the process."""
import threading

# node 0 means "no trustworthy node id".
REJECTIONS = ("bad_tag", "bad_value", "unknown_node", "bad_frame")


class Counters:
    def __init__(self):
        self._lock = threading.Lock()
        self._values = {}

    def add(self, name, node_id=0):
        with self._lock:
            self._values[(name, node_id)] = self._values.get((name, node_id), 0) + 1

    def get(self, name, node_id=0):
        with self._lock:
            return self._values.get((name, node_id), 0)

    def snapshot(self):
        with self._lock:
            return dict(self._values)
