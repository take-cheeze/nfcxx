"""Generate an AX650 linear layer (``y = x @ w``, constant ``w``) with no template.

``build_model(w, s_x, zp_x, s_y, zp_y)`` returns the compiled model of
``MatMul(x [1, k], w [k, n])`` from the weights and the calibration alone: the
five engine queues, ``npu_params``, the MCode blob and the model wrapper are
all computed. No Pulsar2 build of the shape (or of any shape) is read.
``linear_emit.py`` needs one native build per shape for the queues; this
module replaces that for the shapes below
(``docs/notes/axera-linear-templateless.md``).

Range (``ValueError`` outside it)
---------------------------------

* ``577 <= k <= 1120``: one input segment of the ``wide`` weight layout
  (``linear_emit.wide_layout``). Smaller ``k`` uses other layouts, larger
  ``k`` several input segments; neither is generated.
* any ``n >= 1`` whose weights fit the weight region at once (below the
  scratch window at ``0x2f7000``, about 3.1 MB: ``n <= 2848`` at ``k = 1024``).
  A larger layer reuses the region while it runs, with waits between the
  engines; not generated.
* 8-bit weights, one row, NPU1 (what the native builds below are).

How a queue is written
----------------------

A queue is a list of register records. Registers come in blocks ("units"); a
unit's registers are written in a fixed order and the unit ends with a write
to the engine's strobe register (``STROBE``). Inside a unit a register is
written only when its value differs from what the queue last wrote to it;
``a8`` records (a slot number: an IO tensor, ``npu_params`` or the weight
region) are always written. A job is a few units, ``a3``, a strobe write with
the launch code, ``a9``. ``a2`` records signal and wait between engines, ``a4``
is a delay. In 172 native builds (k from 64 to 3072) this description has no
exception (no repeated value, no order conflict).

The layer
---------

The outputs are cut into chunks of 32. A chunk is ``G`` bytes of
``npu_params`` (16 weight rows, then a 256-byte requantization block).

* Copy engines (queues 4 and 3) load the chunks from ``npu_params`` into the
  weight region. With an even chunk count engine 4 takes the first half and
  engine 3 the second; with an odd count they alternate, engine 4 first.
* Matrix engine 1 computes the chunks of copy engine 4, matrix engine 0 those
  of copy engine 3. Per chunk: load its requantization block, load its weight
  rows, compute 32 outputs. The compute of a chunk is launched together with
  the weight load of the next one.
* The main engine (queue 2) runs PARAM, QUANT (x to 8 bits), PARAM, DEQUANT.
* Buffers of at most 1024 bytes live in the scratch window; a larger ``x`` or
  ``y`` is placed in the weight region (``x`` first, ``y`` after chunk 0).
* ``k`` is rounded up to a multiple of 32 for the matrix engines; padded
  inputs and outputs have zero weights.

Derived and fitted
------------------

Everything was read off native Pulsar2 7.0-lite builds (AX650, NPU1, MinMax),
by comparing builds; nothing comes from Pulsar2's code. The rules were
written from 65 builds (``k`` and ``n`` multiples of 64) and corrected on
three held-out rounds (15, 14 and 11 new shapes: 6, 9 and 8 equal before
any correction); a fourth round of 7 new shapes was equal as generated. Of
the 121 native builds in range, 120 are reproduced and one is refused (1024 x
3072 does not fit the weight region)
(``tools/axera/tests/test_axera_linear_gen.py``): every record of every queue,
``npu_params`` and the model wrapper; 35 files are byte-identical (the others
differ in LZ77 choices of the compressed queues, which decode to the same
records, and in the order of queue 0's slot table, which varies between
native builds of one model).

Marked ``FITTED`` in the code, with what they were fitted on:

* the two ``a4`` delays (``4 * rows - 55`` and ``4 * rows - 19``), from 9
  to 16 weight-row blocks;
* which chunks each copy engine takes for an odd count;
* the constants of each unit that no build varies (most of the registers).

Six generated layers of shapes Pulsar2 never built were run on an AX8850
(``linear_gen.py device``): the outputs are within 0.9% to 1.3% rms of the
float product, at an output step of 1.9% to 3.2% of the output's rms.
"""

