"""Run tiled convolution chains through ONNX Runtime NPU providers."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager

import numpy as np

from conv_schedule import _ConvSchedule


class _OrtRequest:
    def __init__(self, session, executor):
        self.session = session
        self.executor = executor

    def start(self, data):
        self.future = self.executor.submit(self.session.run, None, {"input": data.astype(np.float32)})

    def result(self):
        return self.future.result()[0]


class OrtConvSchedule(_ConvSchedule):
    """Compile static tile graphs for an NPU execution provider."""

    def __init__(self, input_shape, layers, *, tile_shape=None, tile_bytes=None,
                 requests=2, provider="QNNExecutionProvider", provider_options=None, ep_device=None):
        super().__init__(input_shape, layers, tile_shape=tile_shape, tile_bytes=tile_bytes, requests=requests)
        import onnxruntime as ort

        options = ort.SessionOptions()
        options.intra_op_num_threads = 1
        provider_options = dict(provider_options or {})
        if ep_device is None:
            if provider not in ort.get_available_providers():
                raise RuntimeError(f"ONNX Runtime provider unavailable: {provider}")
            providers = [(provider, provider_options)]
        else:
            provider = ep_device.ep_name
            options.add_provider_for_devices([ep_device], provider_options)
            providers = None
        if provider != "CPUExecutionProvider":
            options.add_session_config_entry("session.disable_cpu_ep_fallback", "1")
        self.models = {}
        for signature, tiles in self.groups.items():
            model = self._onnx_model(tiles[0])
            session = ort.InferenceSession(model.SerializeToString(), sess_options=options,
                                           providers=providers)
            if provider not in session.get_providers():
                raise RuntimeError(f"ONNX Runtime failed to activate {provider}")
            session.disable_fallback()
            self.models[signature] = session

    def _onnx_model(self, tile):
        from onnx import TensorProto, helper, numpy_helper

        spatial, padding = tile.signature
        nodes = []
        constants = []
        source = "input"
        for i, (layer, pads) in enumerate(zip(self.layers, padding)):
            weights, bias, conv = f"weights{i}", f"bias{i}", f"conv{i}"
            constants.append(numpy_helper.from_array(layer.weights.astype(np.float32), weights))
            constants.append(numpy_helper.from_array(layer.bias.astype(np.float32), bias))
            nodes.append(helper.make_node("Conv", [source, weights, bias], [conv],
                                          pads=pads, strides=layer.stride))
            source = conv
            if layer.relu:
                source = f"relu{i}"
                nodes.append(helper.make_node("Relu", [conv], [source]))

        top, left, bottom, right = tile.output
        input_shape = [1, self.input_shape[0], *spatial]
        output_shape = [1, self.output_shape[0], bottom - top, right - left]
        graph = helper.make_graph(
            nodes, "conv_tile",
            [helper.make_tensor_value_info("input", TensorProto.FLOAT, input_shape)],
            [helper.make_tensor_value_info(source, TensorProto.FLOAT, output_shape)],
            initializer=constants,
        )
        return helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)], ir_version=9)

    @contextmanager
    def _request_pool(self, model, count):
        with ThreadPoolExecutor(max_workers=count) as executor:
            yield [_OrtRequest(model, executor) for _ in range(count)]
