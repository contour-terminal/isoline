#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Whether perf attributes samples in Isoline's generated code to its symbols.

Runs `isoline_inspect <module> --run=run --profile=<output>` under `perf record`, then reads the profile
(`perf inject --jit` first for a jitdump) with `perf report`, and passes when the symbol it is given got
samples. Nothing is timed: it asks only where samples landed. It skips (exit 77) where perf is absent or
refuses to record (perf_event_paranoid), and removes every file it and the run made.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

SKIP = 77


def run(command, cwd):
    return subprocess.run(command, cwd=cwd, capture_output=True, text=True, check=False)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inspect", required=True, help="the isoline_inspect executable")
    parser.add_argument("--module", required=True, help="the workload module")
    parser.add_argument("--profile", required=True, choices=["perf-map", "jitdump"])
    parser.add_argument("--symbol", required=True, help="the symbol that must get samples")
    parser.add_argument("--scratch", required=True, help="a directory for the profile's files")
    args = parser.parse_args(argv)
    # perf runs the tool in a scratch directory of its own, where the jitdump is written.
    args.inspect = os.path.abspath(args.inspect)
    args.module = os.path.abspath(args.module)

    perf = shutil.which("perf")
    if perf is None:
        print("perf is not installed: skipped")
        return SKIP
    os.makedirs(args.scratch, exist_ok=True)
    work = tempfile.mkdtemp(dir=args.scratch)
    perf_map = None
    try:
        recorded = run([perf, "record", "-k", "mono", "-o", "perf.data", "--",
                        args.inspect, args.module, "--run=run", f"--profile={args.profile}"], work)
        pid = re.search(r"^pid (\d+)$", recorded.stderr, re.MULTILINE)
        if pid:
            perf_map = f"/tmp/perf-{pid.group(1)}.map"
        if recorded.returncode != 0:
            if "perf_event_paranoid" in recorded.stderr or "Permission" in recorded.stderr:
                print("perf may not record here: skipped\n" + recorded.stderr)
                return SKIP
            print("perf record failed:\n" + recorded.stderr)
            return 1
        data = "perf.data"
        if args.profile == "jitdump":
            injected = run([perf, "inject", "--jit", "-i", data, "-o", "perf.jit.data"], work)
            if injected.returncode != 0:
                print("perf inject --jit failed:\n" + injected.stderr)
                return 1
            data = "perf.jit.data"
        report = run([perf, "report", "-i", data, "--stdio", "--sort", "sym"], work)
        if report.returncode != 0:
            print("perf report failed:\n" + report.stderr)
            return 1
        samples = [line for line in report.stdout.splitlines()
                   if not line.startswith("#") and re.search(rf"\[\.\] {re.escape(args.symbol)}\s*$", line)]
        print("\n".join(report.stdout.splitlines()[:40]))
        if not samples:
            print(f"no samples attributed to {args.symbol}")
            return 1
        print(f"attributed: {samples[0].strip()}")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)
        if perf_map:
            if os.path.exists(perf_map):
                os.remove(perf_map)


if __name__ == "__main__":
    sys.exit(main())
