#!/usr/bin/env python3
"""Bounded HTTPS/JSON/static/SSE integration probe for the Diagnostics example."""
from __future__ import annotations
import argparse
import concurrent.futures
import json
import ssl
import sys
import time
import urllib.error
import urllib.request
from dataclasses import dataclass

@dataclass
class Result:
    name: str
    status: int
    elapsed_ms: float
    body_bytes: int

def request_response(context: ssl.SSLContext, base: str, path: str, timeout: float,
                     method: str = "GET", body: bytes | None = None,
                     content_type: str | None = None) -> tuple[Result, bytes, str]:
    headers = {"Accept": "*/*", "Cache-Control": "no-store"}
    if content_type:
        headers["Content-Type"] = content_type
    req = urllib.request.Request(base.rstrip("/") + path, data=body, headers=headers, method=method)
    start = time.perf_counter()
    try:
        with urllib.request.urlopen(req, context=context, timeout=timeout) as response:
            data = response.read()
            result = Result(path, response.status, (time.perf_counter() - start) * 1000, len(data))
            return result, data, response.headers.get("Content-Type", "")
    except urllib.error.HTTPError as error:
        data = error.read()
        result = Result(path, error.code, (time.perf_counter() - start) * 1000, len(data))
        return result, data, error.headers.get("Content-Type", "")

def request(context: ssl.SSLContext, base: str, path: str, timeout: float,
            method: str = "GET", body: bytes | None = None,
            content_type: str | None = None) -> Result:
    return request_response(context, base, path, timeout, method, body, content_type)[0]

def sse_once(context: ssl.SSLContext, base: str, event_path: str, ack_path: str,
             timeout: float) -> tuple[Result, Result, str, str]:
    req = urllib.request.Request(base.rstrip("/") + event_path,
                                 headers={"Accept": "text/event-stream", "Cache-Control": "no-cache"})
    started = time.perf_counter()
    event_id = ""
    event_name = "message"
    data_lines: list[str] = []
    with urllib.request.urlopen(req, context=context, timeout=timeout) as response:
        status = response.status
        if status != 200:
            raise RuntimeError(f"SSE endpoint returned HTTP {status}")
        if not response.headers.get("Content-Type", "").lower().startswith("text/event-stream"):
            raise RuntimeError("SSE endpoint did not return text/event-stream")
        response.fp.raw._sock.settimeout(timeout)
        while time.perf_counter() - started < timeout:
            line = response.readline().decode("utf-8", errors="strict").rstrip("\r\n")
            if not line:
                if data_lines:
                    break
                continue
            if line.startswith(":"):
                continue
            field, sep, value = line.partition(":")
            if sep and value.startswith(" "):
                value = value[1:]
            if field == "id":
                event_id = value
            elif field == "event":
                event_name = value
            elif field == "data":
                data_lines.append(value)
        else:
            raise TimeoutError("Timed out waiting for one SSE event")

        fields = event_id.split("-")
        if len(fields) != 3 or not all(field.isdigit() for field in fields):
            raise RuntimeError(f"Unexpected SSE event ID shape: {event_id!r}")
        payload_text = "\n".join(data_lines)
        if not isinstance(json.loads(payload_text), dict):
            raise RuntimeError("SSE data was not a JSON object")

        # ACK is sent while the stream remains open. The Diagnostics example then
        # revokes the stream from the server side; the next cycle verifies that a
        # fresh connection can be admitted after that closure.
        payload = ",".join(fields).encode("ascii")
        ack_result = request(context, base, ack_path, timeout, "POST", payload, "text/plain")

    receive_result = Result(event_path, status, (time.perf_counter() - started) * 1000,
                            sum(map(len, data_lines)))
    return receive_result, ack_result, event_name, payload_text

