# SPDX-License-Identifier: Apache-2.0
"""The wasi-testsuite's pinned wasm32-wasip3 guests (P14a D12), one row each: which group stages it, the world it
targets, and whether it serves HTTP. Staging (run-wasi-testsuite.py) refuses a guest no row lists and a row whose
guest is missing, so this is the one list of the suite. P14a runs the groups cli, clocks, random and filesystem;
sockets and http are P14b's. Python standard library only.
"""

from typing import NamedTuple


class SuiteGroup(NamedTuple):
    """One guest: its name (the .wasm without its extension), its group, its world and whether it serves."""

    name: str
    group: str
    world: str
    needsServe: bool


COMMAND = "wasi:cli/command"
SERVICE = "wasi:http/service"

# The groups each stage, in the order they run; P14a's first.
LOCAL_GROUPS = ("cli", "clocks", "random", "filesystem")
NETWORK_GROUPS = ("sockets", "http")

SUITE_GROUPS = (
    SuiteGroup("cli-env", "cli", COMMAND, False),
    SuiteGroup("cli-exit", "cli", COMMAND, False),
    SuiteGroup("cli-stdio-roundtrip", "cli", COMMAND, False),
    SuiteGroup("cli-stdio", "cli", COMMAND, False),
    SuiteGroup("cli-stdout-flush", "cli", COMMAND, False),
    SuiteGroup("cli-terminal", "cli", COMMAND, False),
    SuiteGroup("run-with-err", "cli", COMMAND, False),
    SuiteGroup("monotonic-clock", "clocks", COMMAND, False),
    SuiteGroup("multi-clock-wait", "clocks", COMMAND, False),
    SuiteGroup("wall-clock", "clocks", COMMAND, False),
    SuiteGroup("random", "random", COMMAND, False),
    SuiteGroup("filesystem-advise", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-dotdot", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-flags-and-type", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-hard-links", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-io", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-is-same-object", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-metadata-hash", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-mkdir-rmdir", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-open-errors", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-read-directory", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-rename", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-set-size", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-stat", "filesystem", COMMAND, False),
    SuiteGroup("filesystem-unlink-errors", "filesystem", COMMAND, False),
    SuiteGroup("sockets-echo", "sockets", COMMAND, False),
    SuiteGroup("sockets-tcp-bind", "sockets", COMMAND, False),
    SuiteGroup("sockets-tcp-connect", "sockets", COMMAND, False),
    SuiteGroup("sockets-tcp-listen", "sockets", COMMAND, False),
    SuiteGroup("sockets-tcp-properties", "sockets", COMMAND, False),
    SuiteGroup("sockets-tcp-receive", "sockets", COMMAND, False),
    SuiteGroup("sockets-tcp-send", "sockets", COMMAND, False),
    SuiteGroup("sockets-udp-bind", "sockets", COMMAND, False),
    SuiteGroup("sockets-udp-connect", "sockets", COMMAND, False),
    SuiteGroup("sockets-udp-properties", "sockets", COMMAND, False),
    SuiteGroup("sockets-udp-receive", "sockets", COMMAND, False),
    SuiteGroup("sockets-udp-send", "sockets", COMMAND, False),
    SuiteGroup("http-fields", "http", COMMAND, False),
    SuiteGroup("http-request", "http", COMMAND, False),
    SuiteGroup("http-request-options", "http", COMMAND, False),
    SuiteGroup("http-response", "http", COMMAND, False),
    SuiteGroup("http-client", "http", SERVICE, True),
    SuiteGroup("http-client-chunked", "http", SERVICE, True),
    SuiteGroup("http-client-headers", "http", SERVICE, True),
    SuiteGroup("http-client-method", "http", SERVICE, True),
    SuiteGroup("http-client-path", "http", SERVICE, True),
    SuiteGroup("http-client-path-none", "http", SERVICE, True),
    SuiteGroup("http-client-send-errors", "http", SERVICE, True),
    SuiteGroup("http-client-sent", "http", SERVICE, True),
    SuiteGroup("http-client-status", "http", SERVICE, True),
    SuiteGroup("http-client-trailer-error", "http", SERVICE, True),
    SuiteGroup("http-client-trailers", "http", SERVICE, True),
    SuiteGroup("http-service", "http", SERVICE, True),
    SuiteGroup("http-service-echo", "http", SERVICE, True),
    SuiteGroup("http-service-uri", "http", SERVICE, True),
)


class SkipReason(NamedTuple):
    """Why a guest's result is held as a skip rather than a pass or a failure, and how the run recognizes it."""

    name: str
    why: str
    # Every one of these appears in the failed run's standard error.
    stderrMarkers: tuple


# Every reason a run may hold a guest's result as a skip; the wrapper fails on a skip of any other reason, and
# `wasi-suite-skips-are-zero` on any skip at all.
SKIP_REASONS = (
    SkipReason(
        "NeedsWasi029Layer",
        "the guest also imports WASI 0.2.9 (Rust's wasm32-wasip3 standard library reaches WASI through 0.2): the "
        "narrow 0.2.9 compatibility layer is the task after P14a Task 18 (owner's ruling on #437)",
        ("unsatisfied import `wasi:", "@0.2."),
    ),
)
