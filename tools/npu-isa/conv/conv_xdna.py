"""Run a tiled convolution chain on AMD XDNA with IRON ObjectFifos."""

from math import prod

import numpy as np

from conv_schedule import _ConvSchedule


def _kernel(input_shape, layers, pads):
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
        source.append(f"""    for (int co = 0; co < {cout}; ++co)
        for (int row = 0; row < {ho}; ++row)
            for (int col = 0; col < {wo}; ++col) {{
                float sum = 0.0f;
                for (int ci = 0; ci < {cin}; ++ci)
                    for (int kr = 0; kr < {kh}; ++kr)
                        for (int kc = 0; kc < {kw}; ++kc) {{
                            int r = row * {sh} + kr - {top};
                            int c = col * {sw} + kc - {left};
                            if (r >= 0 && r < {hin} && c >= 0 && c < {win}) {{
                                int x = (ci * {hin} + r) * {win} + c;
                                int w = ((co * {cin} + ci) * {kh} + kr) * {kw} + kc;
                                sum += {previous}[x] * params[{offset} + w];
                            }}
                        }}
                sum += params[{bias} + co];
                {dest}[(co * {ho} + row) * {wo} + col] = {activation};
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

    def __init__(self, input_shape, layers, *, tile_shape=None, tile_bytes=28 * 1024, requests=2):
        if requests not in (1, 2):
            raise ValueError("XDNA supports FIFO depth 1 or 2")
        # The shared planner counts logical FP16 bytes. Bound FP32 storage and FIFO slots.
        super().__init__(input_shape, layers, tile_shape=tile_shape,
                         tile_bytes=tile_bytes // (2 * requests), requests=requests)
        self.tile_bytes *= 2 * requests
        self.params = np.concatenate([
            value.ravel() for layer in self.layers for value in (layer.weights, layer.bias)
        ]).astype(np.float32)
        self.design = _make_design()

    def run(self, x):
        import aie.iron as iron

        if x.shape != self.input_shape or x.dtype != np.float16:
            raise ValueError("input must match the scheduled CHW shape and FP16 type")
        output = np.empty(self.output_shape, dtype=np.float16)
        for (spatial, pads), tiles in self.groups.items():
            input_shape = (self.input_shape[0], *spatial)
            top, left, bottom, right = tiles[0].output
            output_shape = (self.output_shape[0], bottom - top, right - left)
            inputs = np.empty((len(tiles), prod(input_shape)), dtype=np.float32)
            for buf, tile in zip(inputs, tiles):
                top, left, bottom, right = tile.source
                buf[:] = x[:, top:bottom, left:right].ravel()
            arguments = dict(source=_kernel(input_shape, self.layers, pads), count=len(tiles),
                             input_size=prod(input_shape), output_size=prod(output_shape),
                             param_size=self.params.size, depth=min(self.requests, len(tiles)))
            src = iron.tensor(inputs.ravel(), dtype=np.float32, device="npu")
            dst = iron.zeros(len(tiles) * arguments["output_size"], dtype=np.float32, device="npu")
            params = iron.tensor(self.params, dtype=np.float32, device="npu")
            self.design(src, dst, params, **arguments)
            for buf, tile in zip(dst.numpy().reshape((-1, *output_shape)), tiles):
                top, left, bottom, right = tile.output
                output[:, top:bottom, left:right] = buf
        return output