def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base-url", required=True, help="HTTPS origin, e.g. https://192.168.4.1")
    parser.add_argument("--ca-bundle", help="CA/certificate PEM used to verify the server; verification is never disabled")
    parser.add_argument("--timeout", type=float, default=8.0)
    parser.add_argument("--concurrent-requests", type=int, default=2)
    parser.add_argument("--sse-cycles", type=int, default=2,
                        help="bounded number of sequential SSE connect/receive/close/ACK cycles (1..4)")
    parser.add_argument("--root-path", default="/")
    parser.add_argument("--health-path", default="/health")
    parser.add_argument("--static-path", default="/assets/example.txt")
    parser.add_argument("--static-expected", default="AsyncHttpsServer static asset fixture.")
    parser.add_argument("--json-path", default="/json/stream")
    parser.add_argument("--error-path", default="/api/not-found")
    parser.add_argument("--invalid-ack-path", default="/sse/ack")
    parser.add_argument("--quick-path", default="/quick")
    parser.add_argument("--sse-path", default="/sse/stream")
    parser.add_argument("--ack-path", default="/sse/ack")
    args = parser.parse_args()
    if args.timeout <= 0 or not 1 <= args.concurrent_requests <= 8 or not 1 <= args.sse_cycles <= 4:
        parser.error("timeout must be positive; concurrency must be 1..8; SSE cycles must be 1..4")
    context = ssl.create_default_context(cafile=args.ca_bundle)
    base = args.base_url.rstrip("/")
    results: list[Result] = []

    root = request(context, base, args.root_path, args.timeout)
    results.append(Result("root", root.status, root.elapsed_ms, root.body_bytes))
    if root.status != 200:
        raise RuntimeError(f"root expected HTTP 200, got {root.status}")

    health, health_body, health_type = request_response(context, base, args.health_path, args.timeout)
    results.append(Result("health", health.status, health.elapsed_ms, health.body_bytes))
    if health.status != 200 or not health_type.lower().startswith("application/json"):
        raise RuntimeError(f"health expected JSON HTTP 200, got {health.status} {health_type}")
    if not isinstance(json.loads(health_body), dict):
        raise RuntimeError("health response was not a JSON object")

    static, static_body, _ = request_response(context, base, args.static_path, args.timeout)
    results.append(Result("static", static.status, static.elapsed_ms, static.body_bytes))
    if static.status != 200 or args.static_expected.encode("utf-8") not in static_body:
        raise RuntimeError(f"static asset content check failed: HTTP {static.status}")

    json_result, json_body, json_type = request_response(context, base, args.json_path, args.timeout)
    results.append(Result("json", json_result.status, json_result.elapsed_ms, json_result.body_bytes))
    if json_result.status != 200 or not json_type.lower().startswith("application/json"):
        raise RuntimeError(f"JSON route expected JSON HTTP 200, got {json_result.status} {json_type}")
    if not isinstance(json.loads(json_body), dict):
        raise RuntimeError("JSON route response was not a JSON object")

    error_result, error_body, error_type = request_response(context, base, args.error_path, args.timeout)
    results.append(Result("not-found", error_result.status, error_result.elapsed_ms, error_result.body_bytes))
    if error_result.status != 404 or not error_type.lower().startswith("application/json"):
        raise RuntimeError(f"unknown API path expected JSON HTTP 404, got {error_result.status} {error_type}")
    if not isinstance(json.loads(error_body), dict):
        raise RuntimeError("404 response was not a JSON object")

    invalid_ack = request(context, base, args.invalid_ack_path, args.timeout,
                          "POST", b"invalid", "text/plain")
    results.append(Result("invalid-ack", invalid_ack.status, invalid_ack.elapsed_ms, invalid_ack.body_bytes))
    if invalid_ack.status != 400:
        raise RuntimeError(f"malformed ACK expected HTTP 400, got {invalid_ack.status}")

    with concurrent.futures.ThreadPoolExecutor(max_workers=args.concurrent_requests) as pool:
        concurrent_results = list(pool.map(lambda _: request(context, base, args.quick_path, args.timeout),
                                           range(args.concurrent_requests)))
    for item in concurrent_results:
        results.append(Result("concurrent-quick", item.status, item.elapsed_ms, item.body_bytes))
        if item.status != 200:
            raise RuntimeError(f"quick route expected HTTP 200, got {item.status}")

    events = []
    for cycle in range(1, args.sse_cycles + 1):
        receive, ack, event_name, data = sse_once(context, base, args.sse_path, args.ack_path, args.timeout)
        results.extend((Result(f"sse-event-{cycle}", receive.status, receive.elapsed_ms, receive.body_bytes),
                        Result(f"sse-ack-{cycle}", ack.status, ack.elapsed_ms, ack.body_bytes)))
        if event_name not in ("state-update", "snapshot-required") or ack.status != 200:
            raise RuntimeError(f"SSE lifecycle cycle {cycle} failed: event={event_name}, ACK HTTP={ack.status}")
        events.append({"event": event_name, "payload_bytes": len(data.encode("utf-8"))})

    print(json.dumps({"results": [r.__dict__ for r in results], "sse_cycles": events,
                      "tls_verification": "enabled"}, indent=2))
    return 0

if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"integration probe failed: {exc}", file=sys.stderr)
        raise SystemExit(1)
