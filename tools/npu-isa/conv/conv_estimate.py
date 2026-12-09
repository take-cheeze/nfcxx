"""Estimate NPU convolution tile schedules using tinygrad 0.14.0 lowering."""

from dataclasses import dataclass
from math import isfinite, prod
from operator import index

from conv_metis import dma_delay
from conv_schedule import _ConvSchedule


@dataclass(frozen=True)
class Rates:
    """Effective rates for a model with independent input and output DMA."""

    ops_per_second: float
    input_bytes_per_second: float
    output_bytes_per_second: float
    dma_start_seconds: float = 0.0
    dispatch_seconds: float = 0.0

    def __post_init__(self):
        values = (self.ops_per_second, self.input_bytes_per_second, self.output_bytes_per_second)
        overheads = (self.dma_start_seconds, self.dispatch_seconds)
        if any(not isfinite(x) or x <= 0 for x in values) or any(not isfinite(x) or x < 0 for x in overheads):
            raise ValueError("timing rates must be finite and positive and overheads finite and nonnegative")


def _tinygrad_counts(input_shape, layers, padding, element_bytes):
    from tinygrad import Device, Tensor, dtypes
    from tinygrad.codegen import to_program
    from tinygrad.helpers import Context
    from tinygrad.uop.ops import Ops

    value = Tensor.empty(1, *input_shape, dtype=dtypes.float32, device="PYTHON")
    intermediate_elements = 0
    for i, (layer, (top, left, bottom, right)) in enumerate(zip(layers, padding)):
        weight = Tensor.empty(*layer.weights.shape, dtype=dtypes.float32, device="PYTHON")
        bias = Tensor.empty(*layer.bias.shape, dtype=dtypes.float32, device="PYTHON")
        value = value.conv2d(weight, bias, stride=layer.stride, padding=(left, right, top, bottom))
        if layer.relu:
            value = value.relu()
        if i + 1 < len(layers):
            intermediate_elements += prod(value.shape)

    kernels = ops = loads_stores = memory = 0
    with Context(BEAM=0):
        for call in value.schedule_linear().src:
            ast = call.src[0]
            if ast.op is Ops.COPY:
                continue
            estimates = to_program(ast, Device["PYTHON"].renderer).src[0].arg.estimates
            kernels += 1
            ops += int(estimates.ops)
            loads_stores += int(estimates.lds)
            memory += int(estimates.mem)

    return {
        "tinygrad_kernels": kernels,
        "tinygrad_ops": ops,
        "tinygrad_load_store_bytes": loads_stores,
        "tinygrad_memory_bytes": memory,
        "input_bytes": prod(input_shape) * element_bytes,
        "output_bytes": prod(value.shape) * element_bytes,
        "intermediate_roundtrip_bytes": 2 * intermediate_elements * element_bytes,
    }


def _pipeline_seconds(count, slots, read, compute, write):
    # A slot owns its input/output buffers until the write completes.
    available = [0.0] * min(count, slots)
    read_end = compute_end = write_end = 0.0
    for i in range(count):
        slot = i % len(available)
        read_end = max(read_end, available[slot]) + read
        compute_end = max(compute_end, read_end) + compute
        write_end = max(write_end, compute_end) + write
        available[slot] = write_end
    return write_end


def estimate_schedules(input_shape, layers, candidates=(None,), *, tile_bytes=None, requests=2,
                       element_bytes=1, rates=None):
    """Return per-candidate and per-signature estimates in ranked order.

    None is the full output tile before applying the shared planner's FP16 byte budget.
    element_bytes applies to modeled transport only. Without rates, results remain in input order.
    """
    element_bytes = index(element_bytes)
    if element_bytes < 1:
        raise ValueError("element_bytes must be positive")
    layers = tuple(layers)
    reports = []
    cache = {}
    seen = set()
    for candidate in candidates:
        schedule = _ConvSchedule(input_shape, layers, tile_shape=candidate,
                                 tile_bytes=tile_bytes, requests=requests)
        if schedule.tile_shape in seen:
            continue
        seen.add(schedule.tile_shape)
        groups = []
        for (spatial, pads), tiles in schedule.groups.items():
            if (spatial, pads) not in cache:
                cache[spatial, pads] = _tinygrad_counts(
                    (schedule.input_shape[0], *spatial), layers, pads, element_bytes)
            per_tile = cache[spatial, pads]
            top, left, bottom, right = tiles[0].output
            group = {
                "input_spatial": spatial,
                "output_spatial": (bottom - top, right - left),
                "padding": pads,
                "tiles": len(tiles),
                "metis_submissions": len(tiles) + dma_delay(len(tiles), schedule.requests > 1),
                "per_tile": per_tile.copy(),
            }
            if rates is not None:
                read = rates.dma_start_seconds + per_tile["input_bytes"] / rates.input_bytes_per_second
                compute = rates.dispatch_seconds + per_tile["tinygrad_ops"] / rates.ops_per_second
                write = rates.dma_start_seconds + per_tile["output_bytes"] / rates.output_bytes_per_second
                group["stage_seconds_per_tile"] = {"read": read, "compute": compute, "write": write}
                group["serial_seconds"] = len(tiles) * (read + compute + write)
                group["ideal_pipeline_seconds"] = read + compute + write + (len(tiles) - 1) * max(read, compute, write)
                group["pipeline_seconds"] = _pipeline_seconds(len(tiles), schedule.requests, read, compute, write)
            groups.append(group)

        report = {
            "tile_shape": schedule.tile_shape,
            "tile_bytes_fp16": schedule.tile_bytes,
            "tiles": sum(group["tiles"] for group in groups),
            "metis_submissions": sum(group["metis_submissions"] for group in groups),
            "groups": groups,
            "totals": {key: sum(group["tiles"] * group["per_tile"][key] for group in groups)
                       for key in groups[0]["per_tile"]},
        }
        if rates is not None:
            for key in ("serial_seconds", "ideal_pipeline_seconds", "pipeline_seconds"):
                report[key] = sum(group[key] for group in groups)
        reports.append(report)
    return reports if rates is None else sorted(reports, key=lambda report: report["pipeline_seconds"])
