#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Runs a command and asserts how it ends: isoline_fault_probe's outcomes, which end the process.

    expect_fault.py --expect signal:SEGV|exit:N|windows:0xC0000005 [--output TEXT] [--timeout SECONDS]
                    [--skip-status N] -- <command> [<argument>...]

signal:NAME  the command died of SIGNAME (POSIX).
exit:N       the command exited with status N.
windows:CODE the command ended with the 32-bit exit code CODE, as Windows reports an unhandled exception.
             Under wine on a POSIX host the status is that code's low byte, which is what is compared.
--output     the command's standard error or output holds TEXT.
--skip-status the command exiting with N means it could not run here: the script exits with N too, which
             the test's SKIP_RETURN_CODE counts as skipped.

Several endings, comma-separated (signal:SEGV,signal:BUS), each satisfy it: a system that may report one
fault as either signal.

A command still running at the timeout is killed and fails the expectation: a fault that loops (an ignored
synchronous fault run again forever) is a failure, never a hang of the suite. Exits 0 when the command ended
as expected, 1 when it did not, 2 on a malformed command line, and the --skip-status when the command exited
with it.
"""

import argparse
import os
import signal
import subprocess
import sys

# How each kind of expectation reads a value, and whether a return code matches it.
EXPECTATIONS = {
    "signal": (lambda value: int(signal.Signals["SIG" + value]),
               lambda expected, code: code == -expected),
    "exit": (int, lambda expected, code: code == expected),
    "windows": (lambda value: int(value, 16),
                lambda expected, code: code == expected or (os.name != "nt" and code == (expected & 0xFF))),
}


def parse_expectation(text):
    """The (kind, value) of one ending; raises ValueError when it names none."""
    kind, separator, value = text.partition(":")
    if not separator or kind not in EXPECTATIONS:
        raise ValueError(f"unknown expectation {text!r}: expected signal:NAME, exit:N or windows:CODE")
    try:
        return kind, EXPECTATIONS[kind][0](value)
    except (KeyError, ValueError) as error:
        raise ValueError(f"malformed expectation {text!r}") from error


def parse_expectations(text):
    """The (kind, value) pairs of an --expect argument, one per comma-separated ending."""
    return [parse_expectation(ending) for ending in text.split(",")]


def describe(code):
    """How a return code reads: a signal's name for a negative one."""
    if code < 0:
        try:
            return f"signal {signal.Signals(-code).name}"
        except ValueError:
            return f"signal {-code}"
    return f"exit status {code} (0x{code & 0xFFFFFFFF:08X})"


def main(arguments):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--expect", required=True)
    parser.add_argument("--output", default=None)
    parser.add_argument("--timeout", type=float, default=20.0)
    parser.add_argument("--skip-status", type=int, default=None)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    options = parser.parse_args(arguments)
    command = options.command[1:] if options.command[:1] == ["--"] else options.command
    if not command:
        print("expect_fault.py: no command", file=sys.stderr)
        return 2
    try:
        endings = parse_expectations(options.expect)
    except ValueError as error:
        print(f"expect_fault.py: {error}", file=sys.stderr)
        return 2
    try:
        completed = subprocess.run(command, capture_output=True, text=True, errors="replace",
                                   timeout=options.timeout, check=False)
    except subprocess.TimeoutExpired as expired:
        print(f"expect_fault.py: still running after {options.timeout} s, killed: {' '.join(command)}")
        for stream in (expired.stdout, expired.stderr):
            if stream:
                print(stream if isinstance(stream, str) else stream.decode(errors="replace"))
        return 1
    print(completed.stdout, end="")
    print(completed.stderr, end="")
    if options.skip_status is not None and completed.returncode == options.skip_status:
        print(f"expect_fault.py: skipped, the command exited with {options.skip_status}")
        return options.skip_status
    matches = any(EXPECTATIONS[kind][1](expected, completed.returncode) for kind, expected in endings)
    if not matches:
        print(f"expect_fault.py: expected {options.expect}, got {describe(completed.returncode)}")
        return 1
    if options.output is not None and options.output not in completed.stdout + completed.stderr:
        print(f"expect_fault.py: expected the output to hold {options.output!r}")
        return 1
    print(f"expect_fault.py: ended with {describe(completed.returncode)}, as expected")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
