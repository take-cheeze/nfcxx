"""Tests using tinygrad 0.14.0. No accelerator or compiler SDK is required."""

import unittest

import numpy as np

from conv_estimate import Rates, _pipeline_seconds, estimate_schedules
from conv_schedule import Conv


class EstimateTest(unittest.TestCase):
    def test_pipeline_fill_drain_and_slot_reuse(self):
        self.assertEqual(_pipeline_seconds(3, 1, 2, 5, 3), 30)
        self.assertEqual(_pipeline_seconds(3, 2, 2, 5, 3), 20)
        self.assertEqual(_pipeline_seconds(1, 2, 2, 5, 3), 10)

    def test_tinygrad_counts_and_metis_submissions(self):
        weight = np.ones((2, 2, 3, 2), dtype=np.float16)
        bias = np.zeros(2, dtype=np.float16)
        layers = (Conv(weight, bias, padding=(1, 0, 1, 1), relu=True),
                  Conv(weight, bias))
        shape = (2, 8, 22)
        rates = Rates(10e9, 1e9, 1e9)
        reports = estimate_schedules(shape, layers, [None, (3, 3), (3, 3)], rates=rates)
        self.assertEqual(len(reports), 2)
        self.assertLessEqual(reports[0]["pipeline_seconds"], reports[1]["pipeline_seconds"])
        full, = (r for r in reports if r["tiles"] == 1)
        tiled, = (r for r in reports if r["tiles"] > 1)
        self.assertEqual(full["totals"]["output_bytes"], tiled["totals"]["output_bytes"])
        self.assertEqual(full["totals"]["output_bytes"], 2 * 6 * 21)
        self.assertGreater(tiled["totals"]["input_bytes"], full["totals"]["input_bytes"])
        self.assertGreater(tiled["totals"]["tinygrad_ops"], 0)
        self.assertGreater(tiled["totals"]["intermediate_roundtrip_bytes"], 0)
        self.assertGreater(tiled["metis_submissions"], tiled["tiles"])
        self.assertLess(tiled["pipeline_seconds"], tiled["serial_seconds"])
        self.assertLessEqual(tiled["ideal_pipeline_seconds"], tiled["pipeline_seconds"])
        self.assertEqual(full["ideal_pipeline_seconds"], full["serial_seconds"])
        for group in tiled["groups"]:
            stages = group["stage_seconds_per_tile"].values()
            self.assertAlmostEqual(group["ideal_pipeline_seconds"],
                                   sum(stages) + (group["tiles"] - 1) * max(stages))
