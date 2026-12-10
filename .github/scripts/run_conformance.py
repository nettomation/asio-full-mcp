#!/usr/bin/env python3
# Copyright 2026 Ocenasek Labs, s.r.o.
# SPDX-License-Identifier: Apache-2.0
"""Run the official MCP conformance suite against mcp_conformance_server.

    run_conformance.py <server binary> <results dir>

Starts the server on 127.0.0.1 in a clean environment (the initialize and
stateless rate limits raised: the suite opens one session per scenario in
parallel), then runs both pinned suite versions with the expected-failures
lists in examples/conformance_server/:

  - @modelcontextprotocol/conformance 0.1.16, active suite, 2025-11-25
  - @modelcontextprotocol/conformance 0.2.0-alpha.12, frozen 2026-07-28
    requirement set

Each run exits non-zero on a failure that is not listed (a regression) and
on a listed entry that passes now (stale: remove it). This script fails if
either run does, after running both. Needs node/npx on PATH.
"""
import os
import pathlib
import signal
import socket
import subprocess
import sys
import time

REPO = pathlib.Path(__file__).resolve().parents[2]
FIXTURES = REPO / "examples" / "conformance_server"
PORT = 18610
SUITES = [
    ("2025-11-25", "@modelcontextprotocol/conformance@0.1.16",
     ["--suite", "active", "--spec-version", "2025-11-25"]),
    ("2026-07-28", "@modelcontextprotocol/conformance@0.2.0-alpha.12",
     ["--requirements", "2026-07-28"]),
]


def wait_for_port(port: int, server: subprocess.Popen) -> None:
    for _ in range(100):
        if server.poll() is not None:
            sys.exit(f"server exited early with code {server.returncode}")
        try:
            socket.create_connection(("127.0.0.1", port), 0.2).close()
            return
        except OSError:
            time.sleep(0.1)
    sys.exit(f"server did not listen on port {port}")


def main() -> int:
    binary, results = sys.argv[1], pathlib.Path(sys.argv[2])
    results.mkdir(parents=True, exist_ok=True)
    env = {
        "HOME": os.environ.get("HOME", "/tmp"),
        "PATH": "/usr/bin:/bin",
        "MCP_INIT_MAX_PER_MINUTE": "100000",
        "MCP_STATELESS_MAX_PER_MINUTE": "100000",
    }
    log = open(results / "server.log", "w")
    server = subprocess.Popen([binary, "--port", str(PORT), "--bind", "127.0.0.1"], env=env,
                              stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
    failed = []
    try:
        wait_for_port(PORT, server)
        url = f"http://127.0.0.1:{PORT}/mcp"
        for revision, package, selection in SUITES:
            print(f"::group::{package} ({revision})", flush=True)
            cmd = ["npx", "-y", package, "server", "--url", url, *selection,
                   "--expected-failures", str(FIXTURES / f"expected-failures-{revision}.yml"),
                   "-o", str(results / revision)]
            start = time.time()
            rc = subprocess.call(cmd, timeout=900)
            print("::endgroup::", flush=True)
            print(f"{package} ({revision}): exit code {rc}, {time.time() - start:.0f} s", flush=True)
            if rc != 0:
                failed.append(revision)
    finally:
        os.killpg(server.pid, signal.SIGTERM)
        try:
            server.wait(10)
        except subprocess.TimeoutExpired:
            os.killpg(server.pid, signal.SIGKILL)
    if failed:
        print(f"Conformance baseline check failed for: {', '.join(failed)}. Unexpected failures are "
              "regressions; stale entries pass now and must be removed from "
              "examples/conformance_server/expected-failures-<revision>.yml.")
        return 1
    print("Conformance: all failures are the expected ones.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
