"""Generate AX650 elementwise ops, RMSNorm and Softmax with no template.

``rms_model(k, g, eps, cal, rows, cores)`` is the whole compiled model of
``y = x / sqrt(mean(x * x) + eps) * g`` over ``x [rows, k]`` (the form of PLaMo's
norms; ``g`` may be None), ``binary_model("Add" | "Mul", shape, cal)`` that of one
elementwise op, ``softmax_model(k, cal, rows, cores)`` that of a Softmax over the last
axis. 16-bit activations. The queues, ``npu_params``, the MCode
blob and the wrapper are computed from the shapes, the constants and the
calibration; no Pulsar2 build is read. Notes: ``docs/notes/axera-norm-templateless.md``.

The queue format is the one of ``linear_gen.py`` (units with a fixed register order,
a write only when the value changed, ``a8`` always); it holds for every
job of the main engine too.

The norm
--------

All arithmetic runs on the main engine, one job per step:

    PARAM  QUANT  square  MEAN  scaled add (eps)  SQRT  divide  scale (g)  PARAM  DEQUANT

Copy engine 3 loads the multiplier of the mean and ``g``, copy engine 4 the
code of ``eps`` and its multiplier.

* **Mean.** One run of the job averages up to 16 adjacent rows of a column-major tensor.
  With fewer than ``TRANSPOSE_FROM`` rows it runs once per row on the plain
  tensor, as the native one to three row builds do; from there the copy engine first
  transposes blocks of 16 rows (padded with whatever the memory holds; those
  means are not used).
* **Tiles.** Rows are independent, so a tensor that is too large is cut into
  blocks of rows and every block runs all steps. On three cores every core takes its share of the
  blocks. This schedule is the generator's own; Pulsar2 instead splits single steps.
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
import linear_gen as lg
import short_unit_codec as suc
from linear_gen import (
    A2,
    A7,
    KINDS,
    MEMORY,
    SCRATCH_BYTES,
    Queue,
    _fill,
    _zero,
    r32,
    sig,
    wait,
)

K_MAX = 10240
ROWS_MAX = 65536
IO_JOB = 65536  # elements of one contiguous run
TRANSPOSE_FROM = 4  # own choice: rows from which the mean runs on a transposed copy
TRANSPOSE_MAX = 10240  # 32-byte blocks in one transpose (the largest native one)
TILE_ROWS = 128
TENSORS = ("a", "sq", "mean", "eps", "var", "rt", "unit", "g", "y")

#: ``exp`` as the softmax job wants it: entries 115 to 255 of 258 (0 before, 65535 and 1
#: after) and the 32 registers behind them. Read off the native builds, where all of
#: them are the same for every shape and calibration; ``simulate_softmax`` says how the
#: job reads them, how the values were chosen is not known.
EXP_TABLE = (
    1,
    1,
    1,
    1,
    1,
    2,
    2,
    3,
    4,
    4,
    6,
    7,
    9,
    11,
    12,
    14,
    15,
    17,
    18,
    20,
    23,
    25,
    28,
    30,
    34,
    37,
    41,
    45,
    50,
    55,
    59,
    63,
    67,
    71,
    76,
    81,
    86,
    92,
    98,
    104,
    111,
    118,
    126,
    134,
    143,
    152,
    162,
    173,
    184,
    196,
    209,
    222,
    237,
    252,
    269,
    286,
    305,
    325,
    346,
    368,
    392,
    418,
    445,
    474,
    505,
    538,
    573,
    611,
    651,
    693,
    738,
    786,
    838,
    892,
    951,
    1013,
    1079,
    1149,
    1224,
    1304,
    1389,
    1479,
    1576,
    1679,
    1788,
    1905,
    2029,
    2161,
    2302,
    2452,
    2612,
    2783,
    2964,
    3158,
    3364,
    3583,
    3817,
    4066,
    4331,
    4613,
    4914,
    5235,
    5576,
    5940,
    6328,
    6740,
    7180,
    7648,
    8147,
    8678,
    9245,
    9848,
    10490,
    11174,
    11903,
    12679,
    13506,
    14387,
    15326,
    16325,
    17390,
    18524,
    19733,
    21020,
    22391,
    23851,
    25407,
    27064,
    28830,
    30710,
    32713,
    34847,
    37120,
    39541,
    42120,
    44868,
    47794,
    50912,
    54233,
    57770,
    61538,
)
EXP_MORE = (
    0x1,
    0x1,
    0x1,
    0x1,
    0x1,
    0x1,
    0x1A0891,
    0x8BE406,
    0x140CD50,
    0x1FA6DE5,
    0x1FA6DE5,
    0x1FA6DE5,
    0x1FA6DE5,
    0x1FA6DE5,
    0x1FA6DE5,
    0x1FA6DE5,
    0x7FFF0000,
    0x7FFF0000,
    0x7FFF0000,
    0x7FFF0000,
    0x7FFF0000,
    0x7FFF0000,
    0x7FFF0000,
    0x7FFF9D57,
    0x7FFFBA9E,
    0x7FFFC763,
    0x7FFFCF79,
    0x7FFFD790,
    0x7FFFDFA6,
    0x7FFFE7BD,
    0x7FFFEFD3,
    0x7FFFF7EA,
)


def r16(v: int) -> int:
    return -(-v // 16) * 16


def vec(width: int, step: int = 16) -> int:
    """Lanes in use, minus one: all of them when ``width`` is a multiple."""
    return step - 1 if width % step == 0 else width - 1


def bits(v) -> int:
    return gs._f32bits(v)


class Main(Queue):
    """A main engine queue. Buffers are addresses; tensors hold 16-bit codes in
    rows of ``stride`` bytes. ``rows > 1`` runs a job once per row."""

    def __init__(self, n_io: int):
        super().__init__(2)
        self.raw(A7, gs.a7_head(n_io), 0)
        self.blob_slot = gs.slot_params_blob(n_io)

    def _finish(self, ctl: int) -> None:
        self.write(0x160, 0x100001 | ctl)
        self.launch()

    def _dst(
        self, size: int, at: int, stride=0, rows=1, slot=None, before=None, more=None
    ):
        regs = {
            0x710: size - 1,
            0x720: slot[0] if slot else 0,
            0x730: slot[1] if slot else at,
        }
        regs |= {0x740: stride if rows > 1 else 0} | (more or {})
        regs[0x780] = rows - 1
        if slot:
            regs[0x7C0] = 0x600
        self.unit(
            0x100000,
            dict(sorted(regs.items())),
            (0x720, 0x730) if slot else (0x720,),
            before,
        )

    def param(self, slot: int, off: int, dst: int) -> None:
        """Load one word (an IO tensor's byte offset) from ``npu_params``."""
        self.unit(
            0x600,
            {0x280: 0x100, 0x3B0: 0x1001FC80, 0x3C0: 3, 0x3D0: slot}
            | _zero(0x3E0, 0x460)
            | {0x470: 0x1E00, 0x9C0: 0x6C0000, 0x4D0: 0x1403FC80, 0x4E0: 3}
            | {0x4F0: self.blob_slot, 0x500: off}
            | _zero(0x510, 0x580)
            | {0x590: 0x1E00, 0xA50: 0, 0xA40: 7},
            a8=(0x3D0, 0x4F0),
        )
        self.unit(
            0x1,
            {0xB70: 0, 0xC00: 0x14, 0xC10: 0x8100, 0xC20: 0, 0x1B80: 0, 0x1BE0: 0x64}
            | {0x1FE0: 0x1E000001, 0x1FF0: 0}
            | _zero(0x20B0, 0x20E0)
            | {0xDF0: 0, 0x1BF0: 0xCC000000, 0x1C00: 0}
            | _fill(0x1C10, 0x1C80, 0xFFFF0000)
            | {0x1C90: 0, 0x1CA0: 0xCC000000, 0x1CB0: 0}
            | _fill(0x1CC0, 0x1D30, 0xFFFF0000)
            | {0x1D40: 0}
            | {0x1E80: 3, 0x1E90: 0xC84, 0x1EA0: 0, 0x1EB0: 0}
            | {0x1EC0: 0xFFFFFFFF, 0x1ED0: 0x40000}
            | _zero(0x1EE0, 0x1F20)
            | {0x1F30: 0x7820},
        )
        self.unit(
            0x100000,
            {0x710: 3, 0x720: 0, 0x730: dst} | _zero(0x740, 0x7C0),
            a8=(0x720,),
        )
        self._finish(0x600)

    @staticmethod
    def _core(lane, a60, a70, zp_in, zp_out, b50, width):
        return (
            {0xC00: 0, 0xC10: 0x480, 0x1BE0: 0, 0x1FE0: 0, 0xDF0: 0x145000, 0xE30: 4}
            | {0xE40: 0x4000000, 0xE50: 0, 0xE60: 0, 0x1A60: a60, 0x1A70: a70}
            | {0x1A80: 0, 0x1A90: zp_in}
            | _zero(0x1AA0, 0x1B00)
            | {0x1B10: zp_out}
            | _zero(0x1B20, 0x1B40)
            | {0x1B50: b50, 0x1B60: width - 1}
            | _fill(0xF50, 0xFC0, lane)
        )

    def quant(self, slot, word, dst, s, zp, width, rows=1, stride=0) -> None:
        """Graph input (float32) to 16-bit codes. ``word``: the PARAM buffer."""
        q = {0x2D0: 4 * width, 0x310: rows - 1} if rows > 1 else {}
        self.unit(
            0x100,
            {
                0x280: 0x80,
                0x290: 0x1003FD00,
                0x2A0: 4 * width - 1,
                0x2B0: slot,
                0x2C0: 0x10,
            }
            | _zero(0x2D0, 0x340)
            | q
            | {0x350: 0x1E00, 0x930: 0},
            a8=(0x2B0, 0x2C0),
            before=(0x2C0, (A7, 0x100, 0x80 + word // 0x20)),
        )
        lane = bits(1 / np.float32(s))
        self.unit(0x1, self._core(lane, 0xA, vec(width, 8), 0, zp, 4, width))
        self._dst(2 * width, dst, stride, rows)
        self._finish(0x100)

    def dequant(self, slot, word, src, s, zp, width, rows=1, stride=0) -> None:
        """16-bit codes to a graph output (float32)."""
        q = {0x2D0: stride, 0x310: rows - 1} if rows > 1 else {}
        self.unit(
            0x100,
            {0x280: 0x80, 0x290: 0x3FD00, 0x2A0: 2 * width - 1, 0x2B0: 0, 0x2C0: src}
            | _zero(0x2D0, 0x340)
            | q
            | {0x350: 0, 0x930: 0},
            a8=(0x2B0,),
        )
        self.unit(0x1, self._core(bits(s), 4, vec(width), zp, 0, 0xA, width))
        before = (0x730, (A7, 0x100, 0x80 + word // 0x20))
        self._dst(4 * width, 0, 4 * width, rows, (slot, 0x10), before)
        self._finish(0x100)

    def _two(self, a, b, dst, core, width, rows, stride, b_stride, one=False) -> None:
        """A job of two operands; ``one``: a single element of ``b`` per run of ``width``."""
        more = rows - 1
        src = {0x290: 0x1FC80, 0x2A0: 2 * width - 1, 0x2B0: 0, 0x2C0: a}
        src |= {0x2D0: stride if more else 0, 0x310: more, 0x350: 0}
        src |= {0x4D0: 0x403FC80, 0x4E0: 2 * width - 1, 0x4F0: 0, 0x500: b}
        src |= {0x510: b_stride if more else 0, 0x550: more, 0x590: 0, 0xA50: 0}
        if one:
            src |= one
        self.unit(0x500, src, a8=(0x2B0, 0x4F0))
        lanes = {0x1A60: 0x404, 0x1A70: vec(width), 0x1A80: vec(width)}
        core = core | lanes | {0x1B60: width - 1}
        order = sorted(core, key=lambda r: (0xF50 <= r <= 0x1040, r))  # lanes last
        self.unit(0x1, {r: core[r] for r in order})
        self._dst(2 * width, dst, stride, rows)
        self._finish(0x500)

    def mul(
        self,
        a,
        b,
        dst,
        s_a,
        zp_a,
        s_b,
        zp_b,
        s_y,
        zp_y,
        width,
        rows=1,
        stride=0,
        b_stride=0,
    ):
        """``y = a * b``; ``b_stride = 0`` uses one row of ``b`` for all rows."""
        lane = bits(np.float64(s_y) / (np.float64(s_a) * np.float64(s_b)))
        core = {0xDF0: 0x144180, 0xE30: 0x200004, 0xE40: 0x400000, 0xE50: 0x100}
        core |= {0x1A90: zp_a, 0x1AD0: zp_b, 0x1B10: zp_y}
        core |= _zero(0xF50, 0xFC0) | _fill(0xFD0, 0x1040, lane)
        self._two(a, b, dst, core, width, rows, stride, b_stride)

    def divide_rows(
        self, a, b, dst, s_a, zp_a, s_b, s_y, zp_y, k, rows, stride
    ) -> None:
        """``y[r, :] = a[r, :] / b[r]``, ``b [rows]`` with zero point 0."""
        lane = bits(np.float64(s_a) / (np.float64(s_b) * np.float64(s_y)))
        core = {0xDF0: 0x145100, 0xE30: 0x800010, 0xE40: 0x4000000, 0xE50: 4}
        core |= {0x1A90: zp_a, 0x1AD0: 0, 0x1B10: zp_y}
        core |= _fill(0xF50, 0xFC0, lane) | _zero(0xFD0, 0x1040)
        one = {0x4E0: 1, 0xA50: 0x680000, 0xAD0: r16(k) - 1}
        if whole(k, rows):
            one |= {0x4E0: 2 * rows - 1, 0xAD0: (rows - 1) << 18 | (r16(k) - 1)}
            self._two(a, b, dst, core, k * rows, 1, 0, 0, one)
        else:
            self._two(a, b, dst, core, k, rows, stride, 2, one)

    def mean(
        self, src, dst, s_x, zp_x, s_y, zp_y, k, rows=1, stride=0, step=2, lanes=1
    ):
        """Means over ``k`` steps of ``step`` bytes, for ``lanes`` adjacent
        elements, once per row. Groups of 256 steps are summed first."""
        lane = gs.reducemean_lane(s_x, s_y, k)
        long, part = k > 256, k > 256 and k % 256
        group = 256 if long else k
        self.unit(
            0x100,
            {0x280: 0x182 if part else 0x180, 0x290: 0x3FD00, 0x2A0: 0x1F, 0x2B0: 0}
            | {0x2C0: src, 0x2D0: step, 0x2E0: stride if rows > 1 else 0}
            | {0x310: k - 1, 0x320: rows - 1, 0x350: 0, 0x930: 0},
            a8=(0x2B0,),
        )
        core = {0xC00: 0, 0xC10: 0x20500, 0xC20: 0, 0x1BE0: 0x84, 0x1FE0: 0x1E000000}
        if part:  # the last group is filled up to 256
            core |= {0xC10: 0x820440, 0xC20: 0x12, 0xCD0: -k % 256}
            core |= _zero(0xCE0, 0xDA0) | {0xCF0: k, 0xD10: 0x40}
        core |= {0xDF0: 0x16D000 if long else 0x145000, 0xE30: 0x80 if long else 4}
        core |= {0xE40: 0x4000000, 0xE50: 0x100000 if long else 0, 0x1A60: 8, 0x1A70: 7}
        core |= {0x1A80: 0, 0x1A90: group * zp_x, 0x1AD0: 0, 0x1B10: zp_y, 0x1B60: 15}
        if long:
            core |= {0xE70: 0, 0xE80: (k - 1) // 256, 0xE90: 0x3F800000, 0xEA0: 4}
        core |= _fill(0xF50, 0xFC0, lane) | {0x1D50: 0, 0x1D60: 0, 0x1D90: 0}
        core |= {0x1E80: 4, 0x1E90: 0x108, 0x1ED0: 0x40000 | (group - 1)}
        self.unit(0x1, core)
        self._dst(2 * lanes, dst, 2, rows, more=_zero(0x750, 0x7A0))
        self._finish(0x100)

    def add(self, a, c, m_a, m_c, dst, offset, n, live=False) -> None:
        """``y = (a * m_a + c * m_c + offset) >> 15`` over ``n`` elements. ``m_a`` and
        ``m_c`` are addresses of 16-bit multipliers. ``c`` is one constant or, with
        ``live``, a tensor."""
        w = r16(n)
        src = {0x280: 0x100, 0x290: 0xFC40, 0x2A0: 1, 0x2B0: 0, 0x2C0: m_a}
        src |= {0x2D0: 0, 0x2E0: 0, 0x310: 0, 0x320: 0, 0x350: 0, 0x930: 0x6A0000}
        src |= {0x3B0: 0x201FC40, 0x3C0: 2 * n - 1 if live else 1, 0x3D0: 0, 0x3E0: c}
        src |= {0x470: 0, 0x9C0: 0 if live else 0x680000}
        src |= {
            0x4D0: 0x402FC40,
            0x4E0: 2 * n - 1,
            0x4F0: 0,
            0x500: a,
            0x510: 0,
            0x550: 0,
        }
        src |= {0x590: 0, 0xA50: 0 if live or n > 1 else 0x680000}
        src |= {0x5F0: 0x603FC40, 0x600: 1, 0x610: 0, 0x620: m_c} | _zero(0x630, 0x6B0)
        src |= {0xAE0: 0x6A0000, 0x940: 1} | _zero(0x950, 0x9A0) | {0x9B0: w - 1}
        if not live:
            # FITTED (1 to 17, 32, 64, 128, 512 elements): lanes the constant fills
            src[0xA40] = w - 1 if n > 16 else (1 << (n - 1).bit_length()) - 1
        if not live and n == 1:
            src[0xAD0] = 0
        src |= {0xAF0: 1} | _zero(0xB00, 0xB50) | {0xB60: w - 1}
        self.unit(0xF00, src, a8=(0x2B0, 0x3D0, 0x4F0, 0x610))
        v = w // 16 - 1
        self.unit(
            0x1,
            {0xC00: 0x54, 0xC10: 0x8100, 0xC20: 0, 0x1BE0: 0x1E4, 0x1FE0: v, 0x1FF0: v}
            | {0xDF0: 0, 0x1BF0: v, 0x1C00: v, 0x1CA0: v, 0x1CB0: v}
            | _fill(0x1D50, 0x1D80, v)
            | {0x1D90: 0, 0x1E80: 0xF, 0x1E90: 0x21, 0x1EA0: 0xF, 0x1ED0: 0x40000}
            | _fill(0x1EF0, 0x1F20, offset)
            | {0x1F30: 0xF820},
        )
        self._dst(2 * n, dst)
        self._finish(0xF00)

    def sqrt(self, src, dst, s_x, s_y, n, rows=1) -> None:
        """``y = sqrt(x)``, zero points 0; ``rows`` runs over ``n`` elements each."""
        self.unit(
            0x100,
            {0x280: 0x80, 0x290: 0x3FD00, 0x2A0: 2 * n - 1, 0x2B0: 0, 0x2C0: src}
            | {0x2D0: 2 * n if rows > 1 else 0, 0x310: rows - 1, 0x350: 0, 0x930: 0},
            a8=(0x2B0,),
        )
        self.unit(
            0x1,
            {0xC00: 0, 0xC10: 0x480, 0x1BE0: 0, 0x1FE0: 0, 0x1FF0: 0, 0xDF0: 0x145780}
            | {0xE30: 4, 0xE40: 0x1000000, 0xE50: 0x2100, 0x1A60: 4, 0x1A70: vec(n)}
            | {0x1A80: 0, 0x1A90: 0, 0x1AD0: 0, 0x1B10: 0}
            | {0x1B60: n - 1, 0xEB0: 0, 0xEC0: 0}
            | _fill(0xF50, 0xFC0, bits(s_x))
            | _fill(0xFD0, 0x1040, bits(s_y))
            | {0x1850: 0xFFFF},
        )
        self._dst(2 * n, dst, 2 * n, rows)
        self._finish(0x100)

    def softmax(self, src, tmp, dst, s_x, s_y, k, rows=1, stride=0) -> None:
        """Softmax of each row: ``exp`` below the row's maximum, then the division
        by the sum. The input's zero point does not enter; the output's is 0."""
        w, part, more = -(-k // 8) * 8, k % 8 > 0, rows - 1
        step = stride if more else 0
        source = {0x280: 0x82 if part else 0x80, 0x290: 0x1FC80, 0x2A0: 2 * k - 1}
        source |= {0x2B0: 0, 0x2C0: src, 0x2D0: step, 0x310: more, 0x350: 0}
        source |= {0x4D0: 0x403FC80, 0x4E0: 2 * w - 1, 0x4F0: 0, 0x500: src}
        source |= {0x510: step, 0x550: more, 0x590: 0}
        self.unit(0x500, source, a8=(0x2B0, 0x4F0))
        core = {0xB70: 0x6C0000}
        if part:  # filled up to a multiple of 16
            core |= {0xC10: 0x400440, 0xC20: 0x12, 0xBF0: w - 1} | _zero(0xCD0, 0xDA0)
            core |= {0xCF0: rows, 0xD10: 4 * k, 0xD20: 4 * (r16(k) - k)}
        core |= {0xBF0: w - 1, 0xDF0: 0x16D224, 0xE00: 0, 0xE10: 0, 0xE20: 0}
        core |= {0xE30: 0x40080, 0xE40: 0x1000800, 0xE50: 0xA0000, 0x1A60: 0x404}
        core |= {0x1A70: vec(w), 0x1A80: vec(w), 0x1A90: 0, 0x1AD0: 0, 0x1B10: 0}
        core |= {0x1B60: w - 1, 0xE70: 0, 0xE80: w // 8 - 1, 0xE90: 0x3F800000}
        core |= {0xEA0: 0x18, 0xEB0: 0x2000000, 0xEC0: 0xB} | _zero(0xED0, 0xF40)
        core |= _fill(0xF50, 0xFC0, bits(s_x))
        table = [0] * 115 + list(EXP_TABLE) + [65535, 1]
        words = [table[i] | table[i + 1] << 16 for i in range(0, 258, 2)]
        core |= {0x1050 + 16 * i: v for i, v in enumerate(words[:-1])}
        core |= {0x1860 + 16 * i: v for i, v in enumerate(EXP_MORE)}
        self.unit(0x1, core | {0x1850: words[-1]})
        self._dst(2 * w, tmp, stride, rows)
        self._finish(0x500)
        self.unit(0x500, source | {0x2C0: tmp, 0x500: tmp}, a8=(0x2B0, 0x4F0))
        self.unit(
            0x1,
            {
                0xDF0: 0x16D100,
                0xE30: 0x400080,
                0xE40: 0x4000000,
                0xE50: 0x800004,
                0xEA0: 0,
            }
            | _fill(0xF50, 0xFC0, bits(1 / np.float32(s_y)))
            | _zero(0xFD0, 0x1040),
        )
        self._dst(2 * k, dst, stride, rows)
        self._finish(0x500)


def whole(k: int, rows: int) -> bool:
    """Rows without padding, few enough elements for one run."""
    return rows == 1 or (k % 16 == 0 and k * rows <= IO_JOB)


def runs(k: int, rows: int) -> tuple[int, int]:
    """``(width, rows)`` of a job over a ``rows x k`` tensor."""
    return (k * rows, 1) if whole(k, rows) else (k, rows)


class Copy(Queue):
    """A copy engine queue (``kind`` 3 or 4)."""

    def __init__(self, kind: int, n_io: int):
        super().__init__(kind)
        self.raw(A7, gs.a7_head(n_io), 0)
        self.blob_slot = gs.slot_params_blob(n_io)

    def load(self, off: int, dst: int, size: int) -> None:
        """``npu_params[off : off + size]`` to memory."""
        ln, slot = size - 1, self.blob_slot
        if self.engine == 4:
            self.unit(
                0x100,
                {0x440: 0, 0x210: 0x1003FD00, 0x220: ln, 0x230: slot, 0x240: off}
                | _zero(0x250, 0x2C0)
                | {0x2D0: 0x1E00},
                a8=(0x230,),
            )
            self.unit(0x1, _zero(0x450, 0x4C0))
            self.unit(
                0x100000,
                {0x330: ln, 0x340: 0, 0x350: dst} | _zero(0x360, 0x3E0),
                a8=(0x340,),
            )
            self.write(0x160, 0x100101)
        else:
            self.unit(
                0x100,
                {0x4D0: 4, 0x150: 0x10000000, 0x160: ln, 0x170: slot, 0x180: off}
                | _zero(0x190, 0x200)
                | {0x210: 0x1E00, 0x6B0: 0},
                a8=(0x170,),
            )
            self.unit(0x1)
            self.unit(
                0x100000,
                {0x390: ln, 0x3A0: 0, 0x3B0: dst} | _zero(0x3C0, 0x440),
                a8=(0x3A0,),
            )
            self.write(0x4C0, 0x100101)
        self.launch()

    def transpose(self, src: int, dst: int, rows: int, stride: int) -> None:
        """``rows`` (a multiple of 16) rows of 16-bit elements, ``stride`` bytes
        each: element ``(r, c)`` goes to place ``c * rows + r``. Kind 3 only."""
        if self.engine != 3 or rows % 16 or stride % 32:
            raise ValueError("transpose: copy engine 3, rows of 16, 32-byte strides")
        blocks, tall = stride // 32, rows // 16
        if rows * blocks > TRANSPOSE_MAX:
            raise ValueError(f"transpose of {rows} x {blocks} blocks is too large")
        self.unit(
            0x100,
            {0x4D0: 0x1000210, 0x150: 0, 0x160: 31, 0x170: 0, 0x180: src, 0x190: stride}
            | {0x1A0: 32, 0x1B0: 0, 0x1C0: 0, 0x1D0: rows - 1, 0x1E0: blocks - 1}
            | {0x1F0: 0, 0x200: 0, 0x210: 0, 0x6B0: 0},
            a8=(0x170,),
        )
        count = rows * blocks - 1
        self.unit(
            0x1,
            {0x4E0: count, 0x4F0: 0, 0x500: 0, 0x510: count, 0x520: 0, 0x530: 0x1C7}
            | {0x540: 0x1B3, 0x550: 0x1A1, 0x560: 0x190, 0x570: 0},
        )
        out = {0x390: 511, 0x3A0: 0, 0x3B0: dst, 0x3C0: 512} | _zero(0x3D0, 0x440)
        if tall == 1:
            out[0x400] = blocks - 1
        else:
            out |= {0x390: 31, 0x3C0: 32 * tall, 0x3D0: 32, 0x3E0: 512 * tall}
            out |= {0x400: 15, 0x410: tall - 1, 0x420: blocks - 1}
        self.unit(0x100000, out, a8=(0x3A0,))
        self.write(0x4C0, 0x100101)
        self.launch()


class Memory:
    """Bump allocation: up to 1024 bytes in the scratch window, more below it."""

    def __init__(self, cores: int, low: int = 0, high: int | None = None):
        self.scratch, self.end = MEMORY[cores], MEMORY[cores] + SCRATCH_BYTES
        self.at, self.high = low, MEMORY[cores] if high is None else high

    def __call__(self, size: int) -> int:
        size = r32(size)
        if size > 1024:
            at, self.at = self.at, self.at + size
        else:
            at, self.scratch = self.scratch, self.scratch + size
        if self.at > self.high or self.scratch > self.end:
            raise ValueError("the buffers do not fit the memory")
        return at


def tiles(k: int, rows: int, cores: int) -> list[list[tuple[int, int]]]:
    """Per core, its blocks ``(first row, rows)``. Blocks are multiples of 16 rows
    but for the last."""
    stride = r32(2 * k)
    room = (MEMORY[cores] - 0x10000) // cores // (5 * stride)
    size = min(TILE_ROWS, TRANSPOSE_MAX // (stride // 32), room) // 16 * 16
    if size < 16:
        raise ValueError(f"a row of {k} elements is too long")
    out, at = [[] for _ in range(cores)], 0
    if rows < TRANSPOSE_FROM * cores:
        size = max(-(-rows // cores), 1)
        blocks = [(i, min(size, rows - i)) for i in range(0, rows, size)]
        for i, b in enumerate(blocks):
            out[i].append(b)
        return out
    units = -(-rows // 16)
    for c in range(cores):
        stop = min(rows, 16 * (units * (c + 1) // cores if cores > 1 else units))
        if cores > 1 and units < cores:  # too few blocks of 16: near equal shares
            stop = rows * (c + 1) // cores
        while at < stop:
            n = min(size, stop - at)
            out[c].append((at, n))
            at += n
    return out


def add_words(s_a: float, s_b: float, s_y: float) -> bytes:
    """Two 16-bit multipliers of the scaled add (15 fraction bits)."""
    m = [round(s / s_y * 2**15) for s in (s_a, s_b)]
    if max(m) > 0xFFFF:
        raise ValueError("the output scale of the add is under half an input scale")
    return np.array(m, "<u2").tobytes()


def codes(v, s: float, zp: int) -> np.ndarray:
    q = np.rint(np.asarray(v, np.float32) / np.float32(s)) + zp  # single precision
    return np.clip(q, 0, 65535).astype("<u2")


def rms_params(g, eps: float, cal: dict) -> bytes:
    """The constants: code of ``eps``, codes of ``g``, the two multipliers."""
    out = codes(eps, *cal["eps"]).tobytes()
    if g is not None:
        out += codes(g, *cal["g"]).tobytes()
    return out + add_words(cal["mean"][0], cal["eps"][0], cal["var"][0])


def io_words(const: bytes, words: list[int]) -> bytes:
    return const + np.array(words * 5, "<u4").tobytes()


def rms_queues(
    k: int, g: bool, cal: dict, const_len: int, rows=1, cores=1, slot_table=None
):
    """The engine queues as record tuples, and the byte offsets of the IO jobs."""
    if not 2 <= k <= K_MAX or not 1 <= rows <= ROWS_MAX:
        raise ValueError(f"norm {rows}x{k}: 2 <= k <= {K_MAX} and at least one row")
    if cores not in KINDS:
        raise ValueError("cores must be 1 or 3")
    for t in ("sq", "mean", "eps", "var", "rt"):
        if cal[t][1]:
            raise ValueError(f"{t} must have zero point 0")
    kinds, stride = KINDS[cores], r32(2 * k)
    work = tiles(k, rows, cores)
    flat = [t for w in work for t in w]
    words = [4 * k * at for at, _ in flat] * 2
    first_main, first_3, first_4 = (kinds.index(v) for v in (2, 1, 4))
    main = [Main(2) for _ in range(cores)]
    c3, c4 = [Copy(3, 2) for _ in range(cores)], [Copy(4, 2) for _ in range(cores)]
    share, index = MEMORY[cores] // cores // 32 * 32, 0
    scratch = SCRATCH_BYTES // cores // 32 * 32
    shared, end = {}, {}
    m_a = 2 + (2 * k if g else 0)

    for core in range(cores):
        q, e = main[core], first_main + core
        mem = Memory(cores, core * share, (core + 1) * share)
        mem.scratch += core * scratch
        mem.end = mem.scratch + scratch
        most = max((n for _, n in work[core]), default=0)
        pad = r16(most) if most >= TRANSPOSE_FROM else most
        buf = {}
        plan = [("px", 4), ("a", stride * most), ("sq", stride * pad)]
        if pad >= 16:
            plan.append(("tr", 2 * r16(k) * pad))
        plan.append(("mean", 2 * pad))
        if core == 0:
            plan += [("eps", 2), ("m_a", 2), ("m_c", 2)]
        plan += [("var", 2 * most), ("rt", 2 * most), ("unit", stride * most)]
        if g:
            plan += [("g", 2 * k)] if core == 0 else []
            plan += [("y", stride * most)]
        plan.append(("py", 4))
        if work[core]:
            for name, size in plan:
                buf[name] = mem(size)
        if core == 0:
            shared = {n: buf[n] for n in ("eps", "m_a", "m_c", "g") if n in buf}
            c3[0].load(m_a, shared["m_a"], 2)
            c3[0].raw(A2, 0, sig(first_3, 1))
            if g:
                c3[0].load(2, shared["g"], 2 * k)
                c3[0].raw(A2, 0, sig(first_3, 2))
            c4[0].load(0, shared["eps"], 2)
            c4[0].load(m_a + 2, shared["m_c"], 2)
            c4[0].raw(A2, 0, sig(first_4, 1))
        buf = buf | shared
        moved, loads = 0, (2 if g else 1) if core == 0 else 0
        for t, (_, n) in enumerate(work[core]):
            off = lambda word: gs.param_offset(len(words), const_len, word)
            width, r = runs(k, n)
            q.param(gs.slot_param(0), off(index), buf["px"])
            q.quant(gs.slot_io(0), buf["px"], buf["a"], *cal["a"], width, r, stride)
            q.mul(
                buf["a"], buf["a"], buf["sq"], *cal["a"], *cal["a"], *cal["sq"],
                width, r, stride, stride,
            )  # fmt: skip
            if n < TRANSPOSE_FROM:
                q.mean(buf["sq"], buf["mean"], *cal["sq"], *cal["mean"], k, n, stride)
            else:
                moved += 1
                full = r16(n)
                q.raw(A2, 0, sig(e, moved))
                c3[core].raw(A2, 0, wait(e, moved))
                c3[core].transpose(buf["sq"], buf["tr"], full, stride)
                c3[core].raw(A2, 0, sig(first_3 + core, loads + moved))
                q.raw(A2, 0, wait(first_3 + core, loads + moved))
                for i in range(full // 16):
                    q.mean(
                        buf["tr"] + 32 * i, buf["mean"] + 32 * i, *cal["sq"], *cal["mean"],
                        k, step=2 * full, lanes=16,
                    )  # fmt: skip
            if t == 0:
                q.raw(A2, 0, wait(first_3, 1))
                q.raw(A2, 0, wait(first_4, 1))
            q.add(buf["mean"], buf["eps"], buf["m_a"], buf["m_c"], buf["var"], 0, n)
            q.sqrt(buf["var"], buf["rt"], cal["var"][0], cal["rt"][0], 1, n)
            q.divide_rows(
                buf["a"], buf["rt"], buf["unit"], *cal["a"], cal["rt"][0], *cal["unit"],
                k, n, stride,
            )  # fmt: skip
            last = "unit"
            if g:
                if t == 0:
                    q.raw(A2, 0, wait(first_3, 2))
                q.mul(
                    buf["unit"], buf["g"], buf["y"], *cal["unit"], *cal["g"], *cal["y"],
                    k, n, stride,
                )  # fmt: skip
                last = "y"
            q.param(gs.slot_param(1), off(len(flat) + index), buf["py"])
            q.dequant(gs.slot_io(1), buf["py"], buf[last], *cal[last], width, r, stride)
            index += 1
        end[e] = moved + 1
        end[first_3 + core] = moved + loads + 1
        end[first_4 + core] = 2 if core == 0 else 1
    return finish_queues(cores, main, c3, c4, end, 2, slot_table), words


def finish_queues(cores, main, c3, c4, end, n_io, slot_table=None) -> list[list[tuple]]:
    """Add each engine's last signal, the idle matrix queues, and queue 0's
    waits for all other engines."""
    kinds, out = KINDS[cores], []
    own = {2: main, 1: c3, 4: c4}
    for e, kind in enumerate(kinds):
        if kind == 0:
            q = Queue(0)
            q.raw(A7, gs.a7_head(n_io), 0)
        else:
            q = own[kind][e - kinds.index(kind)]
        q.raw(A2, 0, sig(e, end.get(e, 1)))
        out.append(q)
    waits = [wait(e, end.get(e, 1)) for e in range(1, len(kinds))]
    if slot_table is not None:
        if sorted(slot_table) != sorted(waits):
            raise ValueError("slot_table is not this model's final waits")
        waits = list(slot_table)
    for w in waits:
        out[0].raw(A2, 0, w)
    out[0].raw(A2, 0, gs.SYNC_END)
    return [q.pad() for q in out]


def rms_model(k, g, eps, cal, rows=1, cores=1, x="a", y="y", slot_table=None):
    """The compiled model of ``y = x / sqrt(mean(x * x) + eps) * g``. ``cal``: a
    ``(scale, zero point)`` of each of ``TENSORS`` (16 bits; ``calibrate``)."""
    if g is not None:
        g = np.asarray(g, np.float32)
        if g.shape != (k,):
            raise ValueError(f"expected g [{k}], got {g.shape}")
    const = rms_params(g, eps, cal)
    qs, words = rms_queues(k, g is not None, cal, len(const), rows, cores, slot_table)
    return wrap(qs, io_words(const, words), [(x, [rows, k])], (y, [rows, k]), cores)


def binary_queues(
    op: str, n: int, cal: dict, const_len: int, slots=(0, 1), slot_table=None
):
    """One core, ``y = a op b`` over ``n`` elements in runs of at most ``IO_JOB``."""
    q, c3, c4, mem = Main(3), Copy(3, 3), Copy(4, 3), Memory(1)
    jobs = [(at, min(IO_JOB, n - at)) for at in range(0, n, IO_JOB)]
    words = [4 * at for at, _ in jobs] * 3
    size, live = 2 * jobs[0][1], op == "Add"
    names = ["pa", "a", "pb", "b"] + ["m_a", "m_b"] * live + ["y", "py"]
    buf = {t: mem(size if t in "aby" else 4 if t[0] == "p" else 2) for t in names}
    end = {}
    if live:
        c3.load(2, buf["m_b"], 2)
        c3.raw(A2, 0, sig(3, 1))
        c4.load(0, buf["m_a"], 2)
        c4.raw(A2, 0, sig(4, 1))
        end = {3: 2, 4: 2}
        (s_a, z_a), (s_b, z_b), (s_y, z_y) = (cal[t] for t in "aby")
        offset = gs.add_offset(s_a, s_b, s_y, z_a, z_b, z_y)
    for j, (_, m) in enumerate(jobs):
        for i, t in enumerate("ab"):
            off = gs.param_offset(len(words), const_len, i * len(jobs) + j)
            q.param(gs.slot_param(slots[i]), off, buf["p" + t])
            q.quant(gs.slot_io(slots[i]), buf["p" + t], buf[t], *cal[t], m)
        if live:
            if j == 0:
                q.raw(A2, 0, wait(3, 1))
                q.raw(A2, 0, wait(4, 1))
            q.add(buf["a"], buf["b"], buf["m_a"], buf["m_b"], buf["y"], offset, m, True)
        else:
            q.mul(buf["a"], buf["b"], buf["y"], *cal["a"], *cal["b"], *cal["y"], m)
        off = gs.param_offset(len(words), const_len, 2 * len(jobs) + j)
        q.param(gs.slot_param(2), off, buf["py"])
        q.dequant(gs.slot_io(2), buf["py"], buf["y"], *cal["y"], m)
    return finish_queues(1, [q], [c3], [c4], end, 3, slot_table), words


def binary_model(op, shape, cal, order=("a", "b"), slot_table=None):
    """``y = a op b`` (``Add`` or ``Mul``) of two tensors of one shape. ``order``: the
    IO slots (either works; Pulsar2 varies it)."""
    if op not in ("Add", "Mul"):
        raise ValueError(f"unknown op {op}")
    const = b""
    if op == "Add":
        const = add_words(*(cal[t][0] for t in "aby"))
    slots = tuple(order.index(t) for t in "ab")
    n = int(np.prod(shape))
    qs, words = binary_queues(op, n, cal, len(const), slots, slot_table)
    return wrap(
        qs, io_words(const, words), [(t, shape) for t in order], ("y", shape), 1
    )


def softmax_queues(k: int, cal: dict, rows=1, cores=1, slot_table=None):
    if not 2 <= k <= K_MAX or not 1 <= rows <= ROWS_MAX or cores not in KINDS:
        raise ValueError(
            f"softmax {rows}x{k}, {cores} cores: 2 <= k <= {K_MAX}, 1 or 3 cores"
        )
    if cal["y"][1]:
        raise ValueError("y must have zero point 0")
    first, stride = KINDS[cores].index(2), r32(2 * k)
    work = tiles(k, rows, cores)
    flat, index, end = [t for w in work for t in w], 0, {}
    words = [4 * k * at for at, _ in flat] * 2
    main, share = [Main(2) for _ in range(cores)], MEMORY[cores] // cores // 32 * 32
    for core, q in enumerate(main):
        mem = Memory(cores, core * share, (core + 1) * share)
        mem.scratch += core * (SCRATCH_BYTES // cores // 32 * 32)
        most = max((n for _, n in work[core]), default=0)
        px, a, tmp, y, py = (mem(v) for v in (4, *[stride * most] * 3, 4))
        for _, n in work[core]:
            width, r = runs(k, n)
            q.param(gs.slot_param(0), gs.param_offset(len(words), 0, index), px)
            q.quant(gs.slot_io(0), px, a, *cal["a"], width, r, stride)
            q.softmax(a, tmp, y, cal["a"][0], cal["y"][0], k, n, stride)
            at = gs.param_offset(len(words), 0, len(flat) + index)
            q.param(gs.slot_param(1), at, py)
            q.dequant(gs.slot_io(1), py, y, *cal["y"], width, r, stride)
            index += 1
        end[first + core] = 1
    c3, c4 = ([Copy(kind, 2) for _ in range(cores)] for kind in (3, 4))
    return finish_queues(cores, main, c3, c4, end, 2, slot_table), words


def softmax_model(k, cal, rows=1, cores=1, x="a", y="y", slot_table=None):
    """Softmax over the last axis of ``x [rows, k]``; ``cal`` has ``a`` and ``y``."""
    qs, words = softmax_queues(k, cal, rows, cores, slot_table)
    return wrap(qs, io_words(b"", words), [(x, [rows, k])], (y, [rows, k]), cores)


def wrap(qs, par: bytes, inputs, output, cores: int) -> onnx.ModelProto:
    """The compiled model around the queues; float32 inputs and output."""
    segs = [lg.segment_bytes(q) for q in qs]
    size = lambda shape: 4 * int(np.prod(shape))
    ins, outs, syms = gs.io_tables(
        [(n, size(s)) for n, s in inputs], [(output[0], size(output[1]))], len(par)
    )
    kinds = KINDS[cores]
    comp = [
        kind != 4 and not gs.is_stub(gs.records(r), e)
        for e, (kind, r) in enumerate(zip(kinds, segs, strict=True))
    ]
    comp[0] = True
    streams = [suc.encode(r) if c else r for r, c in zip(segs, comp)]
    fields = {"x1": 1, "x2": 2, "inputs": ins, "outputs": outs, "n_extra": 0}
    fields |= {"name": "subgraph_npu_0_b1", "json": "{}", "kinds": kinds, "comp": comp}
    fields |= {"streams": streams, "g0": MEMORY[cores] + SCRATCH_BYTES, "g1": 4096}
    blob = gs.build_blob(fields | {"syms": syms})
    if suc.decode_segments(blob) != segs:
        raise ValueError("the MCode blob does not decode to its queues")
    extra = [{"name": "params", "const_data_key": "npu_params"}]
    info = {
        "name": "subgraph_npu_0",
        "dotneus": [{"neu_key": lg.NEU, "batch": 1, "extra_inputs": extra}],
    }
    names = [n for n, _ in inputs]
    node = helper.make_node(
        "neu mode",
        names,
        [output[0]],
        name="subgraph_npu_0",
        neu_name="subgraph_npu_0",
        npu_graph_info=json.dumps(info),
        outputs_info=json.dumps({output[0]: ["FP32", list(output[1])]}),
        version=1,
    )

    def u8(name: str, data: bytes) -> TensorProto:
        t = TensorProto(data_type=TensorProto.UINT8, name=name, raw_data=data)
        t.dims.append(len(data))
        return t

    vi, u8t, f32 = helper.make_tensor_value_info, TensorProto.UINT8, TensorProto.FLOAT
    io_in = [vi(n, f32, s) for n, s in sorted(inputs)]
    graph = helper.make_graph(
        [node],
        "ax-model",
        io_in,
        [vi(output[0], f32, output[1])],
        [u8("npu_params", par), u8("npu_dyn_params", b""), u8(lg.NEU, blob)],
    )
    graph.value_info.extend(
        [vi("npu_params", u8t, [len(par)]), vi("npu_dyn_params", u8t, [0])]
        + [vi(n, f32, s) for n, s in inputs]
        + [vi(lg.NEU, u8t, [len(blob)]), vi(output[0], f32, output[1])]
    )
    m = helper.make_model(
        graph, producer_name="Pulsar2", opset_imports=[helper.make_opsetid("", 18)]
    )
    m.ir_version = 10
    m.doc_string = "Pulsar2 Version:  7.0\nPulsar2 Commit: 6b1bcdf8"

    def entry(name: str) -> bytes:
        b = name.encode()
        return b"\x0a" + gs._varint(len(b) + 2) + b"\x0a" + gs._varint(len(b)) + b

    meta = m.metadata_props.add()
    meta.key = "extra_data"
    data = b"".join(entry(n) for n in [*sorted(names), output[0]]) + lg._EXTRA_TAIL
    meta.value = base64.b64encode(data).decode()
    return m


def minmax16(a) -> tuple[float, int]:
    """Scale and zero point of the 16-bit grid over ``[min(a, 0), max(a, 0)]``;
    scales are at least 1e-10, as Pulsar2's."""
    lo, hi = min(float(np.min(a)), 0.0), max(float(np.max(a)), 0.0)
    s = max((hi - lo) / 65535, 1e-10)
    return s, int(np.clip(round(-lo / s), 0, 65535))


def calibrate(x: np.ndarray, g, eps: float) -> dict:
    """Scales and zero points of the norm's tensors from sample input rows."""
    x = np.asarray(x, np.float64)
    t = {"a": x, "sq": x * x}
    t["mean"] = t["sq"].mean(-1, keepdims=True)
    t["eps"], t["var"] = np.array([eps]), t["mean"] + eps
    t["rt"] = np.sqrt(t["var"])
    t["unit"] = x / t["rt"]
    if g is not None:
        t["g"], t["y"] = np.asarray(g, np.float64), t["unit"] * g
    return {n: minmax16(v) for n, v in t.items()}


def simulate(x: np.ndarray, g, eps: float, cal: dict) -> np.ndarray:
    """The norm in float64 with every step rounded to its 16-bit grid (halves
    to even). The card may round a step the other way."""

    def grid(t, v):
        s, zp = cal[t]
        return (np.clip(np.rint(v / s) + zp, 0, 65535) - zp) * s

    a = grid("a", np.asarray(x, np.float64))
    mean = grid("mean", grid("sq", a * a).mean(-1, keepdims=True))
    m_a, m_c = np.frombuffer(
        add_words(cal["mean"][0], cal["eps"][0], cal["var"][0]), "<u2"
    )
    code = mean / cal["mean"][0] * m_a + float(codes(eps, *cal["eps"])) * m_c
    var = np.clip(np.floor(code / 2**15 + 0.5), 0, 65535) * cal["var"][0]
    unit = grid("unit", a / np.maximum(grid("rt", np.sqrt(var)), cal["rt"][0]))
    return unit if g is None else grid("y", unit * grid("g", np.asarray(g, np.float64)))


def simulate_softmax(x: np.ndarray, cal: dict) -> np.ndarray:
    """What the softmax job computes. The distance below the row's maximum is rounded
    to 1/2048; nine segments of 16 table steps each have a start (``EXP_MORE[-9:]``)
    and a scale (steps per unit, 32 fraction bits) and are interpolated linearly."""
    s_x, zp = cal["a"]
    # the quantising lane holds 1 / s_x, so ties fall as they do for the product
    q = np.asarray(x, np.float32) * np.float32(1 / np.float32(s_x))
    q = np.clip(np.rint(q) + zp, 0, 65535)
    d = np.rint((q - q.max(-1, keepdims=True)) * float(np.float32(s_x)) * 2048)
    start = np.array([(v & 0xFFFF) - 65536 for v in EXP_MORE[-9:]])
    scale = np.array(EXP_MORE[7:16]) / 2**32
    seg = np.maximum(np.searchsorted(start, d, side="right") - 1, 0)
    at = np.maximum((d - start[seg]) * scale[seg] + 112 + 16 * seg, 0)
    table = [0] * 115 + list(EXP_TABLE) + [65535]
    t = np.interp(at, np.arange(len(table)), table)
    p = t / t.sum(-1, keepdims=True) / cal["y"][0]
    return np.clip(np.rint(p), 0, 65535) * cal["y"][0]


def random_norm(rng) -> tuple[int, int, int, int]:
    """``(rows, k, cores, g given)``, odd and round sizes, small ones more often."""
    while True:
        k = int(np.exp(rng.uniform(np.log(2), np.log(K_MAX + 1))))
        rows = int(np.exp(rng.uniform(0, np.log(1500))))
        if rng.random() < 0.4:
            k, rows = min(r16(k), K_MAX), r16(rows)
        if k * rows <= 1_500_000:
            return rows, k, int(rng.choice([1, 3])), int(rng.random() < 0.7)


def _run(path: str, model, x: dict) -> np.ndarray | str:
    import pulsar2_docker as pd

    onnx.save(model, path)
    r = pd.run_on_device_with_inputs(path, {n: v.tobytes() for n, v in x.items()})
    return r.error[-200:] if r.error else np.frombuffer(r.outputs[0], np.float32)


def _device_norms(shapes) -> int:
    """Generated norms on the card (``AXCL_LXD_VM``) against ``simulate``."""
    path, bad = (
        os.path.join(os.environ.get("AXERA_NORM_GEN_OUT", "."), "norm.axmodel"),
        0,
    )
    for shape in shapes:
        rows, k, cores, scaled = (*shape, 1, 1)[:4]
        rng = np.random.default_rng(rows * 100003 + k)
        amp = 10 ** rng.uniform(-1, 1.5)
        x = rng.standard_normal((rows, k)) * amp + rng.uniform(-0.5, 0.5) * amp
        x = (x * rng.uniform(0.5, 1, (rows, 1))).astype(np.float32)
        lo = rng.choice([0.2, -1.0])
        g = rng.uniform(lo, 1.8, k).astype(np.float32) if scaled else None
        eps = 10 ** rng.uniform(-6, -2)
        cal = calibrate(x, g, eps)
        got = _run(path, rms_model(k, g, eps, cal, rows, cores), {"a": x})
        what = f"{rows} x {k}, {cores} core(s), {'with' if scaled else 'no'} g: "
        if isinstance(got, str):
            bad += 1
            print(what + "device error", got, flush=True)
            continue
        got, step = got.reshape(x.shape), cal["y" if scaled else "unit"][0]
        ref = x / np.sqrt((x.astype(np.float64) ** 2).mean(-1, keepdims=True) + eps)
        ref = ref if g is None else ref * g
        var = (x.astype(np.float64) ** 2).mean(-1, keepdims=True) + eps
        # one step of the root or the variance moves a row with a small one by more
        slack = np.abs(ref) / step
        slack *= 1.5 * cal["rt"][0] / np.sqrt(var) + cal["var"][0] / var
        near = (np.abs(got - simulate(x, g, eps, cal)) / step / (1 + slack / 3)).max()
        far = np.abs(got - ref).max() / step
        ok = near < 4  # in steps, weighted by what one step upstream is worth
        bad += not ok
        print(
            f"{what}{near:.1f} weighted steps from the simulation, {far:.1f} "
            f"steps from the float result{'' if ok else '  WRONG'}",
            flush=True,
        )
    print(f"{len(shapes)} norms, {bad} bad")
    return 1 if bad else 0


def _device_softmax(count: int, seed: int) -> int:
    out = os.environ.get("AXERA_NORM_GEN_OUT", ".")
    rng, bad = np.random.default_rng(seed), 0
    for _ in range(count):
        rows, k, cores, _ = random_norm(rng)
        amp = 10 ** rng.uniform(-1, 1.5)
        x = (rng.uniform(-1, rng.uniform(0, 1), (rows, k)) * amp).astype(np.float32)
        ref = np.exp(x.astype(np.float64) - x.max(-1, keepdims=True))
        ref /= ref.sum(-1, keepdims=True)
        cal = {"a": minmax16(x), "y": minmax16(ref)}
        model = softmax_model(k, cal, rows, cores)
        got = _run(os.path.join(out, "softmax.axmodel"), model, {"a": x})
        what = f"softmax {rows} x {k}, {cores} core(s), range {np.ptp(x):.1f}: "
        if isinstance(got, str):
            bad += 1
            print(what + "device error", got, flush=True)
            continue
        got = got.reshape(x.shape)
        worst = (np.abs(got - simulate_softmax(x, cal)) / cal["y"][0]).max()
        rel = np.abs(got - ref).max() / ref.max()
        ok = worst < 3 and rel < 2e-3
        bad += not ok
        print(
            f"{what}{worst:.1f} steps from the simulation, {rel:.1e} of the "
            f"largest output from the float result"
            f"{'' if ok else '  WRONG'}",
            flush=True,
        )
    print(f"{count} softmaxes, {bad} bad")
    return 1 if bad else 0


def _device_binary(count: int, seed: int) -> int:
    path, bad = (
        os.path.join(os.environ.get("AXERA_NORM_GEN_OUT", "."), "binary.axmodel"),
        0,
    )
    rng = np.random.default_rng(seed)
    for _ in range(count):
        op, n = (
            str(rng.choice(["Add", "Mul"])),
            int(np.exp(rng.uniform(0, np.log(200000)))),
        )
        amp = 10 ** rng.uniform(-1, 1, 2)
        a, b = (
            (rng.uniform(-1, rng.uniform(0, 1), (1, n)) * s).astype(np.float32)
            for s in amp
        )
        ref = a.astype(np.float64) * b if op == "Mul" else a.astype(np.float64) + b
        cal = {"a": minmax16(a), "b": minmax16(b), "y": minmax16(ref)}
        try:
            model = binary_model(op, [1, n], cal)
        except ValueError as e:
            print(f"{op} {n}: refused: {e}", flush=True)
            continue
        got = _run(path, model, {"a": a, "b": b})
        if isinstance(got, str):
            bad += 1
            print(f"{op} {n}: device error {got}", flush=True)
            continue
        worst = np.abs(got - ref).max() / cal["y"][0]
        ok = worst < 4
        bad += not ok
        print(
            f"{op} {n}: largest error {worst:.1f} steps{'' if ok else '  WRONG'}",
            flush=True,
        )
    print(f"{count} ops, {bad} bad")
    return 1 if bad else 0


def main(argv: list[str]) -> int:
    if len(argv) >= 2 and argv[0] == "device":
        return _device_norms([tuple(int(v) for v in a.split(",")) for a in argv[1:]])
    if len(argv) == 3 and argv[0] == "random":
        rng = np.random.default_rng(int(argv[2]))
        return _device_norms([random_norm(rng) for _ in range(int(argv[1]))])
    if len(argv) == 3 and argv[0] == "random-binary":
        return _device_binary(int(argv[1]), int(argv[2]))
    if len(argv) == 3 and argv[0] == "random-softmax":
        return _device_softmax(int(argv[1]), int(argv[2]))
    print("usage: norm_gen.py device ROWS,K[,CORES[,G]] ...   (needs AXCL_LXD_VM)")
    print("       norm_gen.py random COUNT SEED")
    print("       norm_gen.py random-binary COUNT SEED")
    print("       norm_gen.py random-softmax COUNT SEED")
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
