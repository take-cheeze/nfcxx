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

    def test_onnxsim_model_info_estimates(self):
        try:
            import onnx
            from onnxsim.memory_planning import annotate_memory_plan
            from onnxsim.model_info import annotate_metadata
        except ImportError as exc:
            self.skipTest(str(exc))

        from conv_estimate import estimate_onnx_schedules
        from conv_onnx import conv_chain, tile_model
        from conv_schedule import Tile

        weights = np.full((2, 2, 3, 3), 0.1, dtype=np.float32)
        bias = np.zeros(2, dtype=np.float32)
        layers = [Conv(weights, bias, relu=True), Conv(weights, bias)]
        tile = Tile((0, 0, 4, 8), (0, 0, 8, 12), ((0, 0, 0, 0),) * 2)
        model = annotate_memory_plan(annotate_metadata(tile_model(layers, 2, 2, tile)))
        input_shape, restored = conv_chain(model)
        self.assertEqual(input_shape, (2, 8, 12))
        np.testing.assert_array_equal(restored[0].weights, weights)
        self.assertTrue(restored[0].relu)
        rates = Rates(1e9, 1e9, 1e9)
        reports = estimate_onnx_schedules(model, [None, (4, 2)], rates=rates, memory_plan=True)
        full, = (r for r in reports if r["tiles"] == 1)
        self.assertEqual(full["cost_source"], "onnxsim")
        self.assertEqual(full["totals"]["onnxsim_macs"], (6 * 10 + 4 * 8) * 2 * 2 * 9)
        self.assertEqual(full["totals"]["intermediate_roundtrip_bytes"], 2 * (2 * 6 * 10))
        self.assertEqual(full["onnxsim_peak_bytes"], full["source_model_onnxsim"]["memory_footprint"])
        source = full["source_model_workload"]
        self.assertEqual(source["model"]["initializer_count"], 4)
        self.assertEqual(source["model"]["operator_counts"], {"Conv": 2, "Relu": 1})
        self.assertEqual(source["nodes"][0]["macs"], 6 * 10 * 2 * 2 * 9)
        self.assertEqual(source["tensors"]["relu0"]["shape"], [1, 2, 6, 10])
        self.assertEqual(source["tensors"]["relu0"]["dtype"], "FLOAT")
        self.assertEqual(source["tensors"]["relu0"]["producer"], 1)
        self.assertEqual(source["tensors"]["relu0"]["last_use"], 2)
        self.assertIn("mem_offset", source["tensors"]["relu0"])
        self.assertEqual(source["split_boundaries"][1],
                         {"after_node": 1, "known_bytes": 4 * 2 * 6 * 10, "unknown_values": 0})
        self.assertNotIn("mem_offset", source["tensors"]["weights0"])
        tiled, = (r for r in reports if r["tiles"] > 1)
        tile_workload = tiled["groups"][0]["workload"]
        self.assertIn("activation_arena", tile_workload)
        self.assertLess(tile_workload["tensors"]["relu0"]["bytes"], source["tensors"]["relu0"]["bytes"])
        self.assertAlmostEqual(full["groups"][0]["stage_seconds_per_tile"]["compute"],
                               full["totals"]["onnxsim_flops"] / rates.ops_per_second)

        model.graph.node[0].attribute.append(onnx.helper.make_attribute("group", 2))
        with self.assertRaisesRegex(ValueError, "ungrouped"):
            estimate_onnx_schedules(model)
