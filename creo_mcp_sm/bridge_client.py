"""Client for the creo-bridge DLL running inside Creo (JSON lines over localhost TCP)."""
from __future__ import annotations

import itertools
import json
import os
import socket
from typing import Any

DEFAULT_PORT = 47950


class BridgeError(RuntimeError):
    """A bridge command failed (ok=false) or the connection broke."""

    def __init__(self, cmd: str, message: str, code: str | None = None, reply: dict | None = None):
        super().__init__(f"{cmd}: {message}" + (f" [{code}]" if code else ""))
        self.cmd = cmd
        self.code = code
        self.reply = reply or {}


class BridgeClient:
    """Persistent connection; one request in flight at a time.

    >>> with BridgeClient() as b:
    ...     b.call("bridge.ping")
    """

    def __init__(self, host: str = "127.0.0.1", port: int | None = None, timeout: float = 120.0):
        self.host = host
        self.port = port or int(os.environ.get("CREO_BRIDGE_PORT", DEFAULT_PORT))
        self.timeout = timeout
        self._sock: socket.socket | None = None
        self._buf = b""
        self._ids = itertools.count(1)
        self.log: list[dict[str, Any]] = []      # every request/reply, for debugging and replay

    # ---- connection ---------------------------------------------------

    def connect(self) -> "BridgeClient":
        if self._sock is None:
            try:
                self._sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
            except ConnectionRefusedError:
                raise BridgeError("connect", f"no creo-bridge listening on {self.host}:{self.port} "
                                  "(is creo_bridge started in Creo's Auxiliary Applications?)") from None
        return self

    def close(self) -> None:
        if self._sock is not None:
            self._sock.close()
            self._sock = None

    def __enter__(self) -> "BridgeClient":
        return self.connect()

    def __exit__(self, *exc) -> None:
        self.close()

    # ---- calls --------------------------------------------------------

    def call_raw(self, cmd: str, **params: Any) -> dict[str, Any]:
        """Send a command and return the full reply (ok may be false)."""
        self.connect()
        req = {"id": next(self._ids), "cmd": cmd, "params": params}
        line = (json.dumps(req) + "\n").encode("utf-8")
        try:
            self._sock.sendall(line)
            while b"\n" not in self._buf:
                chunk = self._sock.recv(65536)
                if not chunk:
                    raise BridgeError(cmd, "bridge closed the connection")
                self._buf += chunk
        except socket.timeout:
            self.close()
            raise BridgeError(cmd, f"no reply within {self.timeout:g} s - Creo is probably waiting "
                                   "in an interactive dialog; check the Creo window") from None
        except OSError as e:
            self.close()
            raise BridgeError(cmd, f"connection error: {e}") from None
        raw, self._buf = self._buf.split(b"\n", 1)
        reply = json.loads(raw.decode("utf-8"))
        self.log.append({"request": req, "reply": reply})
        return reply

    def call(self, cmd: str, **params: Any) -> dict[str, Any]:
        """Send a command; return its result or raise BridgeError."""
        reply = self.call_raw(cmd, **params)
        if not reply.get("ok"):
            raise BridgeError(cmd, reply.get("error", "failed"), reply.get("code"), reply)
        return reply.get("result", {})
