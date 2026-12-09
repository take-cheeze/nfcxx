"""Run tiled convolution chains through ONNX Runtime NPU providers."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager

import numpy as np

from conv_onnx import tile_model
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
            model = tile_model(self.layers, self.input_shape[0], self.output_shape[0], tiles[0])
            session = ort.InferenceSession(model.SerializeToString(), sess_options=options,
                                           providers=providers)
            if provider not in session.get_providers():
                raise RuntimeError(f"ONNX Runtime failed to activate {provider}")
            session.disable_fallback()
            self.models[signature] = session

    @contextmanager
    def _request_pool(self, model, count):
        with ThreadPoolExecutor(max_workers=count) as executor:
            yield [_OrtRequest(model, executor) for _ in range(count)]
