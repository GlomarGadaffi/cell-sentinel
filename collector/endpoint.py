# SPDX-License-Identifier: AGPL-3.0-or-later
"""HOST:PORT parsing shared by the collector and the forwarder."""
import ipaddress


def parse_endpoint(text, names=False):
    """"127.0.0.1:7441" or "[::1]:7441" to (host, port). A host name other than "localhost" is accepted
    only with names=True."""
    host, sep, port = text.rpartition(":")
    if host.startswith("[") and host.endswith("]"):
        host = host[1:-1]
    elif ":" in host:
        raise ValueError(f"write an IPv6 address in brackets: {text!r}")
    if not sep or not host or not (port.isascii() and port.isdigit()) or int(port) > 65535:
        raise ValueError(f"expected HOST:PORT, got {text!r}")
    if host == "localhost":
        host = "127.0.0.1"
    elif not names:
        ipaddress.ip_address(host)
    return host, int(port)
