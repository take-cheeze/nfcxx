"""Join generated operations into one AX650 program, with no template.

A ``Program`` holds one core's engine queues. Operations take and return ``Codes``,
16-bit codes in on-chip memory, so only ``load`` and ``store`` move float32 tensors::

    def f(p):
        x = p.load("x", (32, 2560), cal["x"], kind=UNSIGNED, shared=True)
        y = p.linear(p.rms(x, g, eps, cal), w, cal["y"])
        p.store("y", y)

    model = build(f, inputs, outputs, cores=3)

``f`` runs once per core. Tensors are of two sorts:

* ``shared``: all cores make the same calls in the same order; each computes its share
  (rows, or the outputs of a ``linear``), and waits for the others when the next
  operation needs more than that.
* private: every core works for itself and picks its work by ``p.core``.

Every operation takes ``into``: codes no longer needed, whose memory is used again.
See ``docs/notes/axera-joined-program.md``.
"""

from __future__ import annotations

import os
import sys
from typing import NamedTuple

import numpy as np

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

import graph_stitch as gs
import linear_emit as le
import linear_gen as lg
import matmul_gen as mg
import norm_gen as ng
from linear_gen import (
    A2,
    IO_JOB,
    KINDS,
    MEMORY,
    ROWS_MAX,
    SCRATCH_BYTES,
    sig,
    wait,
)  # fmt: skip

SIGNED, UNSIGNED, SHIFTED = "signed", "unsigned", "unsigned minus 32768"
RING = 0x180000  # bytes of weights a core holds at once, if there is room
#: the registers of tables, which jobs that use none ignore
TABLES = range(0x1050, 0x1A60)


class Codes(NamedTuple):
    """``[rows, width]`` 16-bit codes at ``at``, ``stride`` bytes from row to row.
    ``root``: the address of the buffer this is a part of."""

    at: int
    rows: int
    width: int
    stride: int
    scale: float
    zp: int
    kind: str
    shared: bool = False
    root: int = 0

    @property
    def size(self) -> int:
        return self.rows * self.stride

    @property
    def cal(self) -> tuple[float, int]:
        return self.scale, self.zp

    @property
    def dense(self) -> bool:
        return self.stride == 2 * ng.r16(self.width)

    def part(self, first: int, rows: int) -> Codes:
        """``rows`` rows from ``first`` on."""
        if not 0 <= first <= first + rows <= self.rows:
            raise ValueError(f"rows {first} to {first + rows} of {self.rows}")
        return self._replace(at=self.at + first * self.stride, rows=rows)

    def columns(self, first: int, width: int) -> Codes:
        """``width`` columns from ``first`` on, a multiple of 16."""
        if first % 16 or not 0 <= first < first + width <= self.width:
            raise ValueError(f"columns {first} to {first + width} of {self.width}")
        return self._replace(at=self.at + 2 * first, width=width)


class Planes(NamedTuple):
    """The high and low bytes of a ``[k, n]`` operand of a product."""

    k: int
    n: int
    turned: bool
    part: list  # per segment: transposed codes, high bytes, low bytes
    scale: float = 0.0


def _neutral() -> dict[int, int]:
    """What the main engine's registers hold after the PARAM and QUANT jobs that
    every model of one operation starts with."""
    q = ng.Main(2)
    q.param(gs.slot_param(0), 0, 0)
    q.quant(gs.slot_io(0), 0, 0, 1.0, 0, 16)
    return q.state


class _Main(mg.MatmulMain):
    """The generators' jobs and one more."""

    def recode(self, src, dst, s, zp, s_y, zp_y, kind, width, rows, stride, to) -> None:
        """Codes on another grid, or of another kind."""
        self.unit(
            0x100,
            {0x280: 0x80, 0x290: 0x3FD00, 0x2A0: 2 * width - 1, 0x2B0: 0, 0x2C0: src}
            | dict.fromkeys(range(0x2D0, 0x350, 0x10), 0)
            | ({0x2D0: stride, 0x310: rows - 1} if rows > 1 else {})
            | {0x350: 0, 0x930: 0},
            a8=(0x2B0,),
        )
        lane = ng.bits(np.float64(s) / np.float64(s_y))
        out = zp_y - 32768 if kind == SHIFTED else zp_y
        b50 = 4 if kind == UNSIGNED else 5
        self.unit(0x1, self._core(lane, 4, ng.vec(width), zp, out, b50, width))
        self._dst(2 * width, dst, to, rows)
        self._finish(0x100)


class JoinedMain(_Main):
    """A main engine whose jobs may follow each other in any order. A job inherits the
    registers it does not write. In the generators' own programs these hold what
    the jobs in front of it left there; here each is set back to ``_neutral`` first."""

    NEUTRAL = _neutral()
    #: jobs that alternate in the generators' own programs
    USUAL = frozenset({("high_bytes", "low_bytes"), ("low_bytes", "high_bytes")})
    JOBS = (
        "param", "quant", "quant_s16", "dequant_part", "high_bytes", "low_bytes", "mul",
        "divide_rows", "mean", "add", "sqrt", "softmax", "table", "recode",
    )  # fmt: skip

    def __init__(self, n_io: int):
        super().__init__(n_io)
        self.before, self.written = None, None

    def write(self, reg: int, val: int, a8: bool = False) -> None:
        if self.written is not None:
            self.written.add(reg)
        super().write(reg, val, a8)

    def launch(self, *args) -> None:
        super().launch(*args)
        if self.written is not None:  # a trial run needs no more than the first job
            raise _Launched

    def _run(self, name: str, *args, **kw) -> None:
        before, self.before = self.before, name
        job = getattr(super(), name)
        if before not in (None, name) and (before, name) not in self.USUAL:
            # what does the first job of this operation write itself?
            state, length, self.written = dict(self.state), len(self.out), set()
            try:
                job(*args, **kw)
            except _Launched:
                pass
            own, self.written = self.written, None
            self.state = state
            del self.out[length:]
            for reg in [t for t in state if t not in own and t not in TABLES]:
                self.write(reg, self.NEUTRAL.get(reg, 0))
        job(*args, **kw)


class _Launched(Exception):
    """Ends the trial run of an operation."""


def _wrap(name: str):
    return lambda self, *args, **kw: self._run(name, *args, **kw)


for _name in JoinedMain.JOBS:
    setattr(JoinedMain, _name, _wrap(_name))


class Image:
    """What the cores share: the tensors, the contents of ``npu_params`` and the
    shared memory. ``sizes``: its number of IO jobs, constant bytes and shared bytes, which
    the addresses depend on (``compile_queues`` finds them)."""

    def __init__(
        self, inputs, outputs, sizes=(0, 0, 0), tables=None, u16=(), ring=None
    ):
        self.shapes, self.u16 = dict([*inputs, *outputs]), u16
        self.ring = ring or RING
        self.names, self.sizes = list(self.shapes), sizes
        self.words, self.const, self.length, self.where = [], [], 0, {}
        self.common, self.labels = 0, {}
        self.tables = {} if tables is None else tables  # of weights, kept between runs

    def place(self, data: bytes) -> int:
        """The offset of constant bytes in ``npu_params``."""
        if data not in self.where:
            self.where[data] = self.length
            self.const.append(data + bytes(-len(data) % 64))
            self.length += len(self.const[-1])
        return self.where[data]


