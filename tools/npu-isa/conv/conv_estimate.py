"""Estimate NPU convolution tile schedules with tinygrad or onnxsim."""

from dataclasses import dataclass
from math import isfinite, prod
from operator import index

import numpy as np

from conv_metis import dma_delay
from conv_onnx import conv_chain, onnxsim_metrics, tile_model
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



def _onnxsim_counts(schedule, tile, element_bytes):
    from onnxsim.model_info import annotate_metadata

    model = annotate_metadata(tile_model(schedule.layers, schedule.input_shape[0], schedule.output_shape[0], tile))
    metrics = onnxsim_metrics(model)
    tensor_bytes = {value.name: int(entry.value)
                    for value in (*model.graph.input, *model.graph.value_info, *model.graph.output)
                    for entry in value.metadata_props if entry.key == "onnxsim.bytes"}
    source, = model.graph.input
    output, = model.graph.output
    conv_inputs = [node.input[0] for node in model.graph.node if node.op_type == "Conv"]
    # Tile graphs are FP32. Convert logical activation sizes to the modeled transport width.
    return {
        "onnxsim_macs": metrics["macs"],
        "onnxsim_flops": metrics["flops"],
        "onnxsim_memory_access_bytes": metrics["mem_access"],
        "onnxsim_peak_bytes": metrics["memory_footprint"],
        "input_bytes": tensor_bytes[source.name] // 4 * element_bytes,
        "output_bytes": tensor_bytes[output.name] // 4 * element_bytes,
        "intermediate_roundtrip_bytes": 2 * sum(tensor_bytes[name] // 4 for name in conv_inputs[1:]) * element_bytes,
    }


def estimate_onnx_schedules(model, candidates=(None,), **options):
    """Plan directly from a simplified ONNX chain and carry through any annotated model totals."""
    input_shape, layers = conv_chain(model)
    options.setdefault("cost_source", "onnxsim")
    reports = estimate_schedules(input_shape, layers, candidates, **options)
    source = onnxsim_metrics(model)
    if source:
        for report in reports:
            report["source_model_onnxsim"] = source.copy()
    return reports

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
                       element_bytes=1, rates=None, cost_source="tinygrad"):
    """Return per-candidate and per-signature estimates in ranked order.

    None is the full output tile before applying the shared planner's FP16 byte budget.
    element_bytes applies to modeled transport only. Without rates, results remain in input order.
    cost_source selects tinygrad lowering or onnxsim's annotated model metrics.
    """
    if cost_source not in ("tinygrad", "onnxsim"):
        raise ValueError("cost_source must be tinygrad or onnxsim")
    element_bytes = index(element_bytes)
    if element_bytes < 1:
        raise ValueError("element_bytes must be positive")
    layers = tuple(layers)
    reports = []
    cache = {}
    seen = set()
    ops_key = "onnxsim_flops" if cost_source == "onnxsim" else "tinygrad_ops"
    for candidate in candidates:
        schedule = _ConvSchedule(input_shape, layers, tile_shape=candidate,
                                 tile_bytes=tile_bytes, requests=requests, constant_dtypes=(np.float16, np.float32))
        if schedule.tile_shape in seen:
            continue
        seen.add(schedule.tile_shape)
        groups = []
        for (spatial, pads), tiles in schedule.groups.items():
            if (spatial, pads) not in cache:
                if cost_source == "onnxsim":
                    cache[spatial, pads] = _onnxsim_counts(schedule, tiles[0], element_bytes)
                else:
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
                compute = rates.dispatch_seconds + per_tile[ops_key] / rates.ops_per_second
                write = rates.dma_start_seconds + per_tile["output_bytes"] / rates.output_bytes_per_second
                group["stage_seconds_per_tile"] = {"read": read, "compute": compute, "write": write}
                group["serial_seconds"] = len(tiles) * (read + compute + write)
                group["ideal_pipeline_seconds"] = read + compute + write + (len(tiles) - 1) * max(read, compute, write)
                group["pipeline_seconds"] = _pipeline_seconds(len(tiles), schedule.requests, read, compute, write)
            groups.append(group)

        report = {
            "cost_source": cost_source,
            "tile_shape": schedule.tile_shape,
            "tile_bytes_fp16": schedule.tile_bytes,
            "tiles": sum(group["tiles"] for group in groups),
            "metis_submissions": sum(group["metis_submissions"] for group in groups),
            "groups": groups,
            "totals": {key: sum(group["tiles"] * group["per_tile"][key] for group in groups)
                       for key in groups[0]["per_tile"] if key != "onnxsim_peak_bytes"},
        }
        if cost_source == "onnxsim":
            report["onnxsim_peak_bytes"] = max(group["per_tile"]["onnxsim_peak_bytes"] for group in groups)
        if rates is not None:
            for key in ("serial_seconds", "ideal_pipeline_seconds", "pipeline_seconds"):
                report[key] = sum(group[key] for group in groups)
        reports.append(report)
    return reports if rates is None else sorted(reports, key=lambda report: report["pipeline_seconds"])
