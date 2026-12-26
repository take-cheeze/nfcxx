"""Generate an AX650 linear layer (``y = x @ w``, constant ``w``) with no template.

``build_model(w, s_x, zp_x, s_y, zp_y)`` returns the compiled model of
``MatMul(x [rows, k], w [k, n])`` from the weights and the calibration alone: the
five engine queues, ``npu_params``, the MCode blob and the model wrapper are
all computed. No Pulsar2 build of the shape (or of any shape) is read.
``linear_emit.py`` needs one native build per shape for the queues; this
module replaces that (``docs/notes/axera-linear-templateless.md``).

Range (``ValueError`` outside it)
---------------------------------

* ``577 <= k <= 16384`` (checked up to 10240), ``1 <= n <= 262144`` (checked
  up to 10240 on the card), 1 to 128 rows. Smaller ``k`` uses other weight
  layouts; not generated.
* One core (NPU1) or three (NPU3); 8-bit weights; 8-bit ``x`` and ``y``, or
  16-bit ones (``bits=16``, then from ``k = 1``).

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

The outputs are cut into chunks of 32, the inputs into segments of at most
1120 (the first holds the remainder; ``linear_emit.wide_segments``; 1152 padded
inputs stay one segment). A chunk
is ``G`` bytes of ``npu_params``: per segment 16 weight rows, then a 256-byte
requantization block.

* Copy engines (queues 4 and 3) load the chunks, one job per segment, from
  ``npu_params`` into the weight region. With an even chunk count engine 4
  takes the first half and engine 3 the second; with an odd count they
  alternate, engine 4 first.
* Matrix engine 1 computes the chunks of copy engine 4, matrix engine 0 those
  of copy engine 3. Per chunk and segment: load the requantization block, load
  the weight rows, compute. With several segments the first compute leaves 32
  sums (128 bytes) in a scratch buffer, the later ones add to them, and the
  last one writes the 32 outputs.
* A staged compute is launched together with the next weight load, the last
  one alone. The first segment's compute of a several-segment chunk is
  launched alone at once.
* The main engine (queue 2) runs PARAM, QUANT (x to 8 bits), PARAM, DEQUANT.
* ``x`` or ``y`` of more than 65536 elements is converted in four jobs. Their
  byte offsets follow the weights in ``npu_params``.
* With several rows a matrix job computes all rows of a chunk at once: the
  sizes in its registers grow with the rows and the row strides are set. A
  chunk's sums take 128 bytes a row.
* Buffers of at most 1024 bytes live in the scratch window; a larger ``x`` or
  ``y`` is placed in the weight region.
* ``k`` is rounded up to a multiple of 32 for the matrix engines; padded
  inputs and outputs have zero weights.

16-bit activations
------------------

The same program with half as many inputs in a weight block, input segments of
544 (the first at most 576) and widths padded to 16. A last chunk that needs 16
outputs or fewer has only 16; the card stops a run with 32 there. The counts
below are of the 8-bit layer; the 16-bit ones are in the note.

Three cores
-----------

The same engines per core, 15 queues, and 11.5 MB of memory that all share.
As in the native builds two copy engines load all weights and any engine can
wait for any other. Chunk ``c`` is loaded by copy engine ``c % 2`` and computed
by matrix engine ``c % 6``; ``x`` and ``y`` are converted in three jobs, one per
core. The order is the generator's own; the layout is always the ring one.

Where the generator follows Pulsar2 and where it does not
---------------------------------------------------------

Everything was read off native Pulsar2 7.0-lite builds (AX650, MinMax),
by comparing builds and by runs on the card; nothing comes from Pulsar2's code.

* **One segment, weights fit the region** (``k <= 1152``; about 3.1 MB, e.g.
  one row at ``k = 1024``, ``n <= 2848``): the model is Pulsar2's. 135 of 136
  native builds of this kind (123 with one row, 12 with 2 to 128) are
  reproduced in every record of every queue, ``npu_params`` and the wrapper.
  Of the files 40 are equal byte for byte; the others differ in LZ77 choices
  and in the order of queue 0's slot table, which varies between native
  builds. The exception (96 x 768 x 96) computes its rows in two halves.
* **Several segments, weights fit**: Pulsar2's scheduler picks the job order
  and the ``a4`` delays from a cycle model that is not reproduced. The
  generator always goes chunk by chunk and writes no delay. Of 31 native
  builds the queues of 6 are equal, of 15 equal apart from the delays, and 10
  have another job order or layout.
* **Weights larger than the region**: the generator's own layout (18 native
  builds, none equal). ``x``, a large ``y`` and the sums come first, then
  ``ring`` slots of one chunk pair each. A copy job that loads into a used
  slot first waits for a signal that the matrix engine gives when the slot's
  chunk has been computed.
* **Three cores**: own schedule (11 native builds).
* The weight table equals Pulsar2's in all 196 native builds. The conversion
  jobs' offsets differ in 6 one-core builds with 64 rows or more, where Pulsar2 orders the
  four jobs differently or uses 8 or 16.
* **Delays are not needed for the result** in the one case tried: a 1024 x
  1024 layer gives the same output bits on the card with the fitted delays,
  without them and with 400.

On an AX8850, 51 generated layers (40 on one core, 11 on three) were compared
with the native build of the same weights and calibration: all outputs are
bit-identical (``linear_sweep.py device``), at the same speed within the noise.
60 random shapes (``linear_gen.py random``: widths up to 10240, 1 to 128 rows,
one or three cores) are all within 2.5 output steps of the float product.

Marked ``FITTED`` in the code, with what they were fitted on:

* the two ``a4`` delays of a one-segment layer (``4 * rows - 55`` and
  ``4 * rows - 19``), from 9 to 16 weight-row blocks;
* which chunks each copy engine takes for an odd count (one core);
* one mode bit, set when a chunk's outputs are no multiple of 64 bytes. An
  earlier reading of it fitted every native build at hand and was wrong; the
  card stopped the run;
* the constants of each unit that no build varies (most of the registers).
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
SCRATCH_BYTES = 0x8000  # the scratch window; the weight region is all memory below it
MEMORY = {1: 0x2F7000, 3: 0xAF7000}  # cores -> address of the scratch window
#: engine kinds of the queues, in queue order
KINDS = {1: [0, 0, 2, 1, 4], 3: [0] * 6 + [2] * 3 + [1] * 3 + [4] * 3}
K_MIN, K_MAX = {8: 577, 16: 1}, 16384
LAUNCH = 0x1000000
ROWS_MAX = 128
SPLIT_3 = 4096  # own choice: smaller tensors are converted by one core
STEPS_OK = 2.0  # output steps a run may differ from the product of the rounded values
IO_JOB = 65536  # elements in one run of a QUANT or DEQUANT job (native builds)


def r32(v: int) -> int:
    return -(-v // 32) * 32


def pitch(width: int, bits: int = 8) -> int:
    """``width`` rounded up so that a row of values is a multiple of 32 bytes."""
    return r32(width * bits // 8) * 8 // bits


def sig(engine: int, k: int) -> int:
    return gs.sync_signal(engine, k)


def wait(engine: int, k: int) -> int:
    return gs.sync_wait(engine, k)


def _zero(first: int, last: int) -> dict[int, int]:
    return dict.fromkeys(range(first, last + 1, 16), 0)


def _fill(first: int, last: int, v: int) -> dict[int, int]:
    return dict.fromkeys(range(first, last + 1, 16), v)


class Queue:
    """One engine queue: records ``(verb, 0, register, value)``. ``engine`` is
    its kind (a key of ``STROBE``), whatever the core."""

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


def io_jobs(
    width: int, rows: int, cores: int = 1, bits: int = 8
) -> list[tuple[int, int, int]]:
    """``(first element, elements per run, runs)`` of each conversion job of a
    ``rows x width`` tensor. Up to ``IO_JOB`` elements are one job, more are
    four (Pulsar2 uses four, and 8 or 16 for the largest tensors). A job is one long run; if that is over
    ``IO_JOB`` elements, or the rows are padded, it is one run per row. On three cores a
    tensor over ``SPLIT_3`` elements is three jobs, one per core."""
    total, limit, al = width * rows, IO_JOB * 8 // bits, 256 // bits
    if cores == 3 and total > SPLIT_3:
        if rows < 3:
            step = pitch(-(-total // 3), bits)
            if width % al == 0 or rows == 1:
                if step > IO_JOB:
                    raise ValueError(f"{width} elements are too many to convert")
                return [(i, min(step, total - i), 1) for i in range(0, total, step)]
        step = -(-rows // 3)
        jobs = [(i * width, min(step, rows - i)) for i in range(0, rows, step)]
        return [_job(at, width, r, bits) for at, r in jobs]
    if total <= limit:
        return [(0, width, rows) if width % al else (0, total, 1)]
    if rows == 1:
        step = pitch(-(-total // 4), bits)
        if step > IO_JOB:
            raise ValueError(f"a row of {width} elements is too long to convert")
        return [(i, min(step, total - i), 1) for i in range(0, total, step)]
    step = -(-rows // 4)
    jobs = [(i * width, min(step, rows - i)) for i in range(0, rows, step)]
    return [_job(at, width, r, bits) for at, r in jobs]


def _job(at: int, width: int, rows: int, bits: int) -> tuple[int, int, int]:
    whole = width * bits % 256 == 0 and rows * width <= IO_JOB
    return (at, rows * width, 1) if whole else (at, width, rows)


class Plan:
    """Chunks and buffers of the ``k x n`` layer for ``rows`` input rows."""

    def __init__(self, k: int, n: int, rows: int = 1, cores: int = 1, bits: int = 8):
        if bits not in K_MIN:
            raise ValueError(f"linear layer {k}x{n}: bits must be 8 or 16")
        if not K_MIN[bits] <= k <= K_MAX:
            raise ValueError(
                f"linear layer {k}x{n}: only {K_MIN[bits]} <= k <= {K_MAX} is "
                f"generated for {bits}-bit inputs"
            )
        if n < 1:
            raise ValueError(f"linear layer {k}x{n}: no outputs")
        if not 1 <= rows <= ROWS_MAX:
            raise ValueError(f"linear layer {k}x{n}: rows must be in 1..{ROWS_MAX}")
        self.k, self.n, self.R = k, n, rows
        self.bits, self.B = bits, bits // 8  # B: bytes of a value of x or y
        self.K = pitch(k, bits)  # the matrix engines work on rows of whole 32 bytes
        self.N = pitch(n, bits)
        #: inputs in one 72-byte block of a weight row
        self.block = 72 // self.B
        layout = le.wide_layout if bits == 8 else le.u16_layout
        pairs, self.seg_off, self.G = layout(self.K)
        self.S = len(pairs)  # input segments (the first is the remainder)
        self.seg_in = [2 * q for q in pairs]
        row = le._row_bytes if bits == 8 else le._u16_row_bytes
        self.seg_len = [16 * row(q) + 256 for q in pairs]
        self.seg_x = [sum(self.seg_in[:i]) for i in range(self.S)]
        self.C = -(-n // 32)
        if cores not in MEMORY:
            raise ValueError(f"linear layer {k}x{n}: cores must be 1 or 3")
        self.cores = cores
        self.base, self.end = MEMORY[cores], MEMORY[cores] + SCRATCH_BYTES
        # engine numbers: matrix, main and copy engines (see ``KINDS``)
        self.main = [2] if cores == 1 else [6, 7, 8]
        if cores == 1:
            # matrix engine 1 computes what copy engine 4 loads, 0 what 3 loads.
            # FITTED for an odd count (n = 96, 160; held out: 224, 352, 608 and others)
            half = -(-self.C // 2)
            chunks = {
                4: list(range(0, self.C, 2) if self.C % 2 else range(half)),
                3: list(range(1, self.C, 2) if self.C % 2 else range(half, self.C)),
            }
            self.loads, self.work = chunks, {1: chunks[4], 0: chunks[3]}
        else:
            # two copy engines feed six matrix engines, chunk by chunk
            self.loads = {12: list(range(0, self.C, 2)), 13: list(range(1, self.C, 2))}
            self.work = {
                m: list(range(i, self.C, 6)) for i, m in enumerate((4, 5, 2, 3, 0, 1))
            }
        # chunk -> (its copy or matrix engine, its place in the engine's list)
        self.loaded = {
            c: (e, i) for e, cs in self.loads.items() for i, c in enumerate(cs)
        }
        self.computed = {
            c: (e, i) for e, cs in self.work.items() for i, c in enumerate(cs)
        }
        self.x_jobs, self.y_jobs = (io_jobs(v, rows, cores, bits) for v in (k, n))
        if self.C * self.S > 0xFFFF:
            raise ValueError(f"linear layer {k}x{n}: more than 65535 signals")
        self.ring = 0  # chunk pairs held at once when the region is reused (0: all fit)
        if cores != 1 or not self._bump_layout():
            self._ring_layout()

    def outs(self, c: int) -> int:
        """Outputs of chunk ``c``: 32, or 16 for a last 16-bit chunk that needs no
        more (the card stops a run with 32 there)."""
        return min(32, self.N - 32 * c) if self.bits == 16 else 32

    def part(self, c: int, sg: int) -> tuple[int, int]:
        """``(offset in npu_params, bytes)`` of segment ``sg`` of chunk ``c``."""
        o = self.outs(c)
        return c * self.G + self.seg_off[sg] * o // 32, self.seg_len[sg] * o // 32

    def _start(self) -> None:
        self._off, self._scratch = 0, self.base
        self.param_x = self._alloc(4 * len(self.x_jobs))
        self.x = self._alloc(self.B * self.K * self.R, self.B * self.k * self.R)

    def _alloc(self, size: int, rule: int | None = None) -> int:
        """Bump allocation: at most 1024 bytes in the scratch window, more in
        the weight region."""
        size = r32(size)
        if (size if rule is None else rule) > 1024:
            at, self._off = self._off, self._off + size
        else:
            at, self._scratch = self._scratch, self._scratch + size
        return at

    def _alloc_y(self) -> None:
        self.y = self._alloc(self.B * self.N * self.R, self.B * self.n * self.R)

    def _fits(self) -> bool:
        return self._off <= self.base and self._scratch <= self.end

    def _bump_layout(self) -> bool:
        """Every buffer at its own address, in load order; False if too large."""
        self._start()
        self.dst, self.acc = {}, {}
        for i in range(len(self.loads[4])):
            pair = [self.loads[e][i] for e in (4, 3) if i < len(self.loads[e])]
            for sg in range(self.S):
                for c in pair:
                    self.dst[(c, sg)] = self._off
                    self._off += r32(self.part(c, sg)[1])
                    if sg == 0 and self.S > 1:
                        self.acc[c] = self._alloc(128 * self.R)
                    if (c, sg) == (0, self.S - 1):
                        self._alloc_y()
        self.param_y = self._alloc(4 * len(self.y_jobs))
        return self._fits()

    def _ring_layout(self) -> None:
        """Own layout for a layer that does not fit: x, a large y and two
        accumulators per engine first, then ``ring`` slots of one chunk pair
        each, reused in turn."""
        self._start()
        self._alloc_y()
        self.param_y = self._alloc(4 * len(self.y_jobs))
        sums = {m: [] for m in self.work}
        for _ in range(2 if self.S > 1 else 0):
            for m in sorted(sums, reverse=True):
                sums[m].append(self._alloc(128 * self.R))
        self.ring = (self.base - self._off) // (2 * self.G)
        # a chunk is computed when its engine loads the next one, so a copy engine
        # must be able to hold one chunk more than the matrix engines it feeds
        need = min(len(self.work) // 2 + 1, max(map(len, self.loads.values())))
        if self.ring < max(need, 1) or not self._fits():
            raise ValueError(
                f"linear layer {self.k}x{self.n}, {self.R} rows: too few chunk pairs "
                "fit the weight region"
            )
        self.dst, self.acc = {}, {}
        pair = sorted(self.loads, key=lambda e: self.loads[e] or [self.C])
        for i in range(len(self.loads[pair[0]])):
            at = self._off + (i % self.ring) * 2 * self.G
            for sg in range(self.S):
                for e in pair:
                    if i < len(self.loads[e]):
                        self.dst[(self.loads[e][i], sg)] = at
                    at += self.seg_len[sg]
        if self.S > 1:
            for c, (m, i) in self.computed.items():
                self.acc[c] = sums[m][i % 2]

    def freed(self, m: int) -> int:
        """Chunks of matrix engine ``m`` whose slot is loaded again later: it
        signals each of them (the first ones of its list) when it is computed."""
        if not self.ring:
            return 0
        last = {e: len(cs) - self.ring for e, cs in self.loads.items()}
        return sum(self.loaded[c][1] < last[self.loaded[c][0]] for c in self.work[m])

    def final(self, engine: int) -> int:
        """The last signal of an engine."""
        if engine in self.loads:
            return len(self.loads[engine]) * self.S + 1
        if engine in self.work:
            return self.freed(engine) + (2 if self.work[engine] else 1)
        if engine in self.main:
            return self.main_signals(self.main.index(engine))[-1]
        return 1

    def main_signals(self, i: int) -> list[int]:
        """Signals of the ``i``-th main engine: x parameters loaded (engine 0 of
        several), x converted, y parameters loaded (engine 0 of several), end."""
        if self.cores == 1:
            return [0, 1, 0, 2]
        return [1, 2, 3, 4] if i == 0 else [0, 1, 0, 2]


def copy_queue(e: int, p: Plan) -> list[tuple]:
    kind = 3 if KINDS[p.cores][e] == 1 else 4
    q = Queue(kind)
    q.raw(A7, 0xA00, 0)
    chunks = p.loads.get(e, [])
    if not chunks:
        q.raw(A2, 0, sig(e, 1))
        return q.pad()
    for job in range(len(chunks) * p.S):
        i, sg = divmod(job, p.S)
        if p.ring and i >= p.ring:  # the slot's last chunk must have been computed
            m, place = p.computed[chunks[i - p.ring]]
            q.raw(A2, 0, wait(m, place + 1))
        c = chunks[i]
        (src, ln), dst = p.part(c, sg), p.dst[(c, sg)]
        ln -= 1
        if kind == 4:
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
        q.raw(A2, 0, sig(e, job + 1))
    q.raw(A2, 0, sig(e, p.final(e)))
    return q.pad()


def load_requant(
    q: Queue, at: int, size: int, rows: int, whole: bool, four: bool = False, pieces=1
) -> None:
    """Load a requantization block of ``size`` bytes; ``rows``: 72-byte blocks of a
    weight row, ``whole``: for 32 outputs, else 16. ``four``: of 4-bit weights, 32
    outputs in the place of 16. ``pieces`` of ``size`` bytes, each 64 after the last."""
    q.unit(
        0x10000,
        {0x240: size - 1, 0x250: 0, 0x260: at} | _zero(0x270, 0x2F0)
        | ({0x270: 64, 0x2B0: pieces - 1} if pieces > 1 else {}),
        a8=(0x250,),
    )
    mode = 0x40010 if four else 0x40018
    q.unit(0x2, {0x350: whole << 8 | (rows - 1), 0x360: 0, 0x370: mode})
    q.write(0x230, 0x10002)
    q.launch(0x2000000)


def stage_weights(
    q: Queue, at: int, size: int, rows: int, whole: bool, B: int, four: bool = False
) -> None:
    """Set up the load of ``size`` bytes of weight rows; the caller launches it."""
    q.unit(
        0x10000,
        {0x240: size - 1, 0x250: 0, 0x260: at} | _zero(0x270, 0x2F0),
        a8=(0x250,),
    )
    mode = 0x40054 if four else 0x4005B if B == 1 else 0x4005C
    q.unit(0x2, {0x350: whole << 4 | (rows - 1), 0x360: 0, 0x370: mode})


def stage_compute(
    q: Queue, kind: str, x: int, stride: int, ks: int, R: int, outs: int, B: int,
    zp_x: int, sums: int, y: int, y_width: int, y_stride: int, four: bool = False,
    packed: bool = True,
) -> None:  # fmt: skip
    """Set up the product of ``R`` rows of ``ks`` inputs (``stride`` bytes apart) and the
    loaded weights; the caller launches it. ``kind``: the only segment (F), the first
    (A), a middle (M) or the last (B). ``y_width``: outputs stored, of ``outs``.
    ``four``: 4-bit weights and 16-bit inputs, 32 outputs. The engine computes 32 at
    once but stores 64 bytes, so jobs that store sums (A, M) compute 2 x 32, of which
    the first 16 of each are stored. They read 2 x 32 as well, so sums lie 16 of 32
    apart, but for the last job, which reads 32 (``packed``)."""
    if four and (B, outs) != (2, 32):
        raise ValueError("4-bit weights need 16-bit inputs and 32 outputs")
    # bytes of the sums of a row that are read
    apart = 256 if four and kind == "M" else 4 * outs
    block, half, more = 72 // B, 36 // B, R - 1
    rows = -(-ks // block)  # 72-byte blocks of a weight row
    full = (ks % block) // half if ks % block else 2  # whole halves of the last
    partial = kind in "AM"
    # 32 outputs of 4-bit weights are as many bytes as 16 of 8-bit ones
    whole = outs == 32 and (partial or not four)
    # one bit is set when the outputs of all rows are not a multiple of 64
    # bytes; wrong, the card stops the run
    mode_4 = 0x03185 if partial else 0x0F185
    if B == 2:
        mode_4 = 0x02205 if four else 0x03205
    if not partial and B * outs * R % 64:
        mode_4 |= 0x40000
    q.unit(0x4, {0x390: mode_4 | (rows - 1 + 32 * whole) << 19})
    if kind in "FA":
        flat = kind == "F" and stride in (0, B * ks)  # rows without gaps
        q.unit(
            0x8000,
            {
                0xCC0: 0x1FF00,
                0xCD0: B * (ks * R if flat else ks) - 1,
                0xCE0: 0,
                0xCF0: x,
            }
            | _zero(0xD00, 0xD80)
            | ({} if flat else {0xD00: stride, 0xD40: more}),
            a8=(0xCE0,),
        )
    else:
        q.unit(
            0xC000,
            {0xBA0: 0xFE80, 0xBB0: B * ks - 1, 0xBC0: 0, 0xBD0: x}
            | _zero(0xBE0, 0xC60)
            | {0xBE0: stride, 0xC20: more}
            | {
                0xCC0: 0x101FE80,
                0xCD0: apart - 1,
                0xCE0: 0,
                0xCF0: sums,
                0xD00: apart if more else 0,
                0xD40: more,
                0xF40: 0,
                0xF50: 0,
            },
            a8=(0xBC0, 0xCE0),
        )
    mode = {"F": 0, "A": 0x1000000, "M": 0x9000000, "B": 0x8000000}[kind]
    if B == 2:
        mode = {"F": 0x3000000, "A": 0x6000000, "M": 0x6010000, "B": 0x3010000}[kind]
    q.unit(
        0x1,
        {
            0x380: (1 + whole) * rows * R - 1,
            0x3A0: 0x11000000 | (0 if kind in "FA" else more),
            0x3B0: (rows - 1 + 272 * whole) << 17 | (rows - 1) << 12 | more,
            0x3C0: whole << 24 | more,
            0x3D0: mode | zp_x,
            0x3E0: outs * R if partial else B * outs // 4,
            0x3F0: 0 if kind in "FA" else apart,
            0x400: (B * ks // 32 * R - 1) * 0x10001,
            0x410: 0x200000,
            0x420: (2 * full + 1) << 24 | (rows - 1) << 12 | more,
            0x430: (B * ks // 4) * 0x100001,
            0x440: (1 << B * (ks % half)) - 1,
            0x470: 0,
            0x480: 0x80 if kind in "FA" else 0x40,
            0x4D0: 0x76543210,
        },
    )
    if partial:
        out = {0x1040: 4 * outs * R - 1, 0x1050: 0, 0x1060: sums}
    else:
        out = {0x1040: B * y_width - 1, 0x1050: 0, 0x1060: y}
    out |= _zero(0x1070, 0x10F0)
    if more and not partial:
        out |= {0x1070: y_stride, 0x10B0: more}
    if four and partial and not packed:
        out |= {0x1040: 63, 0x1070: 128, 0x10B0: 2 * R - 1}
    q.unit(0x100000, out, a8=(0x1050,))


def matrix_queue(e: int, p: Plan, zp_x: int, slot_table=None) -> list[tuple]:
    """Matrix engine ``e``. ``slot_table``: the order of queue 0's final waits,
    one per other engine (per-build noise in native builds; any order is
    accepted)."""
    n, R, B = p.n, p.R, p.B
    stride = 0 if R == 1 else B * p.K  # of the rows of x
    chunks = p.work[e]
    q = Queue(0)
    q.raw(A7, 0xA00, 0)

    def tail():
        if e == 0:
            waits = [wait(o, p.final(o)) for o in range(1, len(KINDS[p.cores]))]
            if slot_table is not None:
                if sorted(slot_table) != sorted(waits):
                    raise ValueError("slot_table is not this layer's final waits")
                waits = list(slot_table)
            for w in waits:
                q.raw(A2, 0, w)
            q.raw(A2, 0, gs.SYNC_END)
        return q.pad()

    if not chunks:
        q.raw(A2, 0, sig(e, 1))
        return tail()
    S = p.S
    pending = False
    for job in range(len(chunks) * S):
        i, sg = divmod(job, S)
        chunk = chunks[i]
        c, place = p.loaded[chunk]
        ready = wait(c, place * S + sg + 1)
        ks = p.seg_in[sg]
        rows = -(-ks // p.block)  # 72-byte blocks of a weight row
        dst, ln = p.dst[(chunk, sg)], p.part(chunk, sg)[1]
        outs = p.outs(chunk)
        whole, rq = outs == 32, 8 * outs  # rq: bytes of the requantization block
        kind = "F" if S == 1 else "A" if sg == 0 else "B" if sg == S - 1 else "M"
        q.raw(A2, 0, ready)
        # the requantization block of this part of the chunk (its end)
        load_requant(q, dst + ln - rq, rq, rows, whole)
        if job == 0:
            q.raw(A2, 0, ready)
        if S == 1:
            # FITTED (rows 9..16): delays before the weight load of chunk 1 and of later chunks
            d = 4 * rows - 55 if i == 1 else 4 * rows - 19 if i > 1 else 0
            if d > 0:
                q.raw(A4, 0, d)
        # its weight rows
        stage_weights(q, dst, ln - rq, rows, whole, B)
        if pending:
            q.write(0x230, 0x11FF03)
            q.launch(0x3000000)  # this load and the compute staged before it
            pending = False
            if sg == 0 and i - 1 < p.freed(e):
                q.raw(A2, 0, sig(e, i))  # chunk i - 1 is computed: its slot is free
        else:
            q.launch(0x2000000)
        if job == 0:
            for j, m in enumerate(p.main):  # x is converted
                if j < len(p.x_jobs):
                    q.raw(A2, 0, wait(m, p.main_signals(j)[1]))
        # stage the compute of this part
        stage_compute(
            q, kind, p.x + B * p.seg_x[sg], stride, ks, R, outs, B, zp_x,
            p.acc.get(chunk, 0), p.y + B * 32 * chunk, min(32, n - 32 * chunk), B * p.N,
        )  # fmt: skip
        if kind == "A" and R == 1 and B == 1:
            q.write(0x230, 0x108001)
            q.launch(0x1000000)
        else:
            pending = True
    q.write(0x230, 0x108001 if S == 1 else 0x10C001)
    q.launch(0x1000000)
    q.raw(A2, 0, sig(e, p.freed(e) + 1))
    q.raw(A2, 0, sig(e, p.freed(e) + 2))
    return tail()


def main_queue(
    me: int, p: Plan, lane_x: int, zp_x: int, lane_y: int, zp_y: int
) -> list[tuple]:
    """The ``me``-th main engine: PARAM, QUANT, PARAM, DEQUANT. With several
    cores each converts its share, engine 0 loads the parameters for all.
    ``lane_x`` and ``lane_y`` are the bits of
    ``float32(1 / s_x)`` and ``float32(s_y)``."""
    k, n, B = p.k, p.n, p.B
    q = Queue(2)
    q.raw(A7, 0xA00, 0)

    def param(slot: int, off: int, dst: int, words: int) -> None:
        q.unit(
            0x600,
            {0x280: 0x100, 0x3B0: 0x1001FC80, 0x3C0: 3, 0x3D0: slot}
            | _zero(0x3E0, 0x460)
            | {0x470: 0x1E00, 0x9C0: 0x6C0000, 0x4D0: 0x1403FC80, 0x4E0: 4 * words - 1}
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
            {0x710: 4 * words - 1, 0x720: 0, 0x730: dst} | _zero(0x740, 0x7C0),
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

    def a7(buffer: int, j: int):  # word j of a PARAM buffer
        return (A7, 0x100 + 0x200 * j, 0x80 + buffer // 0x20)

    def rows_of(regs: tuple[int, int], stride: int, rows: int) -> dict[int, int]:
        return {regs[0]: stride, regs[1]: rows - 1} if rows > 1 else {}

    nx, ny, cores = len(p.x_jobs), len(p.y_jobs), len(p.main)
    self_x = [j for j in range(nx) if j % cores == me]
    self_y = [j for j in range(ny) if j % cores == me]
    engine, first = p.main[me], p.main[0]
    s_px, s_x, s_py, s_end = p.main_signals(me)
    if me and not self_x and not self_y:
        q.raw(A2, 0, sig(engine, s_x))
        q.raw(A2, 0, sig(engine, s_end))
        return q.pad()
    off = gs.param_offset(nx + ny, sum(p.part(p.C - 1, p.S - 1)), 0)
    if me == 0:
        param(gs.slot_param(0), off, p.param_x, nx)
        if s_px:
            q.raw(A2, 0, sig(engine, s_px))
    elif self_x:
        q.raw(A2, 0, wait(first, p.main_signals(0)[0]))
    # QUANT: the graph input x (float32) to 8 bits
    for j in self_x:
        start, width, rows = p.x_jobs[j]
        at = p.x + B * (start // k * p.K if rows > 1 or width == k else start)
        q.unit(
            0x100,
            {0x280: 0x80, 0x290: 0x1003FD00, 0x2A0: 4 * width - 1, 0x2B0: 1}
            | {0x2C0: 0x10 + j}
            | _zero(0x2D0, 0x340)
            | rows_of((0x2D0, 0x310), 4 * k, rows)
            | {0x350: 0x1E00, 0x930: 0},
            a8=(0x2B0, 0x2C0),
            before=(0x2C0, a7(p.param_x, j)),
        )
        a70 = 7 if width % 8 == 0 else width - 1
        q.unit(0x1, core(lane_x, 0xA, a70, zp_x, 0, 2 * B, width))
        q.unit(
            0x100000,
            {0x710: B * width - 1, 0x720: 0, 0x730: at}
            | _zero(0x740, 0x7C0)
            | rows_of((0x740, 0x780), B * p.K, rows),
            a8=(0x720,),
        )
        q.write(0x160, 0x100101)
        q.launch()
    q.raw(A2, 0, sig(engine, s_x))
    if me == 0:
        param(gs.slot_param(1), off + 4 * nx, p.param_y, ny)
        if s_py:
            q.raw(A2, 0, sig(engine, s_py))
    elif self_y:
        q.raw(A2, 0, wait(first, p.main_signals(0)[2]))
    if self_y:
        for m in sorted(p.work):
            if p.work[m]:
                q.raw(A2, 0, wait(m, p.freed(m) + 1))
        for e in sorted(p.loads):
            if p.loads[e]:
                q.raw(A2, 0, wait(e, len(p.loads[e]) * p.S))
    # DEQUANT: 8 bits to the graph output y (float32)
    for j in self_y:
        start, width, rows = p.y_jobs[j]
        at = p.y + B * (start // n * p.N if rows > 1 or width == n else start)
        q.unit(
            0x100,
            {0x280: 0x80, 0x290: 0x3FD00, 0x2A0: B * width - 1, 0x2B0: 0, 0x2C0: at}
            | _zero(0x2D0, 0x340)
            | rows_of((0x2D0, 0x310), B * p.N, rows)
            | {0x350: 0, 0x930: 0},
            a8=(0x2B0,),
        )
        a70 = 32 // B - 1 if width % (32 // B) == 0 else width - 1
        q.unit(0x1, core(lane_y, 2 * B, a70, 0, zp_y, 0xA, width))
        q.unit(
            0x100000,
            {0x710: 4 * width - 1, 0x720: 3, 0x730: 0x10 + j}
            | _zero(0x740, 0x7B0)
            | rows_of((0x740, 0x780), 4 * n, rows)
            | {0x7C0: 0x600},
            a8=(0x720, 0x730),
            before=(0x730, a7(p.param_y, j)),
        )
        q.write(0x160, 0x100101)
        q.launch()
    q.raw(A2, 0, sig(engine, s_end))
    return q.pad()


def queues(
    k, n, lane_x, zp_x, lane_y, zp_y, slot_table=None, rows=1, cores=1, bits=8
) -> list[list[tuple]]:
    """The engine queues (5 or 15) of the ``k x n`` layer, as record tuples."""
    p = Plan(k, n, rows, cores, bits)
    out = []
    for e, kind in enumerate(KINDS[cores]):
        if kind == 0:
            out.append(matrix_queue(e, p, zp_x, slot_table if e == 0 else None))
        elif kind == 2:
            me = p.main.index(e)
            out.append(main_queue(me, p, lane_x, zp_x, lane_y, zp_y))
        else:
            out.append(copy_queue(e, p))
    return out


def segment_bytes(recs) -> bytes:
    return b"".join(
        bytes([v, x, r & 0xFF, r >> 8]) + val.to_bytes(4, "little")
        for v, x, r, val in recs
    )


def params(
    w: np.ndarray,
    s_x: float,
    zp_x: int,
    s_y: float,
    zp_y: int,
    rows: int = 1,
    cores: int = 1,
    bits: int = 8,
) -> bytes:
    """``npu_params``: the weight table (inputs and outputs padded to
    multiples of 32 with zero weights: code 128, requantization bias and
    multiplier 0 for a padded output), then five copies of the byte offsets of
    the conversion jobs in ``x`` and ``y`` (one zero each when nothing is split)."""
    codes, s_w = le.weight_codes(w)
    bias, m = le._requant_f64(codes, s_w, s_x, zp_x, s_y, zp_y)
    n, k = codes.shape
    codes = np.pad(
        codes, ((0, r32(n) - n), (0, pitch(k, bits) - k)), constant_values=128
    )
    bias, m = np.pad(bias, (0, r32(n) - n)), np.pad(m, (0, r32(n) - n))
    jobs = io_jobs(k, rows, cores, bits) + io_jobs(n, rows, cores, bits)
    starts = [4 * first for first, _, _ in jobs]
    tail = np.array(starts * 5, "<u4").tobytes()
    if bits == 8:
        return le._wide_table(codes, bias, m).tobytes() + tail
    table = le._u16_table(codes, bias, m)
    if 0 < pitch(n, 16) % 32:
        # a last chunk of 16 outputs: the first half of each 72-byte block and of
        # the biases and multipliers
        segs, offs, size = le.u16_layout(codes.shape[1])
        last, short = table[-size:], []
        for pairs, at in zip(segs, offs, strict=True):
            end = at + 16 * le._u16_row_bytes(pairs)
            short.append(last[at:end].reshape(-1, 2, 36)[:, 0].reshape(-1))
            short.append(last[end : end + 256].reshape(2, 2, 64)[:, 0].reshape(-1))
        table = np.concatenate([table[:-size], *short])
    return table.tobytes() + tail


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
    rows: int = 1,
    cores: int = 1,
    bits: int = 8,
) -> onnx.ModelProto:
    """The compiled model of ``y = x @ w`` for float weights ``w [in, out]``
    and the affine 8-bit quantization of ``x [rows, in]`` and ``y [rows, out]``."""
    w = np.asarray(w, np.float32)
    if w.ndim != 2:
        raise ValueError(f"expected weights [in, out], got {w.shape}")
    k, n = w.shape
    zp_x, zp_y = int(zp_x), int(zp_y)
    top = (1 << bits) - 1
    if not (0 <= zp_x <= top and 0 <= zp_y <= top):
        raise ValueError(f"zero points x={zp_x}, y={zp_y}: both must be in 0..{top}")
    if not (s_x > 0 and s_y > 0):
        raise ValueError(f"scales must be positive: x={s_x}, y={s_y}")
    lane_x = gs._f32bits(1 / np.float32(s_x))
    lane_y = gs._f32bits(s_y)
    segs = [
        segment_bytes(r)
        for r in queues(k, n, lane_x, zp_x, lane_y, zp_y, slot_table, rows, cores, bits)
    ]
    par = params(w, s_x, zp_x, s_y, zp_y, rows, cores, bits)
    ins, outs, syms = gs.io_tables([(x, 4 * k * rows)], [(y, 4 * n * rows)], len(par))
    kinds = KINDS[cores]
    comp = [
        kind != 4 and not gs.is_stub(gs.records(r), e)
        for e, (kind, r) in enumerate(zip(kinds, segs, strict=True))
    ]
    comp[0] = True
    blob = gs.build_blob(
        {
            "x1": 1,
            "x2": 2,
            "inputs": ins,
            "outputs": outs,
            "n_extra": 0,
            "name": "subgraph_npu_0_b1",
            "json": "{}",
            "kinds": kinds,
            "comp": comp,
            "streams": [suc.encode(r) if c else r for r, c in zip(segs, comp)],
            "g0": MEMORY[cores] + SCRATCH_BYTES,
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
        outputs_info=json.dumps({y: ["FP32", [rows, n]]}),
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
        [vi(x, TensorProto.FLOAT, [rows, k])],
        [vi(y, TensorProto.FLOAT, [rows, n])],
        [u8("npu_params", par), u8("npu_dyn_params", b""), u8(NEU, blob)],
    )
    g.value_info.extend(
        [
            vi("npu_params", TensorProto.UINT8, [len(par)]),
            vi("npu_dyn_params", TensorProto.UINT8, [0]),
            vi(x, TensorProto.FLOAT, [rows, k]),
            vi(NEU, TensorProto.UINT8, [len(blob)]),
            vi(y, TensorProto.FLOAT, [rows, n]),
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


def minmax(a: np.ndarray, bits: int = 8) -> tuple[float, int]:
    """Scale and zero point of the ``bits`` grid over ``[min(a, 0), max(a, 0)]``."""
    lo, hi = min(float(np.min(a)), 0.0), max(float(np.max(a)), 0.0)
    top = (1 << bits) - 1
    s = (hi - lo) / top
    return s, int(np.clip(round(-lo / s), 0, top))


def random_shape(rng, bits: int = 8) -> tuple[int, ...]:
    """``(k, n, rows, cores, bits)`` with odd and round widths, small ones more often."""
    while True:
        k = int(np.exp(rng.uniform(np.log(K_MIN[bits]), np.log(10240))))
        n = int(np.exp(rng.uniform(0, np.log(10240))))
        rows = int(np.exp(rng.uniform(0, np.log(ROWS_MAX + 1))))
        k, n = (r32(v) if rng.random() < 0.4 else v for v in (k, n))
        if k * n <= 8_000_000:
            return k, n, rows, int(rng.choice([1, 3])), bits


def _device(shapes: list[tuple[int, ...]]) -> int:
    """Run generated layers on the card (``AXCL_LXD_VM``) against the float product."""
    import pulsar2_docker as pd

    out, bad = os.environ.get("AXERA_LINEAR_GEN_OUT", "."), 0
    path = os.path.join(out, "linear_gen.axmodel")
    for shape in shapes:
        k, n, rows, cores, bits = (*shape, *(1, 1, 8)[len(shape) - 2 :])
        rng = np.random.default_rng(k * 100003 + n)
        w = (rng.standard_normal((k, n)) * 0.05).astype(np.float32)
        x = rng.uniform(-2, 3, (rows, k)).astype(np.float32)
        ref = x @ w
        cal = (*minmax(x, bits), *minmax(ref, bits))
        # the product the card should give: rounded input, rounded weights
        codes, s_w = le.weight_codes(w)
        step = np.float64(np.float32(cal[0]))
        q = np.clip(np.round(x / step) + cal[1], 0, (1 << bits) - 1) - cal[1]
        want = (q @ (np.asarray(codes, np.float64) - 128).T) * step * s_w
        s_y, zp_y = cal[2:]
        want = np.clip(want, -zp_y * s_y, ((1 << bits) - 1 - zp_y) * s_y)
        onnx.save(build_model(w, *cal, rows=rows, cores=cores, bits=bits), path)
        r = pd.run_on_device_with_inputs(path, {"x": x.tobytes()})
        what = f"{rows} x {k} x {n}, {cores} core(s), {bits} bits: "
        if r.error:
            bad += 1
            print(what + "device error", r.error[-200:], flush=True)
            continue
        got = np.frombuffer(r.outputs[0], np.float32).reshape(ref.shape)
        rms = float(np.sqrt(np.mean(ref**2)))
        worst = float(np.abs(got - want).max() / s_y)
        ok = worst < STEPS_OK
        bad += not ok
        err = float(np.sqrt(np.mean((got - ref) ** 2))) / rms
        print(
            f"{what}rms error {err:.4f} of the output's rms, at most {worst:.2f} "
            f"output steps from the rounded product{'' if ok else '  WRONG'}",
            flush=True,
        )
    print(f"{len(shapes)} shapes, {bad} bad")
    return 1 if bad else 0


def main(argv: list[str]) -> int:
    if len(argv) >= 2 and argv[0] == "device":
        return _device([tuple(int(v) for v in a.split(",")) for a in argv[1:]])
    if len(argv) in (3, 4) and argv[0] == "random":
        rng, bits = np.random.default_rng(int(argv[2])), int((*argv, 8)[3])
        return _device([random_shape(rng, bits) for _ in range(int(argv[1]))])
    print(
        "usage: linear_gen.py device K,N[,ROWS[,CORES[,BITS]]] ...   (needs AXCL_LXD_VM)"
    )
    print("       linear_gen.py random COUNT SEED [BITS]")
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
