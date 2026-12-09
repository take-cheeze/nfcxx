"""Numerical and onnxsim estimate checks for matrix operator schedules."""

import unittest

import numpy as np
from onnx import helper, numpy_helper
from onnx.reference import ReferenceEvaluator

from conv_estimate import Rates, estimate_onnx_schedules
from onnx_operator_schedule import OnnxOperatorSchedule


def model_for(op, args, output_shape, *, constants=(), **attrs):
    elem_type = helper.np_dtype_to_tensor_dtype(next(iter(args.values())).dtype)
    inputs = [helper.make_tensor_value_info(name, elem_type, tensor.shape)
              for name, tensor in args.items() if name not in constants]
    initializers = [numpy_helper.from_array(args[name], name) for name in constants]
    output = helper.make_tensor_value_info("output", elem_type, output_shape)
    graph = helper.make_graph([helper.make_node(op, list(args), ["output"], **attrs)],
                              "test", inputs, [output], initializer=initializers)
    return helper.make_model(graph, opset_imports=[helper.make_opsetid("", 23)], ir_version=9)


class OnnxOperatorScheduleTest(unittest.TestCase):
    def setUp(self):
        self.rng = np.random.default_rng(123)

    def data(self, *shape):
        return self.rng.standard_normal(shape).astype(np.float32)

    def check(self, op, args, output_shape, tile, *, constants=(), **attrs):
        model = model_for(op, args, output_shape, constants=constants, **attrs)
        inputs = {name: tensor for name, tensor in args.items() if name not in constants}
        result, = ReferenceEvaluator(model).run(None, inputs)
        import openvino as ov

        core = ov.Core()
        core.set_property("CPU", {"INFERENCE_PRECISION_HINT": "f32"})
        schedule = OnnxOperatorSchedule(model, tile_shape=tile, device="CPU", core=core)
        np.testing.assert_allclose(schedule.run(inputs), result, rtol=2e-3, atol=2e-3)
        return model

    def test_broadcast_matmul_and_tails(self):
        self.check("MatMul", {"a": self.data(2, 5, 4), "b": self.data(1, 4, 7)}, (2, 5, 7), (2, 3))

    def test_scalar_initializer_bias(self):
        args = {"a": self.data(3, 4), "b": self.data(4, 5), "bias": np.array(.5, dtype=np.float32)}
        self.check("Gemm", args, (3, 5), (2, 2), constants=("bias",))

    def test_gemm_transposes_alpha_beta_and_broadcast(self):
        args = {"a": self.data(4, 5), "b": self.data(7, 4), "bias": self.data(5, 1)}
        self.check("Gemm", args, (5, 7), (3, 4), constants=("b",), transA=1, transB=1, alpha=.5, beta=.25)

    def test_attention_causal_and_cross_attention(self):
        for causal, keys, dtype in ((0, 6, np.float32), (1, 5, np.float16)):
            with self.subTest(causal=causal):
                args = {"q": self.data(1, 2, 5, 3).astype(dtype),
                        "k": self.data(1, 2, keys, 3).astype(dtype),
                        "v": self.data(1, 2, keys, 4).astype(dtype)}
                self.check("Attention", args, (1, 2, 5, 4), (2, 4), is_causal=causal)

    def test_onnxsim_attention_cost(self):
        try:
            from onnxsim.model_info import annotate_metadata
        except ImportError as exc:
            self.skipTest(str(exc))
        args = {"q": self.data(1, 2, 5, 3), "k": self.data(1, 2, 6, 3), "v": self.data(1, 2, 6, 4)}
        model = annotate_metadata(model_for("Attention", args, (1, 2, 5, 4)))
        full, = estimate_onnx_schedules(model, rates=Rates(1e9, 1e9, 1e9))
        tiled, = estimate_onnx_schedules(model, [(2, 4)], memory_plan=True)
        self.assertEqual(full["totals"]["onnxsim_macs"], 2 * 5 * 6 * (3 + 4))
        self.assertEqual(full["source_model_onnxsim"]["macs"], full["totals"]["onnxsim_macs"])
        self.assertEqual(tiled["totals"]["onnxsim_macs"], full["totals"]["onnxsim_macs"])
        self.assertGreater(tiled["totals"]["input_bytes"], full["totals"]["input_bytes"])
        workload = tiled["groups"][0]["workload"]
        self.assertEqual(workload["tensors"]["prob"]["shape"], [1, 2, 2, 6])
        self.assertEqual(workload["nodes"][workload["tensors"]["prob"]["last_use"]]["operator"], "MatMul")
        self.assertIn("mem_size", workload["tensors"]["prob"])
        self.assertGreater(full["ideal_pipeline_seconds"], 0)
        self.assertEqual(estimate_onnx_schedules(model, tile_bytes=1), [])
        with self.assertRaisesRegex(ValueError, "full value width"):
            estimate_onnx_schedules(model, [(2, 2)])
