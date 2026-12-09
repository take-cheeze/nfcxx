"""Plan and execute tiled linear Conv/Bias/ReLU chains."""

from collections import defaultdict, deque
from contextlib import nullcontext
from dataclasses import dataclass
from operator import index

import numpy as np


@dataclass(frozen=True)
class Conv:
    weights: np.ndarray  # (output channels, input channels, kernel height, kernel width)
    bias: np.ndarray
    stride: tuple[int, int] = (1, 1)
    padding: tuple[int, int, int, int] = (0, 0, 0, 0)  # top, left, bottom, right
    relu: bool = False


@dataclass(frozen=True)
class Tile:
    output: tuple[int, int, int, int]  # top, left, bottom, right (exclusive)
    source: tuple[int, int, int, int]
    padding: tuple[tuple[int, int, int, int], ...]  # local padding per layer

    @property
    def signature(self):
        top, left, bottom, right = self.source
        return (bottom - top, right - left), self.padding


class _ConvSchedule:
    def __init__(self, input_shape, layers, *, tile_shape, tile_bytes, requests, storage_bytes=2, io_slots=1, constant_dtypes=(np.float16,)):
        self.input_shape = tuple(map(index, input_shape))
        self.layers = tuple(layers)
        if len(self.input_shape) != 3 or min(self.input_shape) < 1 or not self.layers:
            raise ValueError("expected a positive CHW input shape and a nonempty convolution chain")
        requests = index(requests)
        if requests < 1:
            raise ValueError("requests must be positive")
        self.requests = requests
        shapes = [self.input_shape]
        for layer in self.layers:
            channels, height, width = shapes[-1]
            weights = layer.weights
            if weights.ndim != 4 or min(weights.shape) < 1 or weights.shape[1] != channels:
                raise ValueError("expected nonempty OIHW weights matching the input channels")
            count, _, kh, kw = weights.shape
            if (weights.dtype not in constant_dtypes or layer.bias.dtype not in constant_dtypes
                    or layer.bias.shape != (count,)):
                raise ValueError("expected supported floating-point weights and one bias per output channel")
            sh, sw = layer.stride
            top, left, bottom, right = layer.padding
            if min(sh, sw) < 1 or not (0 <= top < kh and 0 <= bottom < kh
                                      and 0 <= left < kw and 0 <= right < kw):
                raise ValueError("expected positive strides and padding smaller than the kernel")
            oh = (height + top + bottom - kh) // sh + 1
            ow = (width + left + right - kw) // sw + 1
            if min(oh, ow) < 1:
                raise ValueError("convolution has an empty output")
            shapes.append((count, oh, ow))

        self.output_shape = shapes[-1]
        _, oh, ow = self.output_shape
        th, tw = (oh, ow) if tile_shape is None else map(index, tile_shape)
        if min(th, tw) < 1:
            raise ValueError("tile dimensions must be positive")
        th, tw = min(th, oh), min(tw, ow)
        constant_elements = sum(layer.weights.size + layer.bias.size for layer in self.layers)

        def footprint(height, width):
            # Bound each activation by its unclipped receptive field and full shape.
            count, _, _ = shapes[-1]
            elements = io_slots * count * height * width
            for i in range(len(self.layers) - 1, -1, -1):
                layer = self.layers[i]
                count, full_h, full_w = shapes[i]
                kh, kw = layer.weights.shape[2:]
                sh, sw = layer.stride
                height = min(full_h, (height - 1) * sh + kh)
                width = min(full_w, (width - 1) * sw + kw)
                elements += (io_slots if i == 0 else 1) * count * height * width
            return storage_bytes * (constant_elements + elements)

        if tile_bytes is not None:
            if footprint(1, 1) > tile_bytes:
                raise ValueError("tile budget cannot hold the estimated footprint of one output pixel")
            while footprint(th, tw) > tile_bytes:
                if th >= tw:
                    th = (th + 1) // 2
                else:
                    tw = (tw + 1) // 2
        self.tile_shape = th, tw
        self.tile_bytes = footprint(th, tw)

        self.groups = defaultdict(list)
        for row in range(0, oh, th):
            for col in range(0, ow, tw):
                output = row, col, min(row + th, oh), min(col + tw, ow)
                top, left, bottom, right = output
                pads = []
                for layer, (_, height, width) in zip(reversed(self.layers), reversed(shapes[:-1])):
                    kh, kw = layer.weights.shape[2:]
                    sh, sw = layer.stride
                    ph, pw = layer.padding[:2]
                    top, left = top * sh - ph, left * sw - pw
                    bottom = (bottom - 1) * sh - ph + kh
                    right = (right - 1) * sw - pw + kw
                    pads.append((max(0, -top), max(0, -left),
                                 max(0, bottom - height), max(0, right - width)))
                    top, left = max(0, top), max(0, left)
                    bottom, right = min(height, bottom), min(width, right)
                tile = Tile(output, (top, left, bottom, right), tuple(reversed(pads)))
                self.groups[tile.signature].append(tile)

    def run(self, x):
        """Run a CHW FP16 input and return the stitched CHW FP16 output."""
        if x.shape != self.input_shape or x.dtype != np.float16:
            raise ValueError("input must match the scheduled CHW shape and FP16 type")
        output = np.empty(self.output_shape, dtype=np.float16)
        for signature, tiles in self.groups.items():
            count = min(self.requests, len(tiles))
            with self._request_pool(self.models[signature], count) as free:
                self._run_group(x, output, tiles, free)
        return output

    def _run_group(self, x, output, tiles, free):
        pending = deque()

        def finish():
            request, tile = pending.popleft()
            result = request.result()
            top, left, bottom, right = tile.output
            output[:, top:bottom, left:right] = result[0]
            free.append(request)

        try:
            for tile in tiles:
                top, left, bottom, right = tile.source
                data = np.ascontiguousarray(x[None, :, top:bottom, left:right])
                if not free:
                    finish()
                request = free.pop()
                request.start(data)
                pending.append((request, tile))
            while pending:
                finish()
        finally:
            # Drain other active requests if packing, submission or inference fails.
            while pending:
                request, _ = pending.popleft()
                try:
                    request.result()
                except Exception:
                    pass


class _OpenVINORequest:
    def __init__(self, model):
        self.request = model.create_infer_request()

    def start(self, data):
        self.request.start_async({0: data})

    def result(self):
        self.request.wait()
        return self.request.get_output_tensor().data


class ConvSchedule(_ConvSchedule):
    """Compile reusable tile graphs with OpenVINO."""

    def __init__(self, input_shape, layers, *, tile_shape=None, tile_bytes=None,
                 requests=2, device="NPU", core=None):
        super().__init__(input_shape, layers, tile_shape=tile_shape, tile_bytes=tile_bytes, requests=requests)
        import openvino as ov

        core = ov.Core() if core is None else core
        self.models = {
            signature: core.compile_model(self._model(ov, signature), device)
            for signature in self.groups
        }

    def _model(self, ov, signature):
        from openvino import opset13 as ops

        spatial, padding = signature
        source = ops.parameter([1, self.input_shape[0], *spatial], np.float16, name="input")
        value = source
        for layer, pads in zip(self.layers, padding):
            value = ops.convolution(value, ops.constant(layer.weights), list(layer.stride),
                                    list(pads[:2]), list(pads[2:]), [1, 1])
            value = ops.add(value, ops.constant(layer.bias.reshape(1, -1, 1, 1)))
            if layer.relu:
                value = ops.relu(value)
        return ov.Model([value], [source], "conv_tile")

    def _request_pool(self, model, count):
        return nullcontext([_OpenVINORequest(model) for _ in range(count)])
