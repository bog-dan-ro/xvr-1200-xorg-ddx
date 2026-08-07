#!/usr/bin/env python3
from __future__ import annotations

import importlib.util
from pathlib import Path
import sys
import unittest


HERE = Path(__file__).resolve().parent
SCRIPT = HERE.parents[1] / "tools" / "perf_report.py"
SPEC = importlib.util.spec_from_file_location("perf_report", SCRIPT)
assert SPEC and SPEC.loader
MODULE = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = MODULE
SPEC.loader.exec_module(MODULE)


class X11PerfParserTest(unittest.TestCase):
    def test_accepts_space_padded_rate(self) -> None:
        line = ("      17500 reps @   0.0654 msec "
                "( 15300.0/sec): 100x100 rectangle")
        match = MODULE.X11PERF.match(line)

        self.assertIsNotNone(match)
        assert match
        self.assertEqual(match.group("reps"), "17500")
        self.assertEqual(match.group("msec"), "0.0654")
        self.assertEqual(match.group("rate"), "15300.0")
        self.assertEqual(match.group("operation"), "100x100 rectangle")

    def test_rejects_aggregate_trep_row(self) -> None:
        line = ("     122500 trep @   0.0649 msec "
                "( 15400.0/sec): 100x100 rectangle")

        self.assertIsNone(MODULE.X11PERF.match(line))


if __name__ == "__main__":
    unittest.main()
