"""Minimal test client for the creo-bridge DLL running inside Creo.

Usage:
    python scripts/bridge_client.py ping
    python scripts/bridge_client.py extrude [--name SPIKE_BLOCK] [--w 100 --h 60 --d 40]
    python scripts/bridge_client.py raw '{"cmd":"bridge.ping"}'

Port: --port or env CREO_BRIDGE_PORT (default 47950).
"""
import argparse
import json
import os
import socket
import sys
import time


def call(request: dict, port: int, timeout: float = 120.0) -> dict:
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as s:
        s.sendall((json.dumps(request) + "\n").encode("utf-8"))
        buf = b""
        while not buf.endswith(b"\n"):
            chunk = s.recv(65536)
            if not chunk:
                raise ConnectionError("bridge closed the connection")
            buf += chunk
    return json.loads(buf.decode("utf-8"))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("action", choices=["ping", "extrude", "raw"])
    ap.add_argument("payload", nargs="?")
    ap.add_argument("--port", type=int, default=int(os.environ.get("CREO_BRIDGE_PORT", 47950)))
    ap.add_argument("--name", default="SPIKE_BLOCK")
    ap.add_argument("--w", type=float, default=100.0)
    ap.add_argument("--h", type=float, default=60.0)
    ap.add_argument("--d", type=float, default=40.0)
    a = ap.parse_args()

    if a.action == "ping":
        req = {"cmd": "bridge.ping"}
    elif a.action == "extrude":
        req = {"cmd": "spike.extrude", "name": a.name, "w": a.w, "h": a.h, "d": a.d}
    else:
        if not a.payload:
            ap.error("raw needs a JSON payload")
        req = json.loads(a.payload)

    t0 = time.perf_counter()
    try:
        resp = call(req, a.port)
    except ConnectionRefusedError:
        print(f"No creo-bridge listening on 127.0.0.1:{a.port} - is the DLL started in Creo?")
        return 2
    rt_ms = (time.perf_counter() - t0) * 1000

    print(json.dumps(resp, indent=2))
    print(f"round trip: {rt_ms:.1f} ms")

    if a.action == "extrude" and resp.get("ok"):
        r = resp["result"]
        ok = abs(r["volume"] - r["expected_volume"]) <= 1e-3 * r["expected_volume"]
        print("SPIKE PASSED" if ok else "SPIKE FAILED: unexpected volume")
        return 0 if ok else 3
    return 0 if resp.get("ok") else 1


if __name__ == "__main__":
    sys.exit(main())
