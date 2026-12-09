"""Run a tiled convolution chain on AMD XDNA with IRON ObjectFifos."""

from math import prod
from operator import index

import numpy as np

from conv_schedule import _ConvSchedule


_CHW_TO_HWC = (1, 2, 0)
_HWC_TO_CHW = (2, 0, 1)


def _kernel(input_shape, layers, pads, layout):
    source = ["extern \"C\" void conv_tile(const float *input, float *output, const float *params) {"]
    cin, hin, win = input_shape
    previous = "input"
    offset = 0
    for i, (layer, (top, left, bottom, right)) in enumerate(zip(layers, pads)):
        cout, _, kh, kw = layer.weights.shape
        sh, sw = layer.stride
        ho = (hin + top + bottom - kh) // sh + 1
        wo = (win + left + right - kw) // sw + 1
        dest = "output" if i == len(layers) - 1 else f"stage{i}"
        if dest != "output":
            source.append(f"    static float {dest}[{cout * ho * wo}];")
        bias = offset + layer.weights.size
        activation = "sum < 0.0f ? 0.0f : sum" if layer.relu else "sum"
        loops = [("co", cout), ("row", ho), ("col", wo)]
        if layout == "hwc":
            loops = [loops[1], loops[2], loops[0]]
        loops = "\n".join(
            f"{'    ' * indent}for (int {axis} = 0; {axis} < {size}; ++{axis})"
            for indent, (axis, size) in enumerate(loops, start=1)
        )
        x_index = f"(ci * {hin} + r) * {win} + c" if layout == "chw" else f"(r * {win} + c) * {cin} + ci"
        y_index = (f"(co * {ho} + row) * {wo} + col" if layout == "chw"
                   else f"(row * {wo} + col) * {cout} + co")
        source.append(f"""{loops} {{
                float sum = 0.0f;
                for (int ci = 0; ci < {cin}; ++ci)
                    for (int kr = 0; kr < {kh}; ++kr)
                        for (int kc = 0; kc < {kw}; ++kc) {{
                            int r = row * {sh} + kr - {top};
                            int c = col * {sw} + kc - {left};
                            if (r >= 0 && r < {hin} && c >= 0 && c < {win}) {{
                                int x = {x_index};
                                int w = ((co * {cin} + ci) * {kh} + kr) * {kw} + kc;
                                sum += {previous}[x] * params[{offset} + w];
                            }}
                        }}
                sum += params[{bias} + co];
                {dest}[{y_index}] = {activation};
            }}""")
        cin, hin, win = cout, ho, wo
        offset = bias + cout
        previous = dest
    source.append("}")
    return "\n".join(source)


def _make_design():
    import aie.iron as iron
    from aie.iron import CompileTime, ExternalFunction, In, ObjectFifo, Out, Program, Runtime, Worker
    from aie.iron.controlflow import range_

    @iron.jit
    def design(inputs: In, outputs: Out, params: In, *,
               source: CompileTime[str], count: CompileTime[int],
               input_size: CompileTime[int], output_size: CompileTime[int],
               param_size: CompileTime[int], depth: CompileTime[int]):
        input_tile = np.ndarray[(input_size,), np.dtype[np.float32]]
        output_tile = np.ndarray[(output_size,), np.dtype[np.float32]]
        param_tile = np.ndarray[(param_size,), np.dtype[np.float32]]
        all_inputs = np.ndarray[(count * input_size,), np.dtype[np.float32]]
        all_outputs = np.ndarray[(count * output_size,), np.dtype[np.float32]]
        incoming = ObjectFifo(input_tile, depth=depth, name="inputs")
        outgoing = ObjectFifo(output_tile, depth=depth, name="outputs")
        constants = ObjectFifo(param_tile, depth=1, name="params")
        compute = ExternalFunction("conv_tile", source_string=source,
                                   arg_types=[input_tile, output_tile, param_tile],
                                   compile_flags=["-ffp-contract=off"])

        def work(in_fifo, out_fifo, param_fifo, kernel):
            weights = param_fifo.acquire(1)
            for _ in range_(count):
                x = in_fifo.acquire(1)
                y = out_fifo.acquire(1)
                kernel(x, y, weights)
                in_fifo.release(1)
                out_fifo.release(1)
            param_fifo.release(1)

        def transfer(x, y, weights, in_fifo, out_fifo, param_fifo):
            param_fifo.fill(weights)
            in_fifo.fill(x)
            out_fifo.drain(y, wait=True)

        worker = Worker(work, fn_args=[incoming.cons(), outgoing.prod(), constants.cons(), compute])
        runtime = Runtime(transfer, [all_inputs, all_outputs, param_tile,
                                     incoming.prod(), outgoing.cons(), constants.prod()])
        return Program(iron.get_current_device(), runtime, workers=[worker]).resolve_program()

    return design


