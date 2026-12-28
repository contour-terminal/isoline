#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Runs gate_model.py over its guests, and holds it to finding faults planted in copies of it.

Usage: python3 -I tests/dap/gate_model_test.py
"""

import pathlib
import subprocess
import sys
import tempfile
import unittest

MODEL = pathlib.Path(__file__).resolve().parent / "gate_model.py"
SOURCE = MODEL.read_text(encoding="utf-8")

# The guests, each with (requests that may wait, requests, outputs, stops); -1 outputs: it prints for ever.
SOUND = (
    ("component", 2, 3, 2, 1),
    ("component", 2, 3, -1, 1),
    ("component", 1, 4, 1, 2),
    ("component", 2, 5, 2, 2),
    ("component-busy", 2, 3, 0, 1),
    ("core", 2, 3, 0, 2),
    ("core-busy", 2, 3, 0, 1),
    ("core-stuck", 2, 3, 0, 1),
)

# The configurations a fault is looked for in, the smallest that show each.
SMALL = (("component", 2, 2, 2, 1), ("component-busy", 2, 2, 0, 0), ("core", 2, 2, 0, 1), ("core-stuck", 2, 2, 0, 1))

# Each fault: its name, and the replacements that plant it.
FAULTS = (
    ("the end event does not serve the waiting list",
     (("s._replace(endEv=False, waiting=0, endSeen=True)", "s._replace(endEv=False, endSeen=True)"),)),
    ("ending does not release a parked guest",
     (("            t = t._replace(gate='released', parkEv=False)\n        elif", "            pass\n        elif"),)),
    ("a breakpoint parks although the guest is to end",
     (("guest_end(t) if s.ending else park_at_stop(t)", "park_at_stop(t)"),)),
    ("a request taken while the gate is released asks for no park",
     (("t._replace(waiting=s.waiting + 1, gatePark=True, dbgPause=True)",
       "t._replace(waiting=s.waiting + 1, gatePark=s.gate == 'running' or s.gatePark, "
       "dbgPause=s.gate == 'running' or s.dbgPause)"),)),
    ("park wanted is cleared as the guest goes on from a release",
     (("s._replace(gate='running', gpc=s.back)", "s._replace(gate='running', gpc=s.back, gatePark=False)"),)),
    ("terminate before the start does not end the guest",
     (("        elif t.gate == 'notstarted':\n            t = guest_end(t)",
       "        elif t.gate == 'notstarted':\n            pass"),)),
    ("the write holds the guest's thread, and output is not dropped once the client is gone",
     (("    elif g in ('hostwait', 'waitroom'):   # between turns of a component's store\n        if s.ending:",
       "    elif g == 'waitroom':\n        if s.outq < OC:\n"
       "            out.append((\"guest: the write returns\", s._replace(gpc='run')))\n"
       "    elif g == 'hostwait':\n        if s.ending:"),
      ("    elif s.outq > 0:\n", "    elif s.outq > 0 and not s.closed:\n"))),
    ("a stop the session got before it began to end the guest is shown",
     (("        if t.gate == 'parked':\n            t = t._replace(gate='released', parkEv=False)",
       "        if t.gate == 'parked' and not t.parkEv:\n            t = t._replace(gate='released', parkEv=False)"),)),
    ("ending requests no pause, so that a busy guest runs on",
     (("t._replace(ending=True, gatePark=False, dbgPause=True, shown=False)",
       "t._replace(ending=True, gatePark=False, shown=False)"),)),
)


def run(script, configuration):
    """Runs the model @p script with @p configuration."""
    return subprocess.run([sys.executable, "-I", str(script), *map(str, configuration)], capture_output=True,
                          text=True, timeout=120, check=False)


class GateModel(unittest.TestCase):
    def testNothingHangs(self):
        for configuration in SOUND:
            with self.subTest(configuration=configuration):
                result = run(MODEL, configuration)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("no deadlock; the end is reachable from every state", result.stdout)

    def testPlantedFaultsAreFound(self):
        for name, replacements in FAULTS:
            with self.subTest(fault=name), tempfile.TemporaryDirectory() as directory:
                source = SOURCE
                for old, new in replacements:
                    self.assertEqual(source.count(old), 1, f"the model has changed: {old!r}")
                    source = source.replace(old, new)
                script = pathlib.Path(directory) / "gate_model.py"
                script.write_text(source, encoding="utf-8")
                results = [run(script, configuration) for configuration in SMALL]
                self.assertEqual([result.stderr for result in results], [""] * len(results))
                self.assertIn(1, [result.returncode for result in results])


if __name__ == "__main__":
    unittest.main()
