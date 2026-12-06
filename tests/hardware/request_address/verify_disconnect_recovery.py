#!/usr/bin/env python3
"""Exercise a client RST during a deliberately slow test route, then verify recovery."""
import argparse
import ipaddress
import json
import socket
import ssl
import struct
import time
from urllib.parse import urlsplit
from urllib.request import urlopen


def canonical_ip(value):
    address = ipaddress.ip_address(value)
    if isinstance(address, ipaddress.IPv6Address) and address.ipv4_mapped:
        return address.ipv4_mapped
    return address


def get_json(url, context):
    with urlopen(url, context=context, timeout=5) as response:
        payload = json.loads(response.read().decode("utf-8"))
        return response.status, payload


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--base-url", required=True, help="for example https://192.168.4.1")
    parser.add_argument("--expected-remote", required=True, help="client IPv4 or IPv6 address")
    parser.add_argument("--expected-local", required=True, help="server IPv4 or IPv6 address")
    args = parser.parse_args()
    context = ssl._create_unverified_context()  # disposable self-signed hardware-test certificate only
    base = args.base_url.rstrip("/")
    normal_url = base + "/address"
    slow_url = base + "/address/slow"
    stats_url = base + "/address/slow/stats"
    parsed = urlsplit(base)
    port = parsed.port or 443

    first_status, first = get_json(normal_url, context)
    expected_remote = canonical_ip(args.expected_remote)
    expected_local = canonical_ip(args.expected_local)
    if first_status != 200 or canonical_ip(first["remote"]) != expected_remote or canonical_ip(first["local"]) != expected_local:
        raise SystemExit("initial address request mismatch: " + repr(first))

    raw = socket.create_connection((parsed.hostname, port), timeout=5)
    tls = context.wrap_socket(raw, server_hostname=parsed.hostname)
    request = (
        "GET /address/slow HTTP/1.1\r\n"
        f"Host: {parsed.hostname}\r\n"
        "Connection: close\r\n\r\n"
    ).encode("ascii")
    tls.sendall(request)
    deadline = time.monotonic() + 3
    active = 0
    started = 0
    while time.monotonic() < deadline:
        _, state = get_json(stats_url, context)
        started = int(state["slowStarted"])
        active = int(state["slowActive"])
        if started > 0 and active > 0:
            break
        time.sleep(0.05)
    if started <= 0 or active <= 0:
        tls.close()
        raise SystemExit(f"slow handler was not observed active before reset: started={started}, active={active}")

    tls.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    tls.close()
    _, after_reset = get_json(stats_url, context)
    if int(after_reset["slowActive"]) <= 0:
        raise SystemExit("slow handler was not observed active after the client reset")
    print("SLOW_HANDLER_ACTIVE_BEFORE_AND_AFTER_CLIENT_RST=PASS")

    deadline = time.monotonic() + 6
    while time.monotonic() < deadline:
        _, state = get_json(stats_url, context)
        if int(state["slowActive"]) == 0:
            break
        time.sleep(0.1)
    else:
        raise SystemExit("slow handler did not leave active state after client reset")

    final_status, final = get_json(normal_url, context)
    if final_status != 200 or canonical_ip(final["remote"]) != expected_remote or canonical_ip(final["local"]) != expected_local:
        raise SystemExit("post-reset recovery request mismatch: " + repr(final))
    print("POST_RESET_RECOVERY=HTTP 200")
    print("ADDRESS_FIELDS_MATCH=PASS")
    print("REMOTE=" + final["remote"])
    print("LOCAL=" + final["local"])


if __name__ == "__main__":
    main()
