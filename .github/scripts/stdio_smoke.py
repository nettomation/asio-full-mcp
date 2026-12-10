#!/usr/bin/env python3
# Copyright 2026 Ocenasek Labs, s.r.o.
# SPDX-License-Identifier: Apache-2.0
"""Smoke test of an MCP server over stdio.

    stdio_smoke.py <server binary> <expected tool> [<expected serverInfo name>]

Talks to `<binary> --stdio` like an interactive client: sends initialize,
waits for its answer, then notifications/initialized and tools/list (again
waiting for the answer), then closes stdin and expects the server to exit.
Fails unless the tool list contains the expected tool (and serverInfo has
the expected name). Waiting for each answer catches a transport that only
answers once stdin is closed (all requests sent up front would hide that).
"""
import json
import queue
import subprocess
import sys
import tempfile
import threading

TIMEOUT_S = 30


def print_log(log) -> None:
    log.seek(0)
    text = log.read().decode(errors="replace").strip()
    print("server log (stderr):\n" + (text or "(empty)"), file=sys.stderr)


def main() -> int:
    binary, tool = sys.argv[1], sys.argv[2]
    server_name = sys.argv[3] if len(sys.argv) > 3 else None
    # The server's log (stderr) is printed when the test fails.
    log = tempfile.TemporaryFile()
    proc = subprocess.Popen([binary, "--stdio"], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=log)
    stdin, stdout = proc.stdin, proc.stdout
    assert stdin is not None and stdout is not None
    lines: "queue.Queue[bytes]" = queue.Queue()

    def read_stdout() -> None:
        for line in stdout:
            lines.put(line)

    threading.Thread(target=read_stdout, daemon=True).start()

    def send(message: dict) -> None:
        stdin.write((json.dumps(message) + "\n").encode())
        stdin.flush()

    def call(request_id: int, method: str, params: dict) -> dict:
        send({"jsonrpc": "2.0", "id": request_id, "method": method, "params": params})
        while True:
            try:
                line = lines.get(timeout=TIMEOUT_S).strip()
            except queue.Empty:
                proc.kill()
                proc.wait()
                print_log(log)
                raise SystemExit(f"FAIL: no answer to {method} within {TIMEOUT_S} s")
            if line.startswith(b"{"):
                message = json.loads(line)
                if message.get("id") == request_id:
                    return message.get("result", {})

    try:
        info = call(1, "initialize", {"protocolVersion": "2025-11-25", "capabilities": {},
                                      "clientInfo": {"name": "ci-smoke", "version": "1"}}).get("serverInfo", {})
        send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        tools = [t["name"] for t in call(2, "tools/list", {}).get("tools", [])]
        print(f"serverInfo: {json.dumps(info)}")
        print(f"tools: {tools}")
        stdin.close()
        try:
            code = proc.wait(timeout=TIMEOUT_S)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            print_log(log)
            print(f"FAIL: still running {TIMEOUT_S} s after stdin was closed", file=sys.stderr)
            return 1
    finally:
        if proc.poll() is None:
            proc.kill()
    if tool not in tools:
        print(f"FAIL: tool {tool!r} missing", file=sys.stderr)
        return 1
    if server_name is not None and info.get("name") != server_name:
        print(f"FAIL: serverInfo.name is {info.get('name')!r}, expected {server_name!r}", file=sys.stderr)
        return 1
    print(f"OK (exit code {code} after stdin closed)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
