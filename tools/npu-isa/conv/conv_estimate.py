"""Estimate NPU convolution tile schedules with tinygrad or onnxsim."""

from copy import deepcopy
from dataclasses import dataclass
from math import isfinite, prod
from operator import index

import numpy as np

from conv_metis import dma_delay
from conv_onnx import conv_chain, onnxsim_metrics, tile_model
from conv_schedule import _ConvSchedule
from onnx_operator_schedule import OPERATORS, OnnxOperatorPlan
from onnx_workload import annotate_workload, describe_workload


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



def _model_counts(workload):
    metrics = workload["model"]
    return {
        "onnxsim_macs": metrics["macs"],
        "onnxsim_flops": metrics["flops"],
        "onnxsim_memory_access_bytes": metrics["mem_access"],
        "onnxsim_peak_bytes": metrics["memory_footprint"],
    }


def _onnxsim_counts(schedule, tile, element_bytes, memory_plan):
    model = tile_model(schedule.layers, schedule.input_shape[0], schedule.output_shape[0], tile)
    workload = annotate_workload(model, memory_plan=memory_plan)
    tensors = workload["tensors"]
    source, = model.graph.input
    output, = model.graph.output
    conv_inputs = [node.input[0] for node in model.graph.node if node.op_type == "Conv"]
    # Tile graphs are FP32. Convert logical activation sizes to the modeled transport width.
    counts = {
        **_model_counts(workload),
        "input_bytes": tensors[source.name]["bytes"] // 4 * element_bytes,
        "output_bytes": tensors[output.name]["bytes"] // 4 * element_bytes,
        "intermediate_roundtrip_bytes": (
            2 * sum(tensors[name]["bytes"] // 4 for name in conv_inputs[1:]) * element_bytes
        ),
    }
    return counts, workload


def estimate_onnx_schedules(model, candidates=(None,), **options):
    """Plan a simplified convolution chain or a single ONNX matrix operator."""
    options.setdefault("cost_source", "onnxsim")
    if len(model.graph.node) == 1 and model.graph.node[0].op_type in OPERATORS:
        reports = _estimate_operator_schedules(model, candidates, **options)
    else:
        input_shape, layers = conv_chain(model)
        reports = estimate_schedules(input_shape, layers, candidates, **options)
    source = onnxsim_metrics(model)
    workload = describe_workload(model)
    for report in reports:
        report["source_model_workload"] = deepcopy(workload)
        if source:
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


def _tile_timing(counts, tiles, requests, rates, ops_key):
    read = rates.dma_start_seconds + counts["input_bytes"] / rates.input_bytes_per_second
    compute = rates.dispatch_seconds + counts[ops_key] / rates.ops_per_second
    write = rates.dma_start_seconds + counts["output_bytes"] / rates.output_bytes_per_second
    return {
        "stage_seconds_per_tile": {"read": read, "compute": compute, "write": write},
        "serial_seconds": tiles * (read + compute + write),
        "ideal_pipeline_seconds": read + compute + write + (tiles - 1) * max(read, compute, write),
        "pipeline_seconds": _pipeline_seconds(tiles, requests, read, compute, write),
    }


def _estimate_operator_schedules(model, candidates, *, tile_bytes=None, requests=2, element_bytes=1,
                                 rates=None, cost_source="onnxsim", memory_plan=False):
    import onnx

    if cost_source != "onnxsim":
        raise ValueError("matrix operators require the onnxsim cost source")
    requests, element_bytes = index(requests), index(element_bytes)
    if min(requests, element_bytes) < 1:
        raise ValueError("requests and element_bytes must be positive")
    plan = OnnxOperatorPlan(model)
    seen, cache, reports = set(), {}, []
    for candidate in candidates:
        tile_shape, tiles_by_graph = plan.tiles(candidate)
        if tile_shape in seen:
            continue
        seen.add(tile_shape)
        groups = []
        for key, tiles in tiles_by_graph.items():
            if key not in cache:
                model_tile = onnx.load_model_from_string(key)
                workload = annotate_workload(model_tile, memory_plan=memory_plan)
                tensors = workload["tensors"]
                cache[key] = ({
                    **_model_counts(workload),
                    "input_bytes": element_bytes * sum(t["bytes"] for t in tensors.values() if t["input"])
                    // plan.dtype.itemsize,
                    "output_bytes": element_bytes * sum(t["bytes"] for t in tensors.values() if t["output"])
                    // plan.dtype.itemsize,
                    "constant_bytes": sum(t["bytes"] for t in tensors.values() if t["initializer"]),
                }, workload)
            per_tile, workload = cache[key]
            group = {"tiles": len(tiles), "per_tile": per_tile.copy(), "workload": deepcopy(workload)}
            if rates is not None:
                group.update(_tile_timing(per_tile, len(tiles), requests, rates, "onnxsim_flops"))
            groups.append(group)
        peak = max(group["per_tile"]["onnxsim_peak_bytes"] for group in groups)
        if tile_bytes is not None and peak > tile_bytes:
            continue
        report = {
            "operator": plan.op, "cost_source": cost_source, "tile_shape": tile_shape,
            "tiles": sum(group["tiles"] for group in groups), "groups": groups,
            "onnxsim_peak_bytes": peak,
            "totals": {key: sum(group["tiles"] * group["per_tile"][key] for group in groups)
                       for key in groups[0]["per_tile"] if key not in ("onnxsim_peak_bytes", "constant_bytes")},
        }
        if rates is not None:
            for key in ("serial_seconds", "ideal_pipeline_seconds", "pipeline_seconds"):
                report[key] = sum(group[key] for group in groups)
        reports.append(report)
    return reports if rates is None else sorted(reports, key=lambda report: report["pipeline_seconds"])


def estimate_schedules(input_shape, layers, candidates=(None,), *, tile_bytes=None, requests=2,
                       element_bytes=1, rates=None, cost_source="tinygrad", memory_plan=False):
    """Return per-candidate and per-signature estimates in ranked order.

    None is the full output tile before applying the shared planner's FP16 byte budget.
    element_bytes applies to modeled transport only. Without rates, results remain in input order.
    cost_source selects tinygrad lowering or onnxsim's annotated model metrics.
    memory_plan generates activation arena metadata for the onnxsim tile graphs.
    """
    if cost_source not in ("tinygrad", "onnxsim"):
        raise ValueError("cost_source must be tinygrad or onnxsim")
    if memory_plan and cost_source != "onnxsim":
        raise ValueError("memory_plan requires the onnxsim cost source")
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
                    cache[spatial, pads] = _onnxsim_counts(schedule, tiles[0], element_bytes, memory_plan)
                else:
                    cache[spatial, pads] = _tinygrad_counts(
                        (schedule.input_shape[0], *spatial), layers, pads, element_bytes), None
            per_tile, workload = cache[spatial, pads]
            top, left, bottom, right = tiles[0].output
            group = {
                "input_spatial": spatial,
                "output_spatial": (bottom - top, right - left),
                "padding": pads,
                "tiles": len(tiles),
                "metis_submissions": len(tiles) + dma_delay(len(tiles), schedule.requests > 1),
                "per_tile": per_tile.copy(),
            }
            if workload is not None:
                group["workload"] = deepcopy(workload)
            if rates is not None:
                group.update(_tile_timing(per_tile, len(tiles), schedule.requests, rates, ops_key))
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
