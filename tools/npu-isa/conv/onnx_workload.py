"""Read onnxsim's portable graph metadata without loading onnxsim at runtime."""

from collections import Counter, defaultdict
from itertools import accumulate
from math import prod


def _metrics(proto, keys):
    props = {entry.key: entry.value for entry in getattr(proto, "metadata_props", ())}
    result = {}
    for key in keys:
        value = props.get(f"onnxsim.{key}")
        if value is not None:
            # Keep symbolic expressions and fractional values intact. Never evaluate metadata.
            result[key] = int(value) if value.isascii() and value.isdecimal() else value
    return result


_ARENA_KEYS = (
    "memory_plan_arena_bytes", "memory_plan_naive_bytes", "memory_plan_compression_ratio",
    "memory_plan_unplanned_count", "memory_plan_unplanned", "memory_plan_subgraph_reserved_bytes",
)


def describe_workload(model):
    """Describe the top-level graph, including any attached onnxsim annotations."""
    from onnx import TensorProto

    graph = model.graph
    totals = _metrics(model, ("macs", "flops", "mem_access", "memory_footprint", "compute_density", "model_size"))
    totals["initializer_count"] = len(graph.initializer)
    totals["operator_counts"] = dict(Counter(node.op_type for node in graph.node))

    producers, consumers, nodes = {}, defaultdict(list), []
    for i, node in enumerate(graph.node):
        inputs = [name for name in node.input if name]
        outputs = [name for name in node.output if name]
        for name in dict.fromkeys(inputs):
            consumers[name].append(i)
        for name in outputs:
            producers[name] = i
        nodes.append({
            "index": i, "name": node.name, "operator": node.op_type, "domain": node.domain,
            "inputs": inputs, "outputs": outputs, **_metrics(node, ("macs", "flops", "mem_access")),
        })

    values = {name: {} for name in dict.fromkeys((*consumers, *producers))}
    for info in (*graph.value_info, *graph.input, *graph.output):
        record = values.setdefault(info.name, {})
        if info.type.HasField("tensor_type"):
            tensor = info.type.tensor_type
            record["dtype"] = TensorProto.DataType.Name(tensor.elem_type)
            if tensor.HasField("shape"):
                record["shape"] = [dim.dim_value if dim.HasField("dim_value") else dim.dim_param or None
                                   for dim in tensor.shape.dim]
        record.update(_metrics(info, ("bytes", "mem_offset", "mem_size")))
    for tensor in graph.initializer:
        record = values.setdefault(tensor.name, {})
        record.update(dtype=TensorProto.DataType.Name(tensor.data_type), shape=list(tensor.dims),
                      **_metrics(tensor, ("bytes",)))
        # Some ONNX versions cannot attach metadata to TensorProto. These are
        # the initializer types used by the current schedulers.
        width = {"FLOAT": 4, "FLOAT16": 2}.get(record["dtype"])
        if width is not None and "bytes" not in record:
            record["bytes"] = prod(tensor.dims) * width
            record["bytes_source"] = "initializer_shape"

    inputs = {value.name for value in graph.input}
    outputs = {value.name for value in graph.output}
    constants = {value.name for value in graph.initializer}
    for name, record in values.items():
        uses = consumers[name]
        record.update(
            input=name in inputs, output=name in outputs, initializer=name in constants,
            producer=producers.get(name), consumers=uses,
            last_use=len(nodes) if name in outputs else (uses[-1] if uses else None),
        )

    # A value crosses every cut after its producer and before its last consumer.
    # Inputs and initializers are supplied independently of the producing segment.
    byte_delta = [0] * (len(nodes) + 1)
    unknown_delta = [0] * (len(nodes) + 1)
    for record in values.values():
        producer = record["producer"]
        last = record["consumers"][-1] if record["consumers"] else None
        if producer is None or last is None or last <= producer:
            continue
        size = record.get("bytes")
        delta, amount = (byte_delta, size) if isinstance(size, int) else (unknown_delta, 1)
        delta[producer] += amount
        delta[last] -= amount
    cuts = [
        {"after_node": i, "known_bytes": size, "unknown_values": unknown}
        for i, size, unknown in zip(range(len(nodes) - 1), accumulate(byte_delta), accumulate(unknown_delta))
    ]

    report = {"model": totals, "nodes": nodes, "tensors": values, "split_boundaries": cuts}
    arena = _metrics(model, _ARENA_KEYS)
    if arena:
        report["activation_arena"] = arena
    return report


def annotate_workload(model, *, memory_plan=False):
    """Generate portable annotations for this exact graph, then describe them."""
    from onnxsim.model_info import annotate_metadata

    if memory_plan:
        from onnxsim.memory_planning import annotate_memory_plan

        model = annotate_memory_plan(model)
    return describe_workload(annotate_metadata(model))
