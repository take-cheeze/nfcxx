"""Compile and stream tiled convolution chains on Axelera Metis with Voyager."""

from collections import deque
from hashlib import sha256
from itertools import chain, repeat
from pathlib import Path
from tempfile import TemporaryDirectory

import numpy as np

from conv_onnx import tile_model
from conv_schedule import _ConvSchedule


def _window(info, logical_shape):
    if (len(info.shape) != 4 or tuple(info.unpadded_shape) != logical_shape
            or np.dtype(info.dtype) != np.int8 or not np.isfinite(info.scale) or info.scale <= 0):
        raise ValueError(f"expected a quantized NHWC tensor with logical shape {logical_shape}")
    return tuple(slice(before, -after if after else None) for before, after in info.padding)


def dma_delay(tile_count, double_buffer):
    return 2 if double_buffer and tile_count > 2 else 0


def _run_tiles(instance, tiles, x, output, input_info, output_info, delay):
    tile = tiles[0]
    top, left, bottom, right = tile.output
    height, width = tile.signature[0]
    input_window = _window(input_info, (1, height, width, x.shape[0]))
    output_window = _window(output_info, (1, bottom - top, right - left, output.shape[0]))
    inputs = np.empty(input_info.shape, dtype=input_info.dtype)
    outputs = np.empty(output_info.shape, dtype=output_info.dtype)
    pending = deque()

    # The first delay results are invalid. Dummy submissions drain the last real results.
    for tile in chain(tiles, repeat(None, delay)):
        inputs.fill(input_info.zero_point)
        if tile is not None:
            top, left, bottom, right = tile.source
            values = x[:, top:bottom, left:right].transpose(1, 2, 0).astype(np.float32)
            inputs[input_window] = np.rint(values / input_info.scale + input_info.zero_point).clip(-128, 127)
        pending.append(tile)
        instance.run([inputs], [outputs])
        if len(pending) > delay:
            top, left, bottom, right = pending.popleft().output
            values = (outputs[output_window][0].astype(np.float32) - output_info.zero_point) * output_info.scale
            output[:, top:bottom, left:right] = values.transpose(2, 0, 1)


class MetisConvSchedule(_ConvSchedule):
    """Build and reuse one batch-one Voyager model per static tile signature."""

    def __init__(self, input_shape, layers, *, model_dir, tile_shape=None, tile_bytes=None,
                 double_buffer=True, device=None):
        super().__init__(input_shape, layers, tile_shape=tile_shape, tile_bytes=tile_bytes,
                         requests=2 if double_buffer else 1)
        self.model_dir = Path(model_dir).resolve()
        self.double_buffer = double_buffer
        self.device = device
        self.models = {}
        for signature, tiles in self.groups.items():
            graph = tile_model(self.layers, self.input_shape[0], self.output_shape[0], tiles[0])
            key = sha256(graph.SerializeToString()).hexdigest()
            self.models[signature] = (key, graph)

    def _calibration_tiles(self, calibration, tiles):
        for x in calibration():
            if x.shape != self.input_shape or x.dtype not in (np.float16, np.float32):
                raise ValueError("calibration samples must match the CHW input shape and use FP16 or FP32")
            for tile in tiles:
                top, left, bottom, right = tile.source
                yield np.ascontiguousarray(x[None, :, top:bottom, left:right], dtype=np.float32)

    @staticmethod
    def _artifact(directory):
        for path in (directory / "model.json", directory / "compiled_model" / "model.json"):
            if path.is_file():
                return path
        return None

    def compile(self, calibration):
        """Compile with a callable returning a fresh iterator of representative CHW samples."""
        from axelera import compiler

        self.model_dir.mkdir(parents=True, exist_ok=True)
        for signature, (key, graph) in self.models.items():
            dest = self.model_dir / key
            if self._artifact(dest) is not None:
                continue
            config = compiler.CompilerConfig(model_name="conv_tile", aipu_cores_used=1,
                                             resources_used=0.25, output_axm_format=False)
            dataset = self._calibration_tiles(calibration, self.groups[signature])
            quantized = compiler.quantize(model=graph, calibration_dataset=dataset, config=config)
            with TemporaryDirectory(dir=self.model_dir) as scratch:
                compiled = Path(scratch) / "compiled"
                compiled.mkdir()
                compiler.compile(model=quantized, config=config, output_dir=compiled)
                if self._artifact(compiled) is None:
                    raise RuntimeError("Voyager did not emit model.json in the compilation output")
                compiled.rename(dest)

    def run(self, x):
        """Run the compiled tiles and return the dequantized CHW FP16 output."""
        from axelera import runtime

        if x.shape != self.input_shape or x.dtype != np.float16:
            raise ValueError("input must match the scheduled CHW shape and FP16 type")
        output = np.empty(self.output_shape, dtype=np.float16)
        with runtime.Context() as context:
            connection = context.device_connect(device=self.device, num_sub_devices=1)
            for signature, tiles in self.groups.items():
                key, _ = self.models[signature]
                directory = self.model_dir / key
                path = self._artifact(directory)
                if path is None:
                    raise FileNotFoundError(f"compile the Metis schedule first: {directory}")
                model = context.load_model(str(path))
                try:
                    if model.preamble_graph or model.postamble_graph:
                        raise ValueError("Metis tile model must place the entire convolution chain on the AIPU")
                    input_info, = model.inputs()
                    output_info, = model.outputs()
                    delay = dma_delay(len(tiles), self.double_buffer)
                    instance = connection.load_model_instance(model, num_sub_devices=1, aipu_cores=1,
                                                              double_buffer=bool(delay))
                    try:
                        _run_tiles(instance, tiles, x, output, input_info, output_info, delay)
                    finally:
                        instance.release()
                finally:
                    model.release()
        return output