class _Memory(ng.Memory):
    """Small buffers go below the scratch window when that is full. ``used``: the ends
    of what has ever been taken below the window and in it."""

    def __init__(self, cores: int, low: int, high: int):
        super().__init__(cores, low, high)
        self.window, self.used = MEMORY[cores], (0, 0)

    def __call__(self, size: int) -> int:
        small = ng.r32(size) <= 1024
        if small and self.scratch + ng.r32(size) > self.end:
            at, self.at = self.at, self.at + ng.r32(size)
            if self.at > self.high:
                raise ValueError("the buffers do not fit the memory")
        else:
            at = super().__call__(size)
        self.used = max(self.used[0], self.at), max(self.used[1], self.scratch)
        return at

    def reused(self, at: int, used=None) -> bool:
        """Whether something may have been at ``at`` before (``used``: as of then)."""
        return at < (used or self.used)[at >= self.window]


class Program:
    """One core's queues and its share of the memory."""

    def __init__(self, image: Image, core: int = 0, cores: int = 1):
        self.image, self.core, self.cores = image, core, cores
        n_io, kinds = len(image.names), KINDS[cores]
        self.main = JoinedMain(n_io)
        self.turn, self.consts = ng.Copy(3, n_io), ng.Copy(4, n_io)
        self.e_main, self.e_turn, self.e_consts = (
            kinds.index(kind) + core for kind in (2, 1, 4)
        )
        self.mats = {2 * core + i: mg.Matrix(n_io) for i in (1, 0)}
        self.queues = {
            self.e_main: self.main, self.e_turn: self.turn, self.e_consts: self.consts
        } | self.mats  # fmt: skip
        self.common = 0  # shared bytes in use: the same on every core
        low = image.sizes[2]
        share = (MEMORY[cores] - low) // cores // 32 * 32
        self.mem = _Memory(cores, low + core * share, low + (core + 1) * share)
        part = SCRATCH_BYTES // cores // 32 * 32
        self.mem.scratch += core * part
        self.mem.end = self.mem.scratch + part
        self.seen, self.loaded = dict.fromkeys(self.queues, 0), {}
        self.word = self.mem(4)
        # a product still being computed: waits, the buffers it uses, memory marks
        self.open: tuple | None = None
        self.meets = 0
        # shared buffers written since the cores last met, by "rows" or "columns", and
        # those that other cores may still read
        self.fresh: dict[int, str] = {}
        self.read: set[int] = set()
        self.ring: tuple | None = None  # address, size
        self.held: list = []  # (first byte, end, engine, signal) of the ring's chunks
        self.head, self.turns = 0, 0
        self.coming: dict[int, int] = {}  # buffers a copy engine fills -> its signal
        self.known: dict = {}  # (waiting engine, engine) -> last signal waited for

    # -- signals -----------------------------------------------------------------

    def signal(self, e: int, queue) -> int:
        self.seen[e] += 1
        queue.raw(A2, 0, sig(e, self.seen[e]))
        return wait(e, self.seen[e])

    def _wait(self, e: int, w: int) -> None:
        """Engine ``e`` waits, unless it has waited for a later signal already."""
        of, k = w >> 20, w >> 4 & 0xFFFF
        if self.known.get((e, of), 0) < k:
            self.known[e, of] = k
            self.queues[e].raw(A2, 0, w)

    def _sync(self) -> None:
        """Wait for the last product and free its buffers."""
        if self.open:
            waits, _, (self.mem.at, self.mem.scratch) = self.open
            self.open = None
            last = {w >> 20: w for w in waits}  # an engine's last signal
            for w in last.values():
                self._wait(self.e_main, w)

    def meet(self) -> None:
        """Wait until every core has come this far."""
        self._sync()
        self.meets += 1
        if self.cores > 1:
            w = self.signal(self.e_main, self.main)
            self.image.labels[self.meets, self.core] = w
            for core in range(self.cores):
                if core != self.core:  # numbers of cores generated later: filled in
                    self.main.out.append((A2, 0, 0, (self.meets, core)))
        self.fresh, self.read = {}, set()

    def _use(self, x: Codes, how: str) -> None:
        """Before reading ``x``, if shared by ``rows`` (this core's) or ``all``."""
        self._arrived(x)
        if x.shared and self.fresh.get(x.root, how) != how:
            self.meet()

    def _arrived(self, x: Codes) -> None:
        if x.root in self.coming:
            self._wait(self.e_main, self.coming.pop(x.root))

    # -- memory ------------------------------------------------------------------

    def _new(self, into, rows, width, scale, zp, kind, shared=False) -> Codes:
        """Codes in new memory or in that of ``into``."""
        stride = 2 * ng.r16(width)
        if into is not None:
            self._arrived(into)
            if into.width == width:
                stride = into.stride
            if into.rows < rows or into.stride < stride or into.shared != shared:
                raise ValueError("the memory to use again is too small")
            if shared and into.root in self.read:
                self.meet()
            return Codes(into.at, rows, width, stride, scale, zp, kind, shared, into.root)  # fmt: skip
        if shared:
            at, self.common = self.common, self.common + ng.r32(rows * stride)
            self.image.common = max(self.image.common, self.common)
        else:
            at = self.mem(rows * stride)
        return Codes(at, rows, width, stride, scale, zp, kind, shared, at)

    def free(self, x: Codes) -> None:
        """Free ``x`` and all shared codes allocated after it."""
        if self.open or x.root in self.read or x.root in self.fresh:
            self.meet()
        self.common = x.root

    def constant(self, data: bytes) -> int:
        """The address of bytes that copy engine 4 loads at the start. They lie at the
        top of the memory, which no other buffer reaches. The main engine waits for
        them here; the matrix engines wait for a later signal of the main engine."""
        if data not in self.loaded:
            self.mem.high -= ng.r32(len(data))
            at = self.mem.high
            if at < self.mem.at:
                raise ValueError("the constants do not fit the memory")
            self._vacate(at, self.e_consts)
            self.consts.load(self.image.place(data), at, len(data))
            self.loaded[data] = at
            self._wait(self.e_main, self.signal(self.e_consts, self.consts))
        return self.loaded[data]

    def _vacate(self, at: int, *copies: int) -> None:
        """Before copy engines write from ``at`` up: if buffers were there, wait until
        the other engines are done with them."""
        if self.mem.reused(at):
            self._sync()
            w = self.signal(self.e_main, self.main)
            for e in copies:
                self._wait(e, w)

    # -- shares ------------------------------------------------------------------

    def share(self, rows: int) -> tuple[int, int]:
        """``(first, count)``: this core's rows of a shared tensor."""
        unit = 16 if rows >= 16 * self.cores else 1
        return mg.shares(rows, unit, self.cores)[self.core]

    def _mine(self, *tensors) -> list[Codes]:
        """This core's rows of shared codes, private codes as they are."""
        out = []
        for x in tensors:
            if x.shared:
                self._use(x, "rows")
                x = x.part(*self.share(x.rows))
            out.append(x)
        return out

    def _wrote(self, x: Codes, how: str = "rows") -> Codes:
        if x.shared:
            self.fresh[x.root] = how
        return x

    @staticmethod
    def _runs(*tensors):
        """``(byte offsets, width, rows)`` of jobs over codes of one shape."""
        x = tensors[0]
        if any((t.rows, t.width) != (x.rows, x.width) for t in tensors):
            raise ValueError("the operands have different shapes")
        if not x.rows:
            return []
        if all(t.dense for t in tensors):  # one run; the padding does no harm
            n = x.size // 2
            return [([2 * i] * len(tensors), min(IO_JOB, n - i), 1) for i in range(0, n, IO_JOB)]  # fmt: skip
        return [([0] * len(tensors), x.width, x.rows)]

    def _io(self, name: str, at: int, codes: Codes) -> tuple:
        """Load the offset of element ``at`` of tensor ``name`` for the next job."""
        image = self.image
        size = int(np.prod(image.shapes[name]))
        if not 0 <= at <= size - codes.rows * codes.width:
            raise ValueError(f"{name}: elements outside of {image.shapes[name]}")
        index = image.names.index(name)
        offset = gs.param_offset(*image.sizes[:2], len(image.words))
        self.main.param(gs.slot_param(index), offset, self.word)
        image.words.append(4 * at)
        r, w = codes.rows, codes.width
        if w % 16 == 0 and r * w <= IO_JOB and codes.dense:
            r, w = 1, r * w
        return gs.slot_io(index), self.word, r, w

    # -- operations --------------------------------------------------------------

    def load(
        self, name: str, shape, cal, at: int = 0, into=None, kind=SIGNED, shared=False
    ) -> Codes:
        """Elements ``at`` on of a float32 input, as codes ``[rows, width]``. With
        ``into`` it can run while a product is computed."""
        if kind == SIGNED and cal[1]:
            raise ValueError(f"{name}: signed codes have zero point 0")
        if into is None or self.open and into.root in self.open[1]:
            self._sync()
        out = self._new(into, *shape, *cal, kind, shared)
        first, x = 0, out
        if shared:
            first, rows = self.share(out.rows)
            x = out.part(first, rows)
        step = max(1, IO_JOB // x.width)
        for i in range(0, x.rows, step):
            y = x.part(i, min(step, x.rows - i))
            slot, word, r, w = self._io(name, at + (first + i) * x.width, y)
            if kind == SIGNED:
                self.main.quant_s16(slot, word, y.at, cal[0], w, r, y.width, y.stride)
            else:
                self.main.quant(slot, word, y.at, *cal, w, r, y.stride)
        return self._wrote(out)

    def fetch(self, name: str, shape, cal, at: int = 0, into=None, kind=SIGNED):
        """Elements ``at`` on of an input of 16-bit codes. Copy engine 4 brings them
        while the other engines work; the first operation that needs them waits."""
        if name not in self.image.u16:
            raise ValueError(f"{name}: not an input of 16-bit codes")
        rows, width = shape
        size = int(np.prod(self.image.shapes[name]))
        if width % 16 or not 0 <= at <= size - rows * width:
            raise ValueError(f"{name}: elements outside, or rows of no multiple of 16")
        if self.open and (into is None or into.root in self.open[1]):
            self._sync()  # new memory would be freed with the product's
        used = self.mem.used
        out = self._new(into, rows, width, *cal, kind)
        if not out.dense:
            raise ValueError(f"{name}: fetch needs memory without gaps")
        if into is not None or self.mem.reused(out.at, used):  # what was there is read
            self._wait(self.e_consts, self.signal(self.e_main, self.main))
        slot = self.consts.blob_slot
        self.consts.blob_slot = gs.slot_io(self.image.names.index(name))
        self.consts.load(2 * at, out.at, out.size)
        self.consts.blob_slot = slot
        self.coming[out.root] = self.signal(self.e_consts, self.consts)
        return out

    def store(self, name: str, x: Codes, at: int = 0) -> None:
        """Write unsigned codes to a float32 output, from element ``at`` on."""
        if x.kind != UNSIGNED:
            raise ValueError(f"{name}: only unsigned codes are written")
        self._sync()
        first = self.share(x.rows)[0] if x.shared else 0
        (x,) = self._mine(x)
        step = max(1, IO_JOB // x.width)
        for i in range(0, x.rows, step):
            y = x.part(i, min(step, x.rows - i))
            slot, word, r, w = self._io(name, at + (first + i) * x.width, y)
            self.main.dequant_part(slot, word, y.at, *x.cal, w, r, y.stride, y.width)

    def emit(self, name: str, x: Codes, at: int = 0) -> None:
        """Write private codes without gaps to an output of 16-bit codes, from element
        ``at`` on. Copy engine 4 does it while the other engines go on; ``x`` must
        not be overwritten or freed after that."""
        if name not in self.image.u16 or x.shared or not x.dense or x.width % 16:
            raise ValueError(f"{name}: emit needs private codes and a uint16 output")
        size = int(np.prod(self.image.shapes[name]))
        if not 0 <= at <= size - x.rows * x.width:
            raise ValueError(f"{name}: elements outside of {self.image.shapes[name]}")
        self._sync()
        self._use(x, "all")
        self._wait(self.e_consts, self.signal(self.e_main, self.main))
        slot = gs.slot_io(self.image.names.index(name))
        self.consts.save(x.at, slot, 2 * at, x.size)

    def own(self, x: Codes) -> Codes:
        """A shared tensor, or a part of one, as private codes of this core. The cores
        must work on different parts of what they write, and ``share_again`` it."""
        if x.shared and x.root in self.fresh:
            self.meet()
        return x._replace(shared=False)

    def share_again(self, x: Codes) -> Codes:
        """The shared tensor whose parts the cores have written as their ``own``."""
        self._sync()
        return self._wrote(x._replace(shared=True), "parts")

    def copy(self, x: Codes, to: Codes) -> Codes:
        """The same codes at ``to``, no part of which may be on its way (``fetch``)."""
        if x.shared or to.shared or (x.rows, x.width) != (to.rows, to.width):
            raise ValueError("copy works on private codes of one shape")
        self._sync()
        self._use(x, "all")
        for (a, b), width, rows in self._runs(x, to):
            self.main.recode(
                x.at + a, to.at + b, 1.0, 0, 1.0, 0, UNSIGNED, width, rows, x.stride,
                to.stride,
            )  # fmt: skip
        return to

    def release_later(self, marks: tuple[int, int]) -> None:
        """Free the private memory taken since ``marks`` when the last product is done."""
        if self.open:
            self.open = *self.open[:2], marks
        else:
            self.mem.at, self.mem.scratch = marks

    def release(self, marks: tuple[int, int]) -> None:
        """Free the private memory taken since ``marks`` (``mem.at``, ``mem.scratch``)."""
        self._sync()
        self.mem.at, self.mem.scratch = marks

    def _elementwise(self, xs, cal, kind, into, job) -> Codes:
        """``job(main, addresses, width, rows, strides)`` over codes of one shape."""
        self._sync()
        x = xs[0]
        for t in xs:
            self._use(t, "rows")
        out = self._new(into, x.rows, x.width, *cal, kind, x.shared)
        mine = self._mine(*xs, out)
        for offsets, width, rows in self._runs(*mine):
            at = [t.at + o for t, o in zip(mine, offsets, strict=True)]
            job(at, width, rows, [t.stride for t in mine])
        return self._wrote(out)

    def recode(self, x: Codes, cal, kind=UNSIGNED, into=None) -> Codes:
        """The same values on another grid or as another kind."""
        if x.kind != UNSIGNED or kind == SIGNED and cal[1]:
            raise ValueError("recode takes unsigned codes")

        def job(at, width, rows, strides):
            self.main.recode(at[0], at[1], *x.cal, *cal, kind, width, rows, *strides)

        return self._elementwise([x], cal, kind, into, job)

    def mul(self, a: Codes, b: Codes, cal, into=None) -> Codes:
        """``a * b``, element by element."""
        if UNSIGNED != a.kind or UNSIGNED != b.kind:
            raise ValueError("mul needs unsigned codes")

        def job(at, width, rows, strides):
            if rows > 1 and strides[0] != strides[2]:
                raise ValueError("mul: a and the result need the same row stride")
            self.main.mul(*at, *a.cal, *b.cal, *cal, width, rows, *strides[:2])

        return self._elementwise([a, b], cal, UNSIGNED, into, job)

    def add(self, a: Codes, b: Codes, cal, into=None) -> Codes:
        """``a + b``, element by element."""
        if UNSIGNED != a.kind or UNSIGNED != b.kind:
            raise ValueError("add needs unsigned codes")
        words = ng.add_words(a.scale, b.scale, cal[0])
        m_a, m_b = self.constant(words[:2]), self.constant(words[2:])
        offset = gs.add_offset(a.scale, b.scale, cal[0], a.zp, b.zp, cal[1])

        def job(at, width, rows, strides):
            for r in range(rows):
                x, c, y = (v + r * t for v, t in zip(at, strides, strict=True))
                self.main.add(x, c, m_a, m_b, y, offset, width, True)

        return self._elementwise([a, b], cal, UNSIGNED, into, job)

    def silu(self, x: Codes, cal, into=None) -> Codes:
        """``x * sigmoid(x)`` through a table."""
        if x.kind != UNSIGNED:
            raise ValueError("silu needs unsigned codes")
        key = "silu", x.cal, tuple(cal)
        if key not in self.image.tables:
            self.image.tables[key] = ng.silu_table({"a": x.cal, "act": cal})
        tab = self.image.tables[key]

        def job(at, width, rows, strides):
            if rows > 1 and strides[0] != strides[1]:
                raise ValueError("silu: x and the result need the same row stride")
            self.main.table(*at, tab, width, rows, strides[0])

        return self._elementwise([x], cal, UNSIGNED, into, job)

    def rms(self, x: Codes, g, eps: float, cal: dict, into=None) -> Codes:
        """``x / sqrt(mean(x * x) + eps) * g`` of each row; without ``g`` if it is None.
        ``cal``: as ``norm_gen.calibrate`` gives it (``a`` is ``x``)."""
        if x.kind != UNSIGNED or x.cal != tuple(cal["a"]):
            raise ValueError("rms needs the unsigned codes it is calibrated for")
        self._sync()
        q, k = self.main, x.width
        params = ng.rms_params(g, eps, cal)
        if g is not None:
            gain = self.constant(params[2 : 2 + 2 * k])
        c_eps, m_a, m_c = (self.constant(v) for v in (params[:2], params[-4:-2], params[-2:]))  # fmt: skip
        self._use(x, "rows")
        last = cal["y" if g is not None else "unit"]
        out = self._new(into, x.rows, k, *last, UNSIGNED, x.shared)
        x, y = self._mine(x, out)
        marks, wide = (self.mem.at, self.mem.scratch), 2 * ng.r16(k)
        most = min(ng.TILE_ROWS, ng.TRANSPOSE_MAX // (wide // 32)) // 16 * 16
        room = (self.mem.high - self.mem.at - 0x1000) // (3 * wide) // 16 * 16
        step = max(16, min(most, room))
        n = min(step, x.rows)
        pad = ng.r16(n)
        sq, tr, unit = (self.mem(wide * pad) for _ in range(3))
        mean, var, rt = (self.mem(2 * pad) for _ in range(3))
        for i in range(0, x.rows, step):
            a, b = x.part(i, min(step, x.rows - i)), y.part(i, min(step, x.rows - i))
            n = a.rows
            flat = ng.whole(k, n) and a.dense
            width, r = (k * n, 1) if flat else (k, n)
            q.mul(a.at, a.at, sq, *x.cal, *x.cal, *cal["sq"], width, r, a.stride, a.stride)  # fmt: skip
            step_sq = a.stride if r > 1 else wide
            if n < ng.TRANSPOSE_FROM or step_sq != wide:
                q.mean(sq, mean, *cal["sq"], *cal["mean"], k, n, step_sq)
            else:
                full = ng.r16(n)
                self._wait(self.e_turn, self.signal(self.e_main, q))
                self.turn.transpose(sq, tr, full, wide)
                self._wait(self.e_main, self.signal(self.e_turn, self.turn))
                for j in range(full // 16):
                    q.mean(
                        tr + 32 * j, mean + 32 * j, *cal["sq"], *cal["mean"], k,
                        step=2 * full, lanes=16,
                    )  # fmt: skip
            q.add(mean, c_eps, m_a, m_c, var, 0, n)
            q.sqrt(var, rt, cal["var"][0], cal["rt"][0], 1, n)
            to = b.at if g is None else unit
            stride = a.stride
            if g is None and n > 1 and b.stride != a.stride:
                raise ValueError("rms: x and the result need the same row stride")
            q.divide_rows(a.at, rt, to, *x.cal, cal["rt"][0], *cal["unit"], k, n, stride)  # fmt: skip
            if g is not None:
                if n > 1 and b.stride != stride:
                    raise ValueError("rms: x and the result need the same row stride")
                q.mul(unit, gain, b.at, *cal["unit"], *cal["g"], *cal["y"], k, n, stride)  # fmt: skip
        self.mem.at, self.mem.scratch = marks
        return self._wrote(out)

    def _weights(self, w: np.ndarray, x: Codes, cal) -> tuple:
        """``(table, plan)`` of a layer's weights; made once per compilation."""
        key = "linear", id(w), x.cal, tuple(cal)
        if key not in self.image.tables:
            par = lg.params(w, *x.cal, *cal, bits=16)
            jobs = lg.io_jobs(w.shape[0], 1, 1, 16) + lg.io_jobs(w.shape[1], 1, 1, 16)
            self.image.tables[key] = par[: -20 * len(jobs)]
        return self.image.tables[key]

    def _slot(self, size: int) -> tuple[int, list]:
        """Ring memory for a chunk, and the signals after which it is free."""
        if self.ring is None:
            room = (self.mem.high - self.mem.at) // 2
            length = min(self.image.ring, room) // 32 * 32
            self.mem.high -= length
            self.ring = self.mem.high, length
            self._vacate(self.mem.high, self.e_consts, self.e_turn)
        base, length = self.ring
        if 3 * size > length:
            raise ValueError("the weight ring is too small for this layer")
        if self.head + size > length:
            self.head = 0
        first, end = self.head, self.head + size
        self.head = end
        used = [h for h in self.held if h[0] < end and first < h[1]]
        self.held = [h for h in self.held if h not in used]
        # what is left of a chunk stays guarded: the other copy engine may load there
        self.held += [[end, *h[1:]] for h in used if h[1] > end]
        return base + first, [(h[2], h[3]) for h in used]

    def linear(self, x: Codes, w: np.ndarray, cal, into=None) -> Codes:
        """``x @ w`` for constant ``w [width, outputs]``. Copy engines 3 and 4 bring
        the weights chunk by chunk to a ring that all layers share, as soon as there
        is room, so they work ahead of the other engines."""
        k, n = w.shape
        if x.kind != UNSIGNED or not x.shared or x.width != k:
            raise ValueError("linear needs shared unsigned codes of the input width")
        if not 1 <= x.rows <= ROWS_MAX:
            raise ValueError(f"linear: 1 to {ROWS_MAX} rows")
        wide, R = ng.r16(k), x.rows
        pairs, seg_off, G = le.u16_layout(wide)
        S, seg_in = len(pairs), [2 * v for v in pairs]
        if S == 1 and not x.dense:
            raise ValueError("linear: a part of a tensor needs over 576 columns")
        table = self.image.place(self._weights(w, x, cal))
        self._sync()
        out = self._new(into, R, n, *cal, UNSIGNED, True)
        marks = self.mem.at, self.mem.scratch
        chunks = range(self.core, -(-n // 32), self.cores)
        sums = {e: [self.mem(128 * R) for _ in range(2 if S > 1 else 0)] for e in self.mats}  # fmt: skip
        if self.fresh.get(x.root):
            self.meet()
        ready = self.signal(self.e_main, self.main)
        done, work = [], {e: [] for e in self.mats}
        for i, c in enumerate(chunks):
            work[list(self.mats)[i % 2]].append((c, i))
        copies = [(self.e_consts, self.consts), (self.e_turn, self.turn)]
        # the loads and the products are generated chunk by chunk, so that a load finds
        # the signals of the products it waits for
        state = {e: {"staged": False, "last": None} for e in self.mats}
        for i, c in enumerate(chunks):
            e = list(self.mats)[i % 2]
            q, st = self.mats[e], state[e]
            outs = min(32, ng.r16(n) - 32 * c)
            whole = outs == 32
            size = lambda sg: (16 * le._u16_row_bytes(pairs[sg]) + 256) * outs // 32  # noqa: B023
            total = sum(size(sg) for sg in range(S))
            at, users = self._slot(total)
            e_copy, copy = copies[self.turns % 2]
            self.turns += 1
            for of, k_sig in users:
                if k_sig is None:
                    raise ValueError("the weight ring is too small for this layer")
                self._wait(e_copy, wait(of, k_sig))
            src, dst = table + c * G, at
            for sg in range(S):
                ks, ln, rq = seg_in[sg], size(sg), 8 * outs
                kind = (
                    "F" if S == 1 else "A" if sg == 0 else "B" if sg == S - 1 else "M"
                )
                copy.load(src + seg_off[sg] * outs // 32, dst, ln)
                loaded = self.signal(e_copy, copy)
                blocks = -(-ks // 36)
                self._wait(e, loaded)
                for reg in (0x300, 0x310, 0x320, 0x330):  # left by a matmul
                    if q.state.get(reg):
                        q.write(reg, 0)
                lg.load_requant(q, dst + ln - rq, rq, blocks, whole)
                lg.stage_weights(q, dst, ln - rq, blocks, whole, 2)
                if st["staged"]:
                    q.write(0x230, 0x11FF03)
                    q.launch(0x3000000)  # with the product staged before it
                    if sg == 0:
                        self._computed(st, e, q)
                else:
                    q.launch(0x2000000)
                self._wait(e, ready)
                lg.stage_compute(
                    q, kind, x.at + 2 * sum(seg_in[:sg]), x.stride if R > 1 else 0, ks,
                    R, outs, 2, x.zp, sums[e][(i // 2) % 2] if S > 1 else 0,
                    out.at + 64 * c, min(32, n - 32 * c), out.stride,
                )  # fmt: skip
                st["staged"] = True
                dst += ln
            slot = [at - self.ring[0], at - self.ring[0] + total, e, None]
            st["last"] = slot
            self.held.append(slot)
        for e, st in state.items():
            if st["staged"]:
                q = self.mats[e]
                q.write(0x230, 0x108001 if S == 1 else 0x10C001)
                q.launch(0x1000000)
                done.append(self._computed(st, e, q))
        self.open = done, {x.root, out.root}, marks
        if x.shared:
            self.read.add(x.root)
        return self._wrote(out, "columns")

    def _computed(self, st: dict, e: int, q) -> int:
        """Signal that the chunk computed last is done, so its slot is free."""
        w = self.signal(e, q)
        st["last"][3] = self.seen[e]
        return w

    def planes(self, k: int, n: int, turned=False) -> Planes:
        """Memory for the byte planes of a ``[k, n]`` operand of ``multiply``."""
        if k % 16 or not 16 <= k <= 8192:
            raise ValueError(
                f"matmul {k}x{n}: the shared size must be a multiple of 16"
            )
        if turned and (k > mg.SEGMENT or n % 16):
            raise ValueError("b.T needs rows of at most 576 and a multiple of 16 rows")
        self._sync()
        wide, part = ng.r16(n), []
        for _, ks in mg.segments(k):
            whole = 0 if turned else self.mem(2 * ks * wide)
            part.append((whole, self.mem(ks * wide), self.mem(ks * wide)))
        return Planes(k, n, turned, part)

    def split(self, b: Codes, planes: Planes) -> Planes:
        """The byte planes of ``b``, or of ``b.T`` for ``turned`` ones. It can run while
        a product is computed that does not use ``planes``."""
        k, n = (b.width, b.rows) if planes.turned else (b.rows, b.width)
        if b.kind != SIGNED or b.shared:
            raise ValueError("split needs private signed codes")
        if (k, n) != (planes.k, planes.n):
            raise ValueError(f"split {k}x{n}: the planes are {planes.k}x{planes.n}")
        root = planes.part[0][1]
        if self.open and self.open[1] & {root, b.root}:
            self._sync()
        self._use(b, "all")
        mg.split_bytes(
            self.e_main, self.main, self.e_turn, self.turn, self.signal,
            mg.segments(k), ng.r16(n), (b.at, b.stride), planes.part, planes.turned,
        )  # fmt: skip
        return planes._replace(scale=b.scale)

    def multiply(self, a: Codes, b: Planes, cal, scale=1.0, into=None) -> Codes:
        """``a @ b * scale`` on ``cal``'s grid. The matrix engines work on it while
        the main engine goes on with ``load``, ``fetch`` or ``split``."""
        if a.kind == UNSIGNED or a.zp:
            raise ValueError("matmul needs signed codes or a softmax's shifted ones")
        if a.shared or not a.dense or a.width != b.k or a.rows > ROWS_MAX:
            raise ValueError(
                f"matmul {a.rows}x{a.width} by {b.k}x{b.n} is not supported"
            )
        self._sync()
        self._use(a, "all")
        segs, wide = mg.segments(b.k), ng.r16(b.n)
        outs = min(mg.job_outs(b.k), wide)
        grid = {"a": (a.scale * scale, 0), "b": (b.scale, 0), "y": cal}
        block = mg.requant_words(grid, outs)
        rq = self.constant(block)
        out = self._new(into, a.rows, b.n, *cal, UNSIGNED)
        marks = self.mem.at, self.mem.scratch
        sums = [self.mem(4 * a.rows * outs) for _ in range(min(2, -(-wide // outs)))]
        waits = mg.products(
            self.mats, self.signal, segs, a.rows, wide, outs, (rq, rq + len(block) // 2),
            a.at, b.part, lambda own, _: sums[own], (out.at, out.stride),
            [self.signal(self.e_main, self.main)], a.kind == SHIFTED,
        )  # fmt: skip
        self.open = waits, {a.root, out.root, b.part[0][1]}, marks
        return out

    def matmul(
        self, a: Codes, b: Codes, cal, turned=False, scale=1.0, into=None
    ) -> Codes:
        """``a @ b * scale``, or ``a @ b.T * scale`` with ``turned``."""
        self._sync()
        k, n = (b.width, b.rows) if turned else (b.rows, b.width)
        if into is None:  # before the planes, which are freed with the product
            into = self._new(None, a.rows, n, *cal, UNSIGNED)
        marks = self.mem.at, self.mem.scratch
        out = self.multiply(a, self.split(b, self.planes(k, n, turned)), cal, scale, into)  # fmt: skip
        self.open = *self.open[:2], marks
        return out

    def softmax(self, x: Codes, scale: float, into=None, shifted=False) -> Codes:
        """Softmax of each row, on a grid of zero point 0 and step ``scale``.
        ``shifted``: as an operand ``a`` of ``matmul``, not for ``store``."""
        if x.kind != UNSIGNED:
            raise ValueError("softmax needs unsigned codes")
        self._sync()
        kind = SHIFTED if shifted else UNSIGNED
        self._use(x, "rows")
        out = self._new(into, x.rows, x.width, scale, 0, kind, x.shared)
        x, y = self._mine(x, out)
        if x.rows > 1 and x.stride != y.stride:
            raise ValueError("softmax: x and the result need the same row stride")
        marks = self.mem.at, self.mem.scratch
        if x.rows:
            tmp = self.mem(x.size)
            args = (x.scale, scale, x.width, x.rows, x.stride, shifted)
            self.main.softmax(x.at, tmp, y.at, *args)
        self.mem.at, self.mem.scratch = marks
        return self._wrote(out)


def compile_queues(
    program, inputs, outputs, cores=1, u16=(), ring=None
) -> tuple[list, bytes]:
    """``(queues, npu_params)`` of ``program(p)`` on each core. It runs until the sizes
    that addresses depend on no longer change."""
    sizes, tables = (0, 0, 0), {}
    for _ in range(5):
        image, own = Image(inputs, outputs, sizes, tables, u16, ring), {}
        for core in range(cores):
            p = Program(image, core, cores)
            program(p)
            p._sync()
            own |= {e: (p, q) for e, q in p.queues.items()}
        last, sizes = sizes, (len(image.words), image.length, image.common)
        if last == sizes:
            break
    else:
        raise ValueError("the program is not the same on every run")
    for p, q in own.values():
        q.out = [
            (A2, 0, 0, image.labels[r[3]]) if isinstance(r[3], tuple) else r
            for r in q.out
        ]
    waits = [p.signal(e, q) for e, (p, q) in sorted(own.items())][1:]
    for w in waits:
        own[0][1].raw(A2, 0, w)
    own[0][1].raw(A2, 0, gs.SYNC_END)
    queues = [q.pad() for _, (_, q) in sorted(own.items())]
    return queues, ng.io_words(b"".join(image.const), image.words)


def build(program, inputs, outputs, cores=1, u16=(), ring=None):
    """The compiled model of ``program``; tensors are ``(name, shape)``. ``u16``: the
    names of those that hold 16-bit codes, not float32. ``ring``: bytes of weights each
    core holds at once."""
    queues, par = compile_queues(program, inputs, outputs, cores, u16, ring)
    return ng.wrap(queues, par, list(inputs), list(outputs), cores, u16)


# -- attention -------------------------------------------------------------------


def attention_io(heads: int, rows: int, slots: int, size: int) -> tuple[list, list]:
    cache = [heads, slots, size]
    inputs = [("k", cache), ("q", [heads, rows, size]), ("v", cache)]
    return inputs, [("y", [heads, rows, size])]


def attention(
    heads: int, rows: int, slots: int, size: int, scale: float, cal: dict, codes=False
):
    """``softmax(q @ k.T * scale) @ v`` per head, as a program for ``build``. With
    ``codes`` ``k`` and ``v`` are inputs of signed 16-bit codes (``build(u16="kv")``)."""

    def program(p: Program) -> None:
        part, cache = rows * size, slots * size
        own = range(p.core, heads, p.cores)
        if not own:
            return
        s = w = y = None
        if codes:
            get = lambda t, h, into: p.fetch(t, (slots, size), cal[t], h * cache, into)
        else:
            get = lambda t, h, into: p.load(t, (slots, size), cal[t], h * cache, into)
        turned, plain = p.planes(size, slots, turned=True), p.planes(slots, size)
        k = get("k", own[0], None)
        v = get("v", own[0], None) if codes else k
        q = p.load("q", (rows, size), cal["q"], own[0] * part)
        turned = p.split(k, turned)
        # While the matrix engines work on one product, the main engine splits the
        # other operand of the next.
        for h in own:
            more, after = h != own[-1], h + p.cores
            s = p.multiply(q, turned, cal["s"], scale=scale, into=s)
            if not codes:
                v = get("v", h, k)
            elif more:
                k = get("k", after, k)
            plain = p.split(v, plain)
            w = p.softmax(s, cal["w"][0], into=w, shifted=True)
            y = p.multiply(w, plain, cal["y"], into=y)
            if more:
                if codes:
                    v = get("v", after, v)
                else:
                    k = get("k", after, v)
                q = p.load("q", (rows, size), cal["q"], after * part, into=q)
                turned = p.split(k, turned)
            p.store("y", y, h * part)

    return program


def attention_model(heads, rows, slots, size, scale, cal, cores=1, codes=False):
    io = attention_io(heads, rows, slots, size)
    program = attention(heads, rows, slots, size, scale, cal, codes)
    return build(program, *io, cores, "kv" if codes else ())


def signed_codes(x: np.ndarray, cal) -> np.ndarray:
    """What ``load`` makes of a float32 input: the contents of a ``u16`` one."""
    return np.clip(np.rint(x * (1 / np.float32(cal[0]))), -32768, 32767).astype("<i2")


class Shape(NamedTuple):
    """The attention half of a decoder layer: ``heads`` query heads of ``size``, of which
    ``heads / cached`` share a head of the cache of ``slots`` positions; the last ``rows``
    positions are new."""

    rows: int
    slots: int
    heads: int
    cached: int
    size: int


def decoder_attention(sh: Shape, w: dict, eps: float, scale: float, cal: dict):
    """``x + norm(attention(norm(x)))`` as a program for ``build``: projections ``qkv`` and
    ``o``, norms of q and k, rotary position, cache, mask. ``w``: the matrices ``qkv`` (the
    outputs are q, k, v) and ``o`` and the gains ``g_in``, ``g_q``, ``g_k``, ``g_out``.

    Inputs: ``x``; ``cos`` and ``rot`` (minus the sines, then the sines) of the new
    positions; ``mask``, added to the scores; the cache ``k`` and ``v`` without the new
    positions. Outputs: ``y`` and the new positions of the cache. The caches are signed
    16-bit codes on the grids ``k`` and ``v`` of ``cal``."""
    rows, slots, heads, cached, size = sh
    width, past, each = w["qkv"].shape[0], slots - rows, heads // cached
    full = heads * size

    def turn(p: Program, x: Codes, cos, rot, name: str, cal_y, into=None) -> Codes:
        """Rotary position on ``x [rows, size]``."""
        half = size // 2
        a = p.mul(x, cos, cal[name + "_cos"])
        b = p._new(None, rows, size, *cal[name + "_sin"], UNSIGNED)
        for one, other in ((0, half), (half, 0)):
            p.mul(
                x.columns(other, half), rot.columns(one, half), cal[name + "_sin"],
                into=b.columns(one, half),
            )  # fmt: skip
        return p.recode(p.add(a, b, cal[name + "_turned"], into=a), cal_y, SIGNED, into=into or b)  # fmt: skip

    def program(p: Program) -> None:
        x = p.load("x", (rows, width), cal["x"], kind=UNSIGNED, shared=True)
        cos, rot = (p.load(t, (rows, size), cal[t], kind=UNSIGNED) for t in ("cos", "rot"))  # fmt: skip
        mask = p.load("mask", (rows, slots), cal["mask"], kind=UNSIGNED, shared=True)
        qkv = p.linear(p.rms(x, w["g_in"], eps, cal["norm"]), w["qkv"], cal["qkv"])
        att = p._new(None, rows, full, *cal["att"], UNSIGNED, True)
        qkv_own, mask = p.own(qkv), p.own(mask)
        part = lambda first: p.recode(qkv_own.columns(first, size), cal["qkv"])

        def new(name: str, j: int, into: Codes | None) -> Codes:
            """The new positions of cache head ``j``."""
            if name == "k":
                k = p.rms(part(full + j * size), w["g_k"], eps, cal["k_norm"])
                return turn(p, k, cos, rot, "k", cal["k"], into)
            v = qkv_own.columns(full + (cached + j) * size, size)
            return p.recode(v, cal["v"], SIGNED, into)

        first, count = mg.shares(heads, 1, p.cores)[p.core]
        own = range(first, first + count)
        # one buffer for the cache head at work, one for scores and weights
        cache = p._new(None, slots, size, *cal["k"], SIGNED)
        s = p._new(None, rows, slots, *cal["s"], UNSIGNED)
        turned, plain = p.planes(size, slots, turned=True), p.planes(slots, size)

        # one core writes the new positions of a head; they need memory of their own,
        # because the copy engine reads it at a time of its choice
        leaving = {
            (t, h // each): p._new(None, rows, size, *cal[t], SIGNED)
            for h in own
            for t in "kv"
            if h % each == 0
        }

        def bring(name: str, j: int) -> Codes:
            """Cache head ``j`` with its new positions, which are also an output."""
            now = cache._replace(scale=cal[name][0])
            late = new(name, j, leaving.get((name, j)))
            if past:
                p.fetch(name, (past, size), cal[name], j * past * size, now.part(0, past))  # fmt: skip
            p.copy(late, now.part(past, rows))
            if (name, j) in leaving:
                p.emit(name + "_new", late, j * rows * size)
            return now

        for j in sorted({h // each for h in own}):
            marks = p.mem.at, p.mem.scratch
            turned = p.split(bring("k", j), turned)
            mine = [h for h in own if h // each == j]
            for h in mine:
                before = p.mem.at, p.mem.scratch
                q = p.rms(part(h * size), w["g_q"], eps, cal["q_norm"])
                q = turn(p, q, cos, rot, "q", cal["q"])
                s = p.multiply(q, turned, cal["s"], scale=scale, into=s)
                if h == mine[0]:
                    plain = p.split(bring("v", j), plain)
                masked = p.add(s, mask, cal["sm"], into=s)
                prob = p.softmax(masked, cal["w"][0], into=s, shifted=True)
                p.multiply(prob, plain, cal["att"], into=p.own(att).columns(h * size, size))  # fmt: skip
                p.release_later(before)
            p.release(marks)
        o = p.linear(p.share_again(att), w["o"], cal["o"])
        p.store("y", p.add(x, p.rms(o, w["g_out"], eps, cal["post"]), cal["y"]))

    return program


def decoder_attention_io(sh: Shape, width: int) -> tuple[list, list, tuple]:
    """``(inputs, outputs, names of the uint16 ones)``."""
    rows, slots, _, cached, size = sh
    past, new = [cached, slots - rows, size], [cached, rows, size]
    ins = [("x", [rows, width]), ("cos", [rows, size]), ("rot", [rows, size])]
    ins.append(("mask", [rows, slots]))
    ins += [("k", past), ("v", past)] if slots > rows else []
    outs = [("y", [rows, width]), ("k_new", new), ("v_new", new)]
    return ins, outs, ("k", "v", "k_new", "v_new")


def decoder_attention_values(sh: Shape, w: dict, eps: float, scale: float, x: dict) -> dict:  # fmt: skip
    """Every tensor of ``decoder_attention`` in float64. ``x["k"]`` and ``x["v"]`` are
    float caches here."""
    rows, _, heads, cached, size = sh
    full, half = heads * size, size // 2
    t = {n: np.asarray(v, np.float64) for n, v in x.items()}

    def norm(v, g):
        return v / np.sqrt((v * v).mean(-1, keepdims=True) + eps) * g

    def turn(v, name):
        a = v * t["cos"]
        b = np.concatenate([v[..., half:], v[..., :half]], -1) * t["rot"]
        t.update({name + "_cos": a, name + "_sin": b, name + "_turned": a + b})
        return a + b

    split = lambda v, n: v.reshape(rows, n, size).swapaxes(0, 1)
    t["qkv"] = norm(t["x"], w["g_in"]) @ np.float64(w["qkv"])
    t["q0"], t["k0"] = split(t["qkv"][:, :full], heads), split(t["qkv"][:, full : full + cached * size], cached)  # fmt: skip
    t["q"] = turn(norm(t["q0"], w["g_q"]), "q")
    t["k_new"] = turn(norm(t["k0"], w["g_k"]), "k")
    t["v_new"] = split(t["qkv"][:, full + cached * size :], cached)
    for n in "kv":
        t[n] = np.concatenate([t[n], t[n + "_new"]], 1) if n in t else t[n + "_new"]
    k, v = (np.repeat(t[n], heads // cached, 0) for n in "kv")
    t["s"] = t["q"] @ k.swapaxes(1, 2) * scale
    t["sm"] = t["s"] + t["mask"]
    t["w"] = _softmax(t["sm"])
    t["att"] = (t["w"] @ v).swapaxes(0, 1).reshape(rows, full)
    t["o"] = t["att"] @ np.float64(w["o"])
    t["y"] = t["x"] + norm(t["o"], w["g_out"])
    return t


def calibrate_decoder_attention(sh, w, eps, scale, x) -> dict:
    t = decoder_attention_values(sh, w, eps, scale, x)
    cal = {n: ng.minmax16(v) for n, v in t.items()}
    cal |= {n: (float(np.abs(t[n]).max()) / 32767.5, 0) for n in "qkv"}
    cal["w"] = (float(t["w"].max()) / 65535, 0)
    for name, of, g in (("norm", "x", "g_in"), ("q_norm", "q0", "g_q"), ("k_norm", "k0", "g_k"), ("post", "o", "g_out")):  # fmt: skip
        cal[name] = ng.calibrate(t[of], w[g], eps)
    # q and k are parts of one tensor, so their norms read its grid
    cal["q_norm"]["a"] = cal["k_norm"]["a"] = cal["qkv"]
    return cal


def decoder_attention_model(sh, w, eps, scale, cal, cores=1, ring=0xC0000):
    ins, outs, u16 = decoder_attention_io(sh, w["qkv"].shape[0])
    program = decoder_attention(sh, w, eps, scale, cal)
    return build(program, ins, outs, cores, u16, ring)


def random_decoder_attention(sh: Shape, width: int, seed: int = 0):
    """``(weights, eps, scale, inputs)`` with a causal mask."""
    rows, slots, heads, cached, size = sh
    rng, full = np.random.default_rng([seed, *sh, width]), heads * size
    outs = full + 2 * cached * size
    w = {
        "qkv": (rng.standard_normal((width, outs)) / width**0.5).astype("f4"),
        "o": (rng.standard_normal((full, width)) / full**0.5).astype("f4"),
    }
    w |= {g: rng.uniform(0.5, 1.5, n).astype("f4") for g, n in (("g_in", width), ("g_q", size), ("g_k", size), ("g_out", width))}  # fmt: skip
    at = np.outer(np.arange(slots - rows, slots), 10000.0 ** (-np.arange(size // 2) / (size // 2)))  # fmt: skip
    sin, cos = np.sin(at), np.cos(at)
    x = {
        "x": rng.standard_normal((rows, width)),
        "cos": np.concatenate([cos, cos], -1),
        "rot": np.concatenate([-sin, sin], -1),
        "mask": np.triu(np.full((rows, slots), -20.0), slots - rows + 1),
    }
    if slots > rows:
        x |= {n: rng.standard_normal((cached, slots - rows, size)) for n in "kv"}
    return w, 1e-5, float(np.float32(size**-0.5)), {n: v.astype("f4") for n, v in x.items()}  # fmt: skip


def mlp(rows: int, w_in, w_out, g_in, g_out, eps: float, cal: dict):
    """``x + norm(down(silu(gate) * up))`` with ``gate, up = split(norm(x) @ w_in)``: the
    MLP half of a decoder layer, as a program for ``build``. ``cal``: ``calibrate_mlp``."""
    k, half = w_in.shape[0], w_in.shape[1] // 2

    def program(p: Program) -> None:
        x = p.load("x", (rows, k), cal["x"], kind=UNSIGNED, shared=True)
        n = p.rms(x, g_in, eps, cal["norm"])
        both = p.linear(n, w_in, cal["both"])
        gate, up = both.columns(0, half), both.columns(half, half)
        gate = p.silu(gate, cal["act"], into=gate)
        a = p.mul(gate, up, cal["prod"], into=gate)
        d = p.rms(p.linear(a, w_out, cal["down"]), g_out, eps, cal["post"])
        p.store("y", p.add(x, d, cal["y"]))

    return program


def mlp_model(rows, w_in, w_out, g_in, g_out, eps, cal, cores=1):
    k = w_in.shape[0]
    io = [("x", [rows, k])], [("y", [rows, k])]
    return build(mlp(rows, w_in, w_out, g_in, g_out, eps, cal), *io, cores)


def mlp_values(x, w_in, w_out, g_in, g_out, eps) -> dict:
    """The tensors of ``mlp`` in float64."""

    def norm(v, g):
        return v / np.sqrt((v * v).mean(-1, keepdims=True) + eps) * g

    t = {"x": np.asarray(x, np.float64)}
    t["both"] = norm(t["x"], g_in) @ np.float64(w_in)
    gate, up = np.split(t["both"], 2, -1)
    t["act"] = ng.silu(gate)
    t["prod"] = t["act"] * up
    t["down"] = t["prod"] @ np.float64(w_out)
    t["y"] = t["x"] + norm(t["down"], g_out)
    return t


def calibrate_mlp(x, w_in, w_out, g_in, g_out, eps) -> dict:
    t = mlp_values(x, w_in, w_out, g_in, g_out, eps)
    cal = {name: ng.minmax16(v) for name, v in t.items()}
    cal["norm"], cal["post"] = ng.calibrate(t["x"], g_in, eps), ng.calibrate(t["down"], g_out, eps)  # fmt: skip
    return cal


def _softmax(s: np.ndarray) -> np.ndarray:
    e = np.exp(s - s.max(-1, keepdims=True))
    return e / e.sum(-1, keepdims=True)


def calibrate(x: dict, scale: float) -> dict:
    """Grids of the inputs ``q``, ``k``, ``v`` and of ``s``, ``w`` and ``y``."""
    q, k, v = (np.float64(x[t]) for t in "qkv")
    s = q @ k.swapaxes(-1, -2) * scale
    cal = {t: (float(np.abs(x[t]).max()) / 32767.5, 0) for t in "qkv"}
    w = _softmax(s)
    more = {"s": ng.minmax16(s), "w": (float(w.max()) / 65535, 0)}
    return cal | more | {"y": ng.minmax16(w @ v)}


def simulate(x: dict, scale: float, cal: dict) -> np.ndarray:
    """What the joined program computes, from the simulators of its operations."""
    out = []
    for q, k, v in zip(x["q"], x["k"], x["v"], strict=True):
        grid = {"a": (cal["q"][0] * scale, 0), "b": cal["k"], "y": cal["s"]}
        s = mg.simulate(np.float64(q) * scale, k.T, grid)
        w = ng.simulate_softmax(s, {"a": cal["s"], "y": cal["w"]})
        # the product of codes, as mg.simulate, but of unsigned weights
        v = np.clip(np.rint(v * (1 / np.float32(cal["v"][0]))), -32768, 32767)
        y = np.rint(w @ (v * cal["v"][0]) / cal["y"][0] + cal["y"][1])
        out.append((np.clip(y, 0, 65535) - cal["y"][1]) * cal["y"][0])
    return np.stack(out)


def random_inputs(rng, heads, rows, slots, size) -> tuple[dict, float]:
    shapes = dict(attention_io(heads, rows, slots, size)[0])
    x = {t: rng.standard_normal(shapes[t]).astype("f4") for t in "qkv"}
    return x, float(np.float32(rng.uniform(0.5, 3) / np.sqrt(size)))


def _device(cases) -> int:
    """Joined attention on the card (``AXCL_LXD_VM``) against ``simulate``."""
    path = os.path.join(os.environ.get("AXERA_PROGRAM_GEN_OUT", "."), "joined.axmodel")
    bad = 0
    for *case, cores, codes in cases:
        x, scale = random_inputs(np.random.default_rng(case), *case)
        cal, what = calibrate(x, scale), "heads {}, rows {}, slots {}, size {}, {} core(s){}: ".format(*case, cores, ", cache of codes" * codes)  # fmt: skip
        try:
            model = attention_model(*case, scale, cal, cores, codes)
        except ValueError as e:
            print(what + f"refused: {e}", flush=True)
            continue
        given = x | ({t: signed_codes(x[t], cal[t]) for t in "kv"} if codes else {})
        got = ng._run(path, model, given)
        if isinstance(got, str):
            bad += 1
            print(what + "device error", got[-160:], flush=True)
            continue
        want = simulate(x, scale, cal)
        exact = np.stack([_softmax(np.float64(q) @ k.T * scale) @ v
                          for q, k, v in zip(x["q"], x["k"], x["v"], strict=True)])  # fmt: skip
        got, norm = got.reshape(want.shape), np.linalg.norm
        off, ideal = (norm(t - exact) / norm(exact) for t in (got, want))
        ok = off < 1.2 * ideal + 1e-4
        bad += not ok
        print(f"{what}error {off:.3%}, simulated {ideal:.3%}{'' if ok else '  WRONG'}", flush=True)  # fmt: skip
    print(f"{len(cases)} programs, {bad} bad")
    return 1 if bad else 0


def main(argv: list[str]) -> int:
    if len(argv) >= 2 and argv[0] == "device":
        cases = [[int(v) for v in a.split(",")] for a in argv[1:]]
        return _device([(*c, codes) for c in cases for codes in (0, 1)])
    print("usage: program_gen.py device HEADS,ROWS,SLOTS,SIZE,CORES ...")
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