class XdnaConvSchedule(_ConvSchedule):
    """Use one AIE core per tile group with FP32 arithmetic and FP16 host I/O."""

    def __init__(self, input_shape, layers, *, tile_shape=None, tile_bytes=28 * 1024, requests=2,
                 layout="auto", host_layout="chw"):
        requests = index(requests)
        if requests not in (1, 2):
            raise ValueError("XDNA supports FIFO depth 1 or 2")
        if layout not in ("auto", "chw", "hwc") or host_layout not in ("chw", "hwc"):
            raise ValueError("expected an XDNA layout of auto, chw or hwc and host layout of chw or hwc")
        self.host_layout = host_layout
        self.layout = host_layout if layout == "auto" else layout
        # Only the input and output FIFOs have multiple slots. Parameters and scratch are resident.
        super().__init__(input_shape, layers, tile_shape=tile_shape, tile_bytes=tile_bytes,
                         requests=requests, storage_bytes=4, io_slots=requests,
                         constant_dtypes=(np.float16, np.float32))
        self.params = np.concatenate([
            value.ravel() for layer in self.layers for value in (layer.weights, layer.bias)
        ]).astype(np.float32)
        self.design = _make_design()

    @classmethod
    def from_onnx(cls, model, **options):
        """Schedule an ONNX chain and retain any attached onnxsim model metrics."""
        from conv_onnx import conv_chain, onnxsim_metrics
        from onnx_workload import describe_workload

        shape, layers = conv_chain(model)
        schedule = cls(shape, layers, **options)
        schedule.source_model_onnxsim = onnxsim_metrics(model)
        schedule.source_model_workload = describe_workload(model)
        return schedule

    def run(self, x):
        import aie.iron as iron

        if self.host_layout == "hwc":
            x = x.transpose(_HWC_TO_CHW)
        if x.shape != self.input_shape or x.dtype != np.float16:
            raise ValueError("input must match the scheduled host layout, logical shape and FP16 type")
        channels, height, width = self.output_shape
        host_shape = (height, width, channels) if self.host_layout == "hwc" else self.output_shape
        result = np.empty(host_shape, dtype=np.float16)
        output = result.transpose(_HWC_TO_CHW) if self.host_layout == "hwc" else result
        for (spatial, pads), tiles in self.groups.items():
            input_shape = (self.input_shape[0], *spatial)
            top, left, bottom, right = tiles[0].output
            output_shape = (self.output_shape[0], bottom - top, right - left)
            inputs = np.empty((len(tiles), prod(input_shape)), dtype=np.float32)
            for buf, tile in zip(inputs, tiles):
                top, left, bottom, right = tile.source
                crop = x[:, top:bottom, left:right]
                if self.layout == "hwc":
                    crop = crop.transpose(_CHW_TO_HWC)
                np.copyto(buf.reshape(crop.shape), crop)
            arguments = dict(source=_kernel(input_shape, self.layers, pads, self.layout), count=len(tiles),
                             input_size=prod(input_shape), output_size=prod(output_shape),
                             param_size=self.params.size, depth=min(self.requests, len(tiles)))
            src = iron.tensor(inputs.ravel(), dtype=np.float32, device="npu")
            dst = iron.zeros(len(tiles) * arguments["output_size"], dtype=np.float32, device="npu")
            params = iron.tensor(self.params, dtype=np.float32, device="npu")
            self.design(src, dst, params, **arguments)
            channels, height, width = output_shape
            packed_shape = (height, width, channels) if self.layout == "hwc" else output_shape
            for buf, tile in zip(dst.numpy().reshape((-1, *packed_shape)), tiles):
                top, left, bottom, right = tile.output
                if self.layout == "hwc":
                    buf = buf.transpose(_HWC_TO_CHW)
                output[:, top:bottom, left:right] = buf
        return result
