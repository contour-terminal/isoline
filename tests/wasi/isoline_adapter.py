# SPDX-License-Identifier: Apache-2.0
"""The wasi-testsuite runner's adapter for Isoline (P14a D12, P14b Task 17): it maps a test's arguments, environment
and root directory to `isoline run` flags, or, for a guest of the wasi:http/service world, to `isoline serve` on a
port the system picks (the runner reads the URL from the first line of its standard error). The network is granted
by proposal, as the reference adapter does: `sockets` inherits the network, `http` may connect to the loopback
servers the runner starts and look up `localhost`. The runner loads it as a module; run as a script it does nothing (the runner's
check for a legacy adapter). It never raises: an exception in compute_argv ends the whole run, so whatever it does
not know it ignores, and staging, not the adapter, decides what runs.

The wrapper (run-wasi-testsuite.py) sets ISOLINE_PROGRAM (the tool), ISOLINE_WASI_SUITE_TIMEOUT_SCALE (D12) and,
for the call log, ISOLINE_WASI_CALL_LOG_DIR. Python standard library only.
"""

import os
import subprocess
from pathlib import Path

# The runner's per-test timeout before the scale (D12): its own 5 s default is too short for a first compile.
BASE_TIMEOUT_SECONDS = 30.0

# The world `isoline serve` runs (P14b D9).
SERVICE_WORLD = "wasi:http/service"

# The network flags each proposal's tests get (P14b D10): the reference adapter's inherit-network for sockets; for
# http, the loopback servers the runner starts, by address and by `localhost`. Adding a proposal is adding a row.
NETWORK_FLAGS = {
    "sockets": ["--inherit-network"],
    "http": ["--allow-connect", "127.0.0.1:*", "--allow-connect", "[::1]:*", "--allow-lookup", "localhost"],
}


def _program():
    return os.environ.get("ISOLINE_PROGRAM", "isoline")


def get_name():
    return "isoline"


def get_version():
    try:
        result = subprocess.run([_program(), "--version"], capture_output=True, text=True, timeout=60, check=False)
        words = result.stdout.split()
        return words[-1] if words else "unknown"
    except (OSError, subprocess.SubprocessError):
        return "unknown"


def get_wasi_versions():
    return ["wasm32-wasip3"]


def get_wasi_worlds():
    return ["wasi:cli/command", SERVICE_WORLD]


def get_timeout_seconds():
    try:
        scale = float(os.environ.get("ISOLINE_WASI_SUITE_TIMEOUT_SCALE", "1"))
    except ValueError:
        scale = 1.0
    return BASE_TIMEOUT_SECONDS * max(scale, 1.0)


def compute_argv(test_path, args_env_root, proposals, wasi_world, wasi_version):
    """`isoline run [--env K=V]… [--dir <root>::/] [network] [--wasi-call-log <log>] <test.wasm> -- <args…>`, or
    `isoline serve --listen 127.0.0.1:0 [--env K=V]… [network] [--wasi-call-log <log>] <test.wasm>` for a service."""
    del wasi_version  # staging decides what runs (D12)
    try:
        args, env, root = args_env_root
    except (TypeError, ValueError):
        args, env, root = [], {}, None
    serves = wasi_world == SERVICE_WORLD
    argv = [_program(), "serve", "--listen", "127.0.0.1:0"] if serves else [_program(), "run"]
    for name, value in dict(env or {}).items():
        argv += ["--env", f"{name}={value}"]
    if root:
        argv += ["--dir", f"{root}::/"]
    for proposal in proposals or []:
        argv += NETWORK_FLAGS.get(str(proposal), [])
    log_directory = os.environ.get("ISOLINE_WASI_CALL_LOG_DIR")
    if log_directory:
        argv += ["--wasi-call-log", str(Path(log_directory) / (Path(str(test_path)).stem + ".log"))]
    argv += [str(test_path)]
    if not serves:
        argv += ["--", *[str(arg) for arg in (args or [])]]
    return argv


if __name__ == "__main__":
    pass
