#!/usr/bin/env python3
from __future__ import annotations

import importlib.util
from pathlib import Path
import sys
import unittest


HERE = Path(__file__).resolve().parent
SCRIPT = HERE.parents[1] / "tools" / "xtrace_hist.py"
SPEC = importlib.util.spec_from_file_location("xtrace_hist", SCRIPT)
assert SPEC and SPEC.loader
MODULE = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = MODULE
SPEC.loader.exec_module(MODULE)


class XtraceHistogramTest(unittest.TestCase):
    def test_hand_counted_fixture(self) -> None:
        fixture = HERE / "xtrace_hand.raw"
        with fixture.open("r", encoding="utf-8") as stream:
            result = MODULE.parse_trace(stream, str(fixture))

        self.assertEqual(result["total_request_count"], 9)
        self.assertEqual(result["total_request_bytes"], 280)
        expected = {
            "PutImage": (1, 56, 1, 32),
            "MIT-SHM ShmPutImage": (1, 40, 1, 80),
            "PolyFillRectangle": (1, 28, 2, 0),
            "CopyArea": (1, 28, 1, 0),
            "Render Composite": (1, 36, 1, 0),
            "Render CompositeGlyphs8/16/32": (1, 40, 0, 0),
            "Other core drawing": (1, 20, 0, 0),
            "Protocol/control/event traffic": (2, 32, 0, 0),
        }
        for family, values in expected.items():
            stats = result["families"][family]
            self.assertEqual((stats["count"], stats["request_bytes"],
                              stats["rect_count"], stats["pixel_bytes"]),
                             values)
        self.assertEqual(result["extensions"]["000"]["MIT-SHM"], 130)
        self.assertEqual(result["extensions"]["000"]["RENDER"], 138)
        self.assertEqual(result["mitshm"]["ShmPutImage"], 1)
        self.assertFalse(result["unparsed_request_lines"])


if __name__ == "__main__":
    unittest.main()
