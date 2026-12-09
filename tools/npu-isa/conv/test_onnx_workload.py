"""Verify that workload reports preserve symbolic metadata without evaluating it."""

import json
import unittest

from onnx import TensorProto, helper

from onnx_workload import describe_workload


class OnnxWorkloadTest(unittest.TestCase):
    def test_symbolic_metadata_and_liveness(self):
        x = helper.make_tensor_value_info("x", TensorProto.FLOAT, ["batch", 4])
        y = helper.make_tensor_value_info("y", TensorProto.FLOAT, ["batch", 4])
        graph = helper.make_graph([helper.make_node("Add", ["x", "x"], ["y"])], "graph", [x], [y])
        model = helper.make_model(graph)
        helper.set_model_props(model, {"onnxsim.mem_access": "48*batch", "onnxsim.compute_density": "0.5"})
        value = model.graph.input[0].metadata_props.add()
        value.key, value.value = "onnxsim.bytes", "16*batch"
        report = describe_workload(model)
        self.assertEqual(report["model"]["mem_access"], "48*batch")
        self.assertEqual(report["model"]["compute_density"], "0.5")
        self.assertEqual(report["tensors"]["x"]["bytes"], "16*batch")
        self.assertEqual(report["tensors"]["x"]["shape"], ["batch", 4])
        self.assertEqual(report["tensors"]["x"]["consumers"], [0])
        self.assertEqual(report["tensors"]["y"]["last_use"], len(graph.node))
        self.assertEqual(json.loads(json.dumps(report)), report)
