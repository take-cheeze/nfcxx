"""The UOp graph as nfcuop::graph_json writes it (lib/uop/nfcuop_cgen.hpp), as Python objects.

Every node appears once, sources first. A Const's value is exact: an int, or a float parsed from C's %a text.
"""
import json

DTYPES = ("bool", "int32", "int64", "float32", "float64")
MOVEMENT = ("RESHAPE", "PERMUTE", "EXPAND", "SHRINK", "PAD", "FLIP")
REDUCE = ("REDUCE_SUM", "REDUCE_MAX")


class Node:
    __slots__ = ("index", "op", "dtype", "shape", "arg", "src", "name", "value")

    def __init__(self, index, op, dtype, shape, arg, src, name=None, value=None):
        self.index, self.op, self.dtype, self.shape, self.arg, self.src = index, op, dtype, shape, arg, src
        self.name, self.value = name, value

    def __repr__(self):
        return f"Node({self.index} {self.op} {self.dtype} {self.shape})"

    @property
    def is_float(self):
        return self.dtype in ("float32", "float64")


def numel(shape):
    n = 1
    for d in shape:
        n *= d
    return n


def parse_value(dtype, text):
    if dtype in ("float32", "float64"):
        if text in ("inf", "-inf", "nan"):
            return float(text)
        return float.fromhex(text)
    return int(text)


class Graph:
    def __init__(self, nodes, roots, inputs):
        self.nodes, self.roots, self.inputs = nodes, roots, inputs

    @staticmethod
    def load(stream):
        doc = json.load(stream)
        if doc.get("version") != 1:
            raise ValueError("uopgen: graph version %r, expected 1" % doc.get("version"))
        nodes = []
        for k, d in enumerate(doc["nodes"]):
            if d["dtype"] not in DTYPES:
                raise ValueError("uopgen: unknown dtype " + d["dtype"])
            n = Node(k, d["op"], d["dtype"], list(d["shape"]), list(d["arg"]), [nodes[s] for s in d["src"]], d.get("name"))
            if n.op == "CONST":
                n.value = parse_value(n.dtype, d["value"])
            nodes.append(n)
        return Graph(nodes, [nodes[r] for r in doc["roots"]], list(doc["inputs"]))