from __future__ import annotations

import base64
import json
import os
import sys

import numpy as np
import onnx
from onnx import TensorProto, helper

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

import graph_stitch as gs
import linear_emit as le
import short_unit_codec as suc

A1, A2, A3, A4, A7, A8, A9 = 0xA1, 0xA2, 0xA3, 0xA4, 0xA7, 0xA8, 0xA9
#: the strobe register of each engine queue (matrix 0, matrix 1, main, copy 3, copy 4)
STROBE = {0: 0x220, 1: 0x220, 2: 0x150, 3: 0x4B0, 4: 0x150}
SCRATCH = 0x2F7000  # scratch window; the weight region lies below it
K_MIN, K_MAX = 577, 1120
LAUNCH = 0x1000000


def r32(v: int) -> int:
    return -(-v // 32) * 32


def sig(engine: int, k: int) -> int:
    return gs.sync_signal(engine, k)


def wait(engine: int, k: int) -> int:
    return gs.sync_wait(engine, k)


def _zero(first: int, last: int) -> dict[int, int]:
    return dict.fromkeys(range(first, last + 1, 16), 0)


def _fill(first: int, last: int, v: int) -> dict[int, int]:
    return dict.fromkeys(range(first, last + 1, 16), v)


class Queue:
    """One engine queue: records ``(verb, 0, register, value)``."""

    def __init__(self, engine: int):
        self.engine, self.state, self.out = engine, {}, []

    def raw(self, verb: int, reg: int = 0, val: int = 0) -> None:
        self.out.append((verb, 0, reg, val & 0xFFFFFFFF))

    def write(self, reg: int, val: int, a8: bool = False) -> None:
        val &= 0xFFFFFFFF
        if a8 or self.state.get(reg) != val:
            self.out.append((A8 if a8 else A1, 0, reg, val))
        self.state[reg] = val

    def unit(self, strobe: int, vals=None, a8=(), before=None) -> None:
        """Write ``vals`` (in their order; unchanged values are left out, ``a8``
        registers never) and the strobe. ``before = (reg, record)`` puts a
        record in front of one register."""
        for reg, val in (vals or {}).items():
            if before and reg == before[0]:
                self.raw(*before[1])
            self.write(reg, val, reg in a8)
        self.out.append((A1, 0, STROBE[self.engine], strobe))

    def launch(self, code: int = LAUNCH) -> None:
        self.raw(A3)
        self.out.append((A1, 0, STROBE[self.engine], code))
        self.raw(A9)

    def pad(self) -> list[tuple]:
        while len(self.out) % 4:
            self.raw(0)
        return self.out


class Plan:
    """Chunks and buffers of the ``k x n`` layer."""

    def __init__(self, k: int, n: int):
        if not K_MIN <= k <= K_MAX:
            raise ValueError(
                f"linear layer {k}x{n}: only {K_MIN} <= k <= {K_MAX} is generated "
                "(one input segment of the wide layout)"
            )
        if n < 1:
            raise ValueError(f"linear layer {k}x{n}: no outputs")
        self.k, self.n = k, n
        self.K = r32(k)  # the matrix engines work on k rounded up to 32
        _, _, self.G = le.wide_layout(self.K)
        self.C = -(-n // 32)
        # chunks per copy engine; matrix engine 1 pairs with 4, 0 with 3
        self.J = {4: -(-self.C // 2), 3: self.C // 2}
        scratch = SCRATCH
        self.param_x, scratch = scratch, scratch + 32
        off = 0
        if k > 1024:
            self.x, off = off, off + r32(k)
        else:
            self.x, scratch = scratch, scratch + r32(k)
        # weight region: bump allocation in load order
        order = [(4, 0)]
        for i in range(self.J[4]):
            if i < self.J[3]:
                order.append((3, i))
            if i + 1 < self.J[4]:
                order.append((4, i + 1))
        self.dst = {}
        for j, key in enumerate(order):
            self.dst[key], off = off, off + self.G
            if j == 0:
                if n > 1024:
                    self.y, off = off, off + r32(n)
                else:
                    self.y, scratch = scratch, scratch + r32(n)
        self.param_y = scratch
        if off > SCRATCH:
            raise ValueError(
                f"linear layer {k}x{n}: the weights do not fit the weight region at "
                f"once ({off} > {SCRATCH} bytes); the reuse of the region is not generated"
            )

    def chunk(self, copy_engine: int, i: int) -> int:
        """The chunk that a copy engine loads ``i``-th. FITTED for an odd
        count (n = 96, 160; held out: 224, 352, 608 and others)."""
        if self.C % 2:
            return 2 * i + (copy_engine == 3)
        return i if copy_engine == 4 else self.J[4] + i

    def final(self, engine: int) -> int:
        """The last signal of a copy engine (1 when it has no job)."""
        return self.J[engine] + 1 if self.J[engine] else 1


def copy_queue(e: int, p: Plan) -> list[tuple]:
    q = Queue(e)
    q.raw(A7, 0xA00, 0)
    if not p.J[e]:
        q.raw(A2, 0, sig(e, 1))
        return q.pad()
    for i in range(p.J[e]):
        src, dst, ln = p.chunk(e, i) * p.G, p.dst[(e, i)], p.G - 1
        if e == 4:
            q.unit(
                0x100,
                {0x440: 0, 0x210: 0x1003FD00, 0x220: ln, 0x230: 5, 0x240: src}
                | _zero(0x250, 0x2C0)
                | {0x2D0: 0x1E00},
                a8=(0x230,),
            )
            q.unit(0x1, _zero(0x450, 0x4C0))
            q.unit(
                0x100000,
                {0x330: ln, 0x340: 0, 0x350: dst} | _zero(0x360, 0x3E0),
                a8=(0x340,),
            )
            q.write(0x160, 0x100101)
        else:
            q.unit(
                0x100,
                {0x4D0: 4, 0x150: 0x10000000, 0x160: ln, 0x170: 5, 0x180: src}
                | _zero(0x190, 0x200)
                | {0x210: 0x1E00, 0x6B0: 0},
                a8=(0x170,),
            )
            q.unit(0x1)
            q.unit(
                0x100000,
                {0x390: ln, 0x3A0: 0, 0x3B0: dst} | _zero(0x3C0, 0x440),
                a8=(0x3A0,),
            )
            q.write(0x4C0, 0x100101)
        q.launch()
        q.raw(A2, 0, sig(e, i + 1))
    q.raw(A2, 0, sig(e, p.J[e] + 1))
    return q.pad()


def matrix_queue(e: int, p: Plan, zp_x: int, slot_table=None) -> list[tuple]:
    """Matrix engine ``e``. ``slot_table``: the order of queue 0's four final
    waits (per-build noise in native builds; any order is accepted)."""
    k, n, G = p.K, p.n, p.G
    c = 3 if e == 0 else 4
    q = Queue(e)
    q.raw(A7, 0xA00, 0)

    def tail():
        if e == 0:
            waits = [wait(1, 2), wait(2, 2), wait(3, p.final(3)), wait(4, p.final(4))]
            if slot_table is not None:
                if sorted(slot_table) != sorted(waits):
                    raise ValueError("slot_table is not this layer's four final waits")
                waits = list(slot_table)
            for w in waits:
                q.raw(A2, 0, w)
            q.raw(A2, 0, gs.SYNC_END)
        return q.pad()

    if not p.J[c]:
        q.raw(A2, 0, sig(e, 1))
        return tail()
    rows = -(-k // 72)  # 72-input (36-pair) blocks of a weight row
    full = (k % 72) // 36 if k % 72 else 2  # whole 36-input blocks in the last one
    # FITTED (rows 9..16): delays before the weight load of chunk 1 and of later chunks
    d1, d2 = 4 * rows - 55, 4 * rows - 19
    for i in range(p.J[c]):
        dst, chunk = p.dst[(c, i)], p.chunk(c, i)
        q.raw(A2, 0, wait(c, i + 1))
        # the chunk's requantization block (its last 256 bytes)
        q.unit(
            0x10000,
            {0x240: 0xFF, 0x250: 0, 0x260: dst + G - 256} | _zero(0x270, 0x2F0),
            a8=(0x250,),
        )
        q.unit(0x2, {0x350: 0x100 | (rows - 1), 0x360: 0, 0x370: 0x40018})
        q.write(0x230, 0x10002)
        q.launch(0x2000000)
        if i == 0:
            q.raw(A2, 0, wait(c, 1))
        d = d1 if i == 1 else d2 if i > 1 else 0
        if d > 0:
            q.raw(A4, 0, d)
        # the chunk's weight rows
        q.unit(
            0x10000,
            {0x240: G - 257, 0x250: 0, 0x260: dst} | _zero(0x270, 0x2F0),
            a8=(0x250,),
        )
        q.unit(0x2, {0x350: 0x10 | (rows - 1), 0x360: 0, 0x370: 0x4005B})
        if i > 0:
            q.write(0x230, 0x11FF03)
            q.launch(0x3000000)  # this load and the compute staged before it
        else:
            q.launch(0x2000000)
            q.raw(A2, 0, wait(2, 1))
        # stage the compute of this chunk
        q.unit(0x4, {0x390: 0x4F185 | (rows + 31) << 19})
        q.unit(
            0x8000,
            {0xCC0: 0x1FF00, 0xCD0: k - 1, 0xCE0: 0, 0xCF0: p.x} | _zero(0xD00, 0xD80),
            a8=(0xCE0,),
        )
        q.unit(
            0x1,
            {
                0x380: 2 * rows - 1,
                0x3A0: 0x11000000,
                0x3B0: (rows + 271) << 17 | (rows - 1) << 12,
                0x3C0: 0x1000000,
                0x3D0: zp_x,
                0x3E0: 8,
                0x3F0: 0,
                0x400: (k // 32 - 1) * 0x10001,
                0x410: 0x200000,
                0x420: (2 * full + 1) << 24 | (rows - 1) << 12,
                0x430: (k // 4) * 0x100001,
                0x440: (1 << k % 36) - 1,
                0x470: 0,
                0x480: 0x80,
                0x4D0: 0x76543210,
            },
        )
        q.unit(
            0x100000,
            {0x1040: min(32, n - 32 * chunk) - 1, 0x1050: 0, 0x1060: p.y + 32 * chunk}
            | _zero(0x1070, 0x10F0),
            a8=(0x1050,),
        )
    q.write(0x230, 0x108001)
    q.launch(0x1000000)
    q.raw(A2, 0, sig(e, 1))
    q.raw(A2, 0, sig(e, 2))
    return tail()


def main_queue(p: Plan, lane_x: int, zp_x: int, lane_y: int, zp_y: int) -> list[tuple]:
    """PARAM, QUANT, PARAM, DEQUANT. ``lane_x`` and ``lane_y`` are the bits of
    ``float32(1 / s_x)`` and ``float32(s_y)``."""
    k, n = p.k, p.n
    q = Queue(2)
    q.raw(A7, 0xA00, 0)

    def param(slot: int, off: int, dst: int) -> None:
        q.unit(
            0x600,
            {0x280: 0x100, 0x3B0: 0x1001FC80, 0x3C0: 3, 0x3D0: slot}
            | _zero(0x3E0, 0x460)
            | {0x470: 0x1E00, 0x9C0: 0x6C0000, 0x4D0: 0x1403FC80, 0x4E0: 3}
            | {0x4F0: 5, 0x500: off}
            | _zero(0x510, 0x580)
            | {0x590: 0x1E00, 0xA50: 0, 0xA40: 7},
            a8=(0x3D0, 0x4F0),
        )
        q.unit(
            0x1,
            {0xB70: 0, 0xC00: 0x14, 0xC10: 0x8100, 0xC20: 0, 0x1B80: 0, 0x1BE0: 0x64}
            | {0x1FE0: 0x1E000001, 0x1FF0: 0}
            | _zero(0x20B0, 0x20E0)
            | {0xDF0: 0, 0x1BF0: 0xCC000000, 0x1C00: 0}
            | _fill(0x1C10, 0x1C80, 0xFFFF0000)
            | {0x1C90: 0, 0x1CA0: 0xCC000000, 0x1CB0: 0}
            | _fill(0x1CC0, 0x1D30, 0xFFFF0000)
            | {0x1D40: 0, 0x1E80: 3, 0x1E90: 0xC84, 0x1EA0: 0, 0x1EB0: 0}
            | {0x1EC0: 0xFFFFFFFF, 0x1ED0: 0x40000}
            | _zero(0x1EE0, 0x1F20)
            | {0x1F30: 0x7820},
        )
        q.unit(
            0x100000,
            {0x710: 3, 0x720: 0, 0x730: dst} | _zero(0x740, 0x7C0),
            a8=(0x720,),
        )
        q.write(0x160, 0x100601)
        q.launch()

    def core(lanes, a60, a70, zp_out, zp_in, b50, width):
        return (
            {0xC00: 0, 0xC10: 0x480, 0x1BE0: 0, 0x1FE0: 0, 0xDF0: 0x145000, 0xE30: 4}
            | {0xE40: 0x4000000, 0xE50: 0, 0xE60: 0, 0x1A60: a60, 0x1A70: a70}
            | {0x1A80: 0, 0x1A90: zp_in}
            | _zero(0x1AA0, 0x1B00)
            | {0x1B10: zp_out}
            | _zero(0x1B20, 0x1B40)
            | {0x1B50: b50, 0x1B60: width - 1}
            | _fill(0xF50, 0xFC0, lanes)
        )

    def a7(buffer: int):
        return (A7, 0x100, 0x17C00 | (buffer - SCRATCH) // 0x20)

    off = gs.param_offset(2, p.C * p.G, 0)
    param(gs.slot_param(0), off, p.param_x)
    # QUANT: the graph input x (float32) to 8 bits
    q.unit(
        0x100,
        {0x280: 0x80, 0x290: 0x1003FD00, 0x2A0: 4 * k - 1, 0x2B0: 1, 0x2C0: 0x10}
        | _zero(0x2D0, 0x340)
        | {0x350: 0x1E00, 0x930: 0},
        a8=(0x2B0, 0x2C0),
        before=(0x2C0, a7(p.param_x)),
    )
    q.unit(0x1, core(lane_x, 0xA, 7 if k % 8 == 0 else k - 1, zp_x, 0, 2, k))
    q.unit(
        0x100000,
        {0x710: k - 1, 0x720: 0, 0x730: p.x} | _zero(0x740, 0x7C0),
        a8=(0x720,),
    )
    q.write(0x160, 0x100101)
    q.launch()
    q.raw(A2, 0, sig(2, 1))
    param(gs.slot_param(1), off + 4, p.param_y)
    waits = [wait(1, 1), wait(4, p.J[4])]
    if p.J[3]:
        waits = [wait(0, 1), wait(1, 1), wait(3, p.J[3]), wait(4, p.J[4])]
    for w in waits:
        q.raw(A2, 0, w)
    # DEQUANT: 8 bits to the graph output y (float32)
    q.unit(
        0x100,
        {0x280: 0x80, 0x290: 0x3FD00, 0x2A0: n - 1, 0x2B0: 0, 0x2C0: p.y}
        | _zero(0x2D0, 0x340)
        | {0x350: 0, 0x930: 0},
        a8=(0x2B0,),
    )
    q.unit(0x1, core(lane_y, 2, 0x1F if n % 32 == 0 else n - 1, 0, zp_y, 0xA, n))
    q.unit(
        0x100000,
        {0x710: 4 * n - 1, 0x720: 3, 0x730: 0x10}
        | _zero(0x740, 0x7B0)
        | {0x7C0: 0x600},
        a8=(0x720, 0x730),
        before=(0x730, a7(p.param_y)),
    )
    q.write(0x160, 0x100101)
    q.launch()
    q.raw(A2, 0, sig(2, 2))
    return q.pad()


def queues(k, n, lane_x, zp_x, lane_y, zp_y, slot_table=None) -> list[list[tuple]]:
    """The five engine queues of the ``k x n`` layer, as record tuples."""
    p = Plan(k, n)
    return [
        matrix_queue(0, p, zp_x, slot_table),
        matrix_queue(1, p, zp_x),
        main_queue(p, lane_x, zp_x, lane_y, zp_y),
        copy_queue(3, p),
        copy_queue(4, p),
    ]


def segment_bytes(recs) -> bytes:
    return b"".join(
        bytes([v, x, r & 0xFF, r >> 8]) + val.to_bytes(4, "little")
        for v, x, r, val in recs
    )


def params(w: np.ndarray, s_x: float, zp_x: int, s_y: float, zp_y: int) -> bytes:
    """``npu_params``: the weight table (inputs and outputs padded to
    multiples of 32 with zero weights: code 128, requantization bias and
    multiplier 0 for a padded output), then 20 zero bytes per IO tensor."""
    codes, s_w = le.weight_codes(w)
    bias, m = le._requant_f64(codes, s_w, s_x, zp_x, s_y, zp_y)
    n, k = codes.shape
    codes = np.pad(codes, ((0, r32(n) - n), (0, r32(k) - k)), constant_values=128)
    bias, m = np.pad(bias, (0, r32(n) - n)), np.pad(m, (0, r32(n) - n))
    return le._wide_table(codes, bias, m).tobytes() + bytes(2 * le.IO_BYTES)


NEU = "subgraph_npu_0_b1_neu"
# metadata ``extra_data`` after the IO names: the subgraph and its const key
_EXTRA_TAIL = (
    b"\x12\x011\x1aA\n\x0esubgraph_npu_0R/\n\x15" + NEU.encode() + b"\x10\x01\x1a\x14"
    b'\n\x06params\x1a\nnpu_params"\x00'
)


def build_model(
    w: np.ndarray,
    s_x: float,
    zp_x: int,
    s_y: float,
    zp_y: int,
    x: str = "x",
    y: str = "y",
    slot_table=None,
) -> onnx.ModelProto:
    """The compiled model of ``y = x @ w`` for float weights ``w [in, out]``
    and the affine 8-bit quantization of ``x`` and ``y``."""
    w = np.asarray(w, np.float32)
    if w.ndim != 2:
        raise ValueError(f"expected weights [in, out], got {w.shape}")
    k, n = w.shape
    zp_x, zp_y = int(zp_x), int(zp_y)
    if not (0 <= zp_x <= 255 and 0 <= zp_y <= 255):
        raise ValueError(f"zero points x={zp_x}, y={zp_y}: both must be in 0..255")
    if not (s_x > 0 and s_y > 0):
        raise ValueError(f"scales must be positive: x={s_x}, y={s_y}")
    lane_x = gs._f32bits(1 / np.float32(s_x))
    lane_y = gs._f32bits(s_y)
    segs = [
        segment_bytes(r) for r in queues(k, n, lane_x, zp_x, lane_y, zp_y, slot_table)
    ]
    par = params(w, s_x, zp_x, s_y, zp_y)
    ins, outs, syms = gs.io_tables([(x, 4 * k)], [(y, 4 * n)], len(par))
    comp = gs.compress_shape([gs.records(r) for r in segs])
    blob = gs.build_blob(
        {
            "x1": 1,
            "x2": 2,
            "inputs": ins,
            "outputs": outs,
            "n_extra": 0,
            "name": "subgraph_npu_0_b1",
            "json": "{}",
            "kinds": [0, 0, 2, 1, 4],
            "comp": comp,
            "streams": [suc.encode(r) if c else r for r, c in zip(segs, comp)],
            "g0": 3141632,
            "g1": 4096,
            "syms": syms,
        }
    )
    if suc.decode_segments(blob) != segs:
        raise ValueError("the MCode blob does not decode to its queues")
    info = {
        "name": "subgraph_npu_0",
        "dotneus": [
            {
                "neu_key": NEU,
                "batch": 1,
                "extra_inputs": [{"name": "params", "const_data_key": "npu_params"}],
            }
        ],
    }
    node = helper.make_node(
        "neu mode",
        [x],
        [y],
        name="subgraph_npu_0",
        neu_name="subgraph_npu_0",
        npu_graph_info=json.dumps(info),
        outputs_info=json.dumps({y: ["FP32", [1, n]]}),
        version=1,
    )

    def u8(name: str, data: bytes) -> TensorProto:
        t = TensorProto()
        t.dims.append(len(data))
        t.data_type = TensorProto.UINT8
        t.name = name
        t.raw_data = data
        return t

    vi = helper.make_tensor_value_info
    g = helper.make_graph(
        [node],
        "ax-model",
        [vi(x, TensorProto.FLOAT, [1, k])],
        [vi(y, TensorProto.FLOAT, [1, n])],
        [u8("npu_params", par), u8("npu_dyn_params", b""), u8(NEU, blob)],
    )
    g.value_info.extend(
        [
            vi("npu_params", TensorProto.UINT8, [len(par)]),
            vi("npu_dyn_params", TensorProto.UINT8, [0]),
            vi(x, TensorProto.FLOAT, [1, k]),
            vi(NEU, TensorProto.UINT8, [len(blob)]),
            vi(y, TensorProto.FLOAT, [1, n]),
        ]
    )
    m = helper.make_model(
        g, producer_name="Pulsar2", opset_imports=[helper.make_opsetid("", 18)]
    )
    m.ir_version = 10
    m.doc_string = "Pulsar2 Version:  7.0\nPulsar2 Commit: 6b1bcdf8"

    def entry(name: str) -> bytes:
        b = name.encode()
        return b"\x0a" + gs._varint(len(b) + 2) + b"\x0a" + gs._varint(len(b)) + b

    meta = m.metadata_props.add()
    meta.key = "extra_data"
    meta.value = base64.b64encode(entry(x) + entry(y) + _EXTRA_TAIL).decode()
    return m


def minmax(a: np.ndarray) -> tuple[float, int]:
    """Scale and zero point of the 8-bit grid over ``[min(a, 0), max(a, 0)]``."""
    lo, hi = min(float(np.min(a)), 0.0), max(float(np.max(a)), 0.0)
    s = (hi - lo) / 255.0
    return s, int(np.clip(round(-lo / s), 0, 255))


def _device(shapes: list[str]) -> int:
    """Run generated layers on the card (``AXCL_LXD_VM``) against the float product."""
    import pulsar2_docker as pd

    out = os.environ.get("AXERA_LINEAR_GEN_OUT", ".")
    for spec in shapes:
        k, n = (int(v) for v in spec.split(","))
        rng = np.random.default_rng(k * 100003 + n)
        w = (rng.standard_normal((k, n)) * 0.05).astype(np.float32)
        xs = rng.uniform(-2, 3, (8, 1, k)).astype(np.float32)
        ys = xs @ w
        (s_x, zp_x), (s_y, zp_y) = minmax(xs), minmax(ys)
        path = os.path.join(out, f"linear_gen_k{k}n{n}.axmodel")
        onnx.save(build_model(w, s_x, zp_x, s_y, zp_y), path)
        errs = []
        for i in range(3):
            r = pd.run_on_device_with_inputs(path, {"x": xs[i].tobytes()})
            if r.error:
                print(spec, "device error:", r.error[-400:])
                return 1
            got = np.frombuffer(r.outputs[0], np.float32)
            ref = ys[i].ravel()
            errs.append(float(np.sqrt(np.mean((got - ref) ** 2) / np.mean(ref**2))))
        step = s_y / float(np.sqrt(np.mean(ys**2)))
        print(
            f"{spec}: rms error against float {' '.join(f'{e:.4f}' for e in errs)}"
            f" (output step {step:.4f} of the output's rms)"
        )
    return 0


def main(argv: list[str]) -> int:
    if len(argv) >= 2 and argv[0] == "device":
        return _device(argv[1:])
    print("usage: linear_gen.py device K,N [K,N ...]   (needs AXCL_LXD_VM)")
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
