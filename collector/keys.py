# SPDX-License-Identifier: AGPL-3.0-or-later
"""Per-node keys file. Error messages never contain key material."""
import json
import re
from dataclasses import dataclass, field

MAX_FILE_BYTES = 64 * 1024
MAX_NAME_CHARS = 64
_HEX_KEY = re.compile(r"[0-9a-fA-F]{64}")


class KeysError(ValueError):
    pass


@dataclass(frozen=True)
class NodeKey:
    node_id: int
    name: str
    key: bytes = field(repr=False)


def load_keys(path):
    """Read {"nodes":[{"node_id":7,"name":"window","key_hex":"<64 hex>"}]} into {node_id: NodeKey}."""
    try:
        with open(path, "rb") as f:
            data = f.read(MAX_FILE_BYTES + 1)
        if len(data) > MAX_FILE_BYTES:
            raise KeysError("keys file is too large")
        doc = json.loads(data.decode("utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as e:
        raise KeysError(f"cannot read keys file ({type(e).__name__})") from None
    nodes = doc.get("nodes") if isinstance(doc, dict) else None
    if not isinstance(nodes, list) or not nodes:
        raise KeysError("keys file needs a non-empty \"nodes\" list")
    keys = {}
    for i, entry in enumerate(nodes):
        if not isinstance(entry, dict):
            raise KeysError(f"nodes[{i}] is not an object")
        node_id, name, key_hex = entry.get("node_id"), entry.get("name", ""), entry.get("key_hex")
        if type(node_id) is not int or not 1 <= node_id <= 0xFFFFFFFF:
            raise KeysError(f"nodes[{i}]: node_id must be an integer from 1 to 4294967295")
        if node_id in keys:
            raise KeysError(f"nodes[{i}]: node_id {node_id} is listed twice")
        if not isinstance(name, str) or len(name) > MAX_NAME_CHARS:
            raise KeysError(f"nodes[{i}]: name must be a string of at most {MAX_NAME_CHARS} characters")
        if not isinstance(key_hex, str) or not _HEX_KEY.fullmatch(key_hex):
            raise KeysError(f"nodes[{i}]: key_hex must be 64 hex digits")
        keys[node_id] = NodeKey(node_id, name, bytes.fromhex(key_hex))
    return keys
