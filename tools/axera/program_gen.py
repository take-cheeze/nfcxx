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
RESERVE = 0x60000  # bytes left to other operations when the ring takes more than half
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
    segs: list  # (first input, inputs) of each segment
    part: list  # per segment: transposed codes, high bytes, low bytes
    scale: float = 0.0


def _halves(words: bytes) -> tuple[bytes, bytes]:
    return words[:2], words[2:]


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

    def outer(self, a, b, dst, s_a, zp_a, s_b, zp_b, s_y, zp_y, k, rows, stride):
        """``dst[r] = a [k] * b[r]``: a mul whose ``a`` is the same in every row and whose
        ``b`` is one element for a row."""
        one = {0x2D0: 0, 0x4E0: 1, 0xA50: 0x680000, 0xAD0: ng.r16(k) - 1}
        core = self._product(s_a, zp_a, s_b, zp_b, s_y, zp_y)
        self._two(a, b, dst, core, k, rows, stride, 2, one)

    def square(self, a, dst, s_a, zp_a, s_y, zp_y, width, rows, stride, to) -> None:
        """``a * a`` with row strides of its own for ``a`` and ``dst`` (``to``)."""
        core = self._product(s_a, zp_a, s_a, zp_a, s_y, zp_y)
        own = {0x2D0: stride if rows > 1 else 0}
        self._two(a, a, dst, core, width, rows, to, stride, own)

    @staticmethod
    def _product(s_a, zp_a, s_b, zp_b, s_y, zp_y) -> dict:
        lane = ng.bits(np.float64(s_y) / (np.float64(s_a) * np.float64(s_b)))
        core = {0xDF0: 0x144180, 0xE30: 0x200004, 0xE40: 0x400000, 0xE50: 0x100}
        core |= {0x1A90: zp_a, 0x1AD0: zp_b, 0x1B10: zp_y}
        core |= dict.fromkeys(range(0xF50, 0xFD0, 0x10), 0)
        return core | dict.fromkeys(range(0xFD0, 0x1050, 0x10), lane)


class JoinedMain(_Main):
    """A main engine whose jobs may follow each other in any order. A job inherits the
    registers it does not write. In the generators' own programs these hold what
    the jobs in front of it left there; here each is set back to ``_neutral`` first."""

    NEUTRAL = _neutral()
    #: jobs that alternate in the generators' own programs
    USUAL = frozenset({("high_bytes", "low_bytes"), ("low_bytes", "high_bytes")})
    JOBS = (
        "param", "quant", "quant_s16", "dequant_part", "high_bytes", "low_bytes", "mul",
        "divide_rows", "divide", "outer", "square", "mean", "add", "sqrt", "softmax", "table",
        "recode",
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
        # (the second job of a softmax leaves other values than its first one needs)
        same = before == name != "softmax"
        if before and not same and (before, name) not in self.USUAL:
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
        self, inputs, outputs, sizes=(0, 0, 0), tables=None, codes=None, ring=None
    ):
        self.shapes, self.codes = dict([*inputs, *outputs]), codes or {}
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
        self.going: dict[int, int] = {}  # planes it reads -> its signal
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
        # The card fails to read the offset word of tensor 7, 15, 23, ... (the last one of
        # 32 bytes). All are 0, and Pulsar2's large models read none, so take the first.
        own = 0 if index % 8 == 7 else index
        self.main.param(gs.slot_param(own), offset, self.word)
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
        if self.image.codes.get(name) != 2:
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
        if self.image.codes.get(name) != 2 or x.shared or not x.dense or x.width % 16:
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

    def repeat(self, x: Codes, times: int) -> Codes:
        """Private codes ``times`` times, below each other."""
        if times == 1:
            return x
        out = self._new(None, times * x.rows, x.width, *x.cal, x.kind)
        for i in range(times):
            self.copy(x, out.part(i * x.rows, x.rows))
        return out

    def room(self) -> int:
        """Bytes of private memory left."""
        self._sync()
        return self.mem.high - self.mem.at

    def release_later(self, marks: tuple[int, int]) -> None:
        """Free the private memory taken since ``marks`` when the last product is done."""
        if self.open:
            self.open = *self.open[:2], marks
        else:
            self.mem.at, self.mem.scratch = marks

    def free_after(self, x: Codes) -> None:
        """Free all shared codes allocated after ``x``."""
        self.meet()
        self.common = x.at + ng.r32(x.rows * x.stride)

    def release(self, marks: tuple[int, int], wait_for_copies=False) -> None:
        """Free the private memory taken since ``marks`` (``mem.at``, ``mem.scratch``).
        ``wait_for_copies``: also what ``emit`` still reads."""
        self._sync()
        if wait_for_copies:
            self._wait(self.e_main, self.signal(self.e_consts, self.consts))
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

    def _adder(self, a, b, y) -> tuple[int, int, int]:
        """The addresses of the multipliers and the offset of a sum on grid ``y``."""
        m_a, m_b = (self.constant(v) for v in _halves(ng.add_words(a[0], b[0], y[0])))
        exact = y[1] - (a[0] * a[1] + b[0] * b[1]) / y[0]
        if abs(exact) >= 65535:
            raise ValueError(
                "the offset of the add does not fit 32 bits (see fit_sums)"
            )
        return m_a, m_b, gs.add_offset(a[0], b[0], y[0], a[1], b[1], y[1])

    def add(self, a: Codes, b: Codes, cal, into=None) -> Codes:
        """``a + b``, element by element."""
        if UNSIGNED != a.kind or UNSIGNED != b.kind:
            raise ValueError("add needs unsigned codes")
        m_a, m_b, offset = self._adder(a.cal, b.cal, cal)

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

    def rms(self, x: Codes, g, eps: float, cal: dict, into=None, more=None):
        """``x / sqrt(mean(x * x) + eps) * g`` of each row; without ``g`` if it is None.
        ``cal``: as ``calibrate_norm`` gives it (``a`` is ``x``). ``more``: a channel that is
        0 in ``x`` and kept apart (``mine``). It counts in the mean; the result is then a
        pair with that channel's quotient, without a factor."""
        if x.kind != UNSIGNED or x.cal != tuple(cal["a"]):
            raise ValueError("rms needs the unsigned codes it is calibrated for")
        self._sync()
        q, k = self.main, x.width
        params = ng.rms_params(g, eps, cal)
        if g is not None:
            gain = self.constant(params[2 : 2 + 2 * k])
        if g is not None and x.rows > 1 and x.stride != 2 * ng.r16(k):
            raise ValueError("rms: a factor needs rows without gaps")
        c_eps, m_a, m_c = (self.constant(v) for v in (params[:2], params[-4:-2], params[-2:]))  # fmt: skip
        if more is not None:
            both = ng.add_words(cal["mean"][0], cal["sqc"][0] / k, cal["ms"][0])
            total = ng.add_words(cal["ms"][0], cal["eps"][0], cal["var"][0])
            m_a, m_c = (self.constant(v) for v in _halves(total))
            m_s, m_q = (self.constant(v) for v in _halves(both))
            apart = self._new(None, more.rows, more.width, *cal["unitc"], UNSIGNED)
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
        mean, var, rt, sqc, ms = (self.mem(2 * pad) for _ in range(5))
        for i in range(0, x.rows, step):
            a, b = x.part(i, min(step, x.rows - i)), y.part(i, min(step, x.rows - i))
            n = a.rows
            flat = ng.whole(k, n) and a.dense
            width, r = (k * n, 1) if flat else (k, n)
            q.square(a.at, sq, *x.cal, *cal["sq"], width, r, a.stride, wide)
            if n < ng.TRANSPOSE_FROM:
                q.mean(sq, mean, *cal["sq"], *cal["mean"], k, n, wide)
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
            of = mean
            if more is not None:
                c = more.at + 2 * i
                q.mul(c, c, sqc, *more.cal, *more.cal, *cal["sqc"], n)
                q.add(mean, sqc, m_s, m_q, ms, 0, n, True)
                of = ms
            q.add(of, c_eps, m_a, m_c, var, 0, n)
            q.sqrt(var, rt, cal["var"][0], cal["rt"][0], 1, n)
            if more is not None:
                q.divide(c, rt, apart.at + 2 * i, *more.cal, cal["rt"][0], *cal["unitc"], n)  # fmt: skip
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
        return self._wrote(out) if more is None else (self._wrote(out), apart)

    # A channel kept apart from a shared ``[rows, width]`` tensor lies in private codes,
    # one element for each of this core's rows (no rows if it has none).

    def mine(self, rows: int, cal) -> Codes:
        """Memory for one element for each of this core's rows."""
        n = self.share(rows)[1]
        return self._new(None, min(n, 1), max(n, 1), *cal, UNSIGNED)

    def column(self, x: Codes, i: int) -> Codes:
        """Channel ``i`` of the shared ``x``, taken out: it is 0 in ``x`` afterwards."""
        zero = self.constant(np.full(1, x.zp, "<u2").tobytes())
        self._sync()
        out = self.mine(x.rows, x.cal)
        (own,) = self._mine(x)
        if own.rows:
            at, same = own.at + 2 * i, (1.0, 0, 1.0, 0, UNSIGNED, 1, own.rows)
            self.main.recode(at, out.at, *same, x.stride, 2)
            self.main.recode(zero, at, *same, 0, x.stride)
        self._wrote(x)
        return out

    def add_outer(self, y: Codes, c: Codes, w: np.ndarray, cal_c, cal) -> Codes:
        """``y + c[r] * w`` in the place of the shared ``y``, for a channel kept apart.
        ``cal_c``: the grid of the product."""
        grid = ng.minmax16(w)
        at = self.constant(ng.codes(w, *grid).tobytes())
        m_a, m_b, offset = self._adder(y.cal, cal_c, cal)
        self._sync()
        out = self._new(y, y.rows, y.width, *cal, UNSIGNED, True)
        (own,) = self._mine(y)
        marks = self.mem.at, self.mem.scratch
        one = self.mem(2 * ng.r16(y.width))
        for r in range(own.rows):
            to = own.at + r * own.stride
            self.main.outer(at, c.at + 2 * r, one, *grid, *c.cal, *cal_c, y.width, 1, 0)
            self.main.add(to, one, m_a, m_b, to, offset, y.width, True)
        self.mem.at, self.mem.scratch = marks
        return self._wrote(out)

    def _weights(self, w: np.ndarray, x: Codes, cal, scales=None) -> bytes:
        """``(table, plan)`` of a layer's weights; made once per compilation."""
        key = "linear", id(w), x.cal, tuple(cal), scales is None
        if key not in self.image.tables and scales is not None:
            q = np.rint(np.float64(w) / scales)
            if np.abs(q * scales - w).max() > 1e-3 * np.min(scales):
                raise ValueError("the weights do not lie on the grid of the scales")
            q = np.pad(q.T.astype(np.int8), ((0, 0), (0, ng.r16(len(w)) - len(w))))
            m = (x.cal[0] * np.float64(scales) / cal[0]).astype(np.float32)
            bias = cal[1] - x.cal[1] * q.sum(1, dtype=np.int64) * np.float64(m)
            self.image.tables[key] = le.nibble_table(q, bias, m).tobytes()
        if key not in self.image.tables:
            par = lg.params(w, *x.cal, *cal, bits=16)
            jobs = lg.io_jobs(w.shape[0], 1, 1, 16) + lg.io_jobs(w.shape[1], 1, 1, 16)
            self.image.tables[key] = par[: -20 * len(jobs)]
        return self.image.tables[key]

    def _slot(self, size: int) -> tuple[int, list]:
        """Ring memory for a chunk, and the signals after which it is free."""
        if self.ring is None:
            left = self.mem.high - self.mem.at
            room = max(left // 2, left - RESERVE)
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

    def linear(self, x: Codes, w: np.ndarray, cal, into=None, scales=None) -> Codes:
        """``x @ w`` for constant ``w [width, outputs]``. Copy engines 3 and 4 bring
        the weights chunk by chunk to a ring that all layers share, as soon as there
        is room, so they work ahead of the other engines. ``scales``: one
        for each output, for 4-bit weights; ``w`` is a multiple (-8 to 7) of them."""
        k, n = w.shape
        four = scales is not None
        if four and n % 32:
            raise ValueError("linear: 4-bit weights need a multiple of 32 outputs")
        if x.kind != UNSIGNED or not x.shared or x.width != k:
            raise ValueError("linear needs shared unsigned codes of the input width")
        if not 1 <= x.rows <= ROWS_MAX:
            raise ValueError(f"linear: 1 to {ROWS_MAX} rows")
        wide, R = ng.r16(k), x.rows
        pairs = le.u16_segments(wide)
        S, seg_in = len(pairs), [2 * v for v in pairs]
        # bytes of the 32 outputs of a segment, and where they start
        sizes = [16 * le._u16_row_bytes(v) // (1 + four) + 256 for v in pairs]
        seg_off, G = [sum(sizes[:i]) for i in range(S)], sum(sizes)
        if S == 1 and not x.dense:
            raise ValueError("linear: a part of a tensor needs over 576 columns")
        table = self.image.place(self._weights(w, x, cal, scales))
        self._sync()
        out = self._new(into, R, n, *cal, UNSIGNED, True)
        marks = self.mem.at, self.mem.scratch
        chunks = range(self.core, -(-n // 32), self.cores)
        sums = {e: [self.mem((256 if four and S > 2 else 128) * R) for _ in range(2 if S > 1 else 0)] for e in self.mats}  # fmt: skip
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
            whole = outs == 32 and not four
            e_copy, copy = copies[self.turns % 2]
            self.turns += 1
            src = table + c * G
            for sg in range(S):
                ks, ln, rq = seg_in[sg], sizes[sg] * outs // 32, 8 * outs
                kind = (
                    "F" if S == 1 else "A" if sg == 0 else "B" if sg == S - 1 else "M"
                )
                dst, users = self._slot(ln)
                for of, k_sig in users:
                    if k_sig is None:
                        raise ValueError("the weight ring is too small for this layer")
                    self._wait(e_copy, wait(of, k_sig))
                copy.load(src + seg_off[sg] * outs // 32, dst, ln)
                loaded = self.signal(e_copy, copy)
                blocks = -(-ks // 36)
                self._wait(e, loaded)
                for reg in (0x300, 0x310, 0x320, 0x330):  # left by a matmul
                    if q.state.get(reg):
                        q.write(reg, 0)
                first = dst - self.ring[0]
                slot = [first, first + ln, e, None]
                self.held.append(slot)
                if four and kind in "AM":
                    # loaded for 2 x 32 outputs, 16 of each are used: pieces of 16 biases
                    # or multipliers and the 16 after them, and rows of weights that end
                    # after the chunk
                    lg.load_requant(q, dst + ln - rq, 128, blocks, True, four, 4)
                    lg.stage_weights(q, dst, 2 * (ln - rq), blocks, True, 2, four)
                else:
                    lg.load_requant(q, dst + ln - rq, rq, blocks, whole, four)
                    lg.stage_weights(q, dst, ln - rq, blocks, whole, 2, four)
                if st["staged"]:
                    q.write(0x230, 0x11FF03)
                    q.launch(0x3000000)  # with the product staged before it
                    self._computed(st, e, q)
                else:
                    q.launch(0x2000000)
                self._wait(e, ready)
                lg.stage_compute(
                    q, kind, x.at + 2 * sum(seg_in[:sg]), x.stride if R > 1 else 0, ks,
                    R, outs, 2, x.zp, sums[e][(i // 2) % 2] if S > 1 else 0,
                    out.at + 64 * c, min(32, n - 32 * c), out.stride, four, sg == S - 2,
                )  # fmt: skip
                st["staged"] = True
                st["last"] = slot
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
        """Signal that the segment computed last is done, so its slot is free."""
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
        return Planes(k, n, turned, mg.segments(k), part)

    def archive(self, k: int, last: int, n: int) -> Planes:
        """Memory for the planes of a ``[k, n]`` operand of which ``split_last`` makes the
        ``last`` rows and ``fetch_planes`` brings the others."""
        if not 16 <= last <= mg.SEGMENT or last % 16 or n % 16 or (k - last) % 16:
            raise ValueError(f"archive {k}x{n}: the last {last} rows are not supported")
        self._sync()
        first = k - last
        segs = [*mg.segments(first), (first, last)]
        high, low, whole = self.mem(k * n), self.mem(k * n), self.mem(2 * last * n)
        part = [(whole, high + i * n, low + i * n) for i, _ in segs]
        return Planes(k, n, False, segs, part)

    def fetch_planes(self, names, at: int, to: Planes, size: int, again: bool):
        """Bytes ``at`` on of two inputs of bytes to the start of the high and of the low
        plane, by copy engine 4. ``again``: the memory has been used before."""
        for name in names:
            if self.image.codes.get(name) != 1:
                raise ValueError(f"{name}: not an input of bytes")
            if not 0 <= at <= int(np.prod(self.image.shapes[name])) - size:
                raise ValueError(f"{name}: elements outside")
        _, high, low = to.part[0]
        if self.open and high in self.open[1]:  # the main engine need not wait
            for w in self.open[0]:
                self._wait(self.e_consts, w)
        elif again:
            self._wait(self.e_consts, self.signal(self.e_main, self.main))
        slot = self.consts.blob_slot
        for name, dst in zip(names, (high, low), strict=True):
            self.consts.blob_slot = gs.slot_io(self.image.names.index(name))
            self.consts.load(at, dst, size)
        self.consts.blob_slot = slot
        self.coming[high] = self.signal(self.e_consts, self.consts)

    def split_rows(self, b: Codes, to: Planes, first: int) -> None:
        """The planes of rows ``first`` on of a ``turned`` operand from codes ``b``."""
        k = to.k
        if b.kind != SIGNED or b.shared or not to.turned or b.stride != 2 * k:
            raise ValueError("split_rows needs private signed codes without gaps")
        if first + b.rows > to.n:
            raise ValueError("split_rows: rows outside")
        if self.open and self.open[1] & {to.part[0][1], b.root}:
            self._sync()
        self._use(b, "all")
        if to.part[0][1] in self.going:  # rows made before must have left
            w = self.going.pop(to.part[0][1])
            self._wait(self.e_main, w)
        part = [tuple(v + first * k for v in to.part[0])]
        self._split(b, [(0, k)], b.rows, part, True)

    def emit_rows(self, names, x: Planes, first: int, rows: int, at: int) -> None:
        """Write the high and the low bytes of ``rows`` rows that ``split_rows`` made to two
        outputs of bytes, from byte ``at`` on, by copy engine 4."""
        self._wait(self.e_consts, self.signal(self.e_main, self.main))
        size = rows * x.k
        for name, plane in zip(names, x.part[0][1:], strict=True):
            if self.image.codes.get(name) != 1 or not x.turned:
                raise ValueError(f"{name}: emit_rows needs an output of bytes")
            if not 0 <= at <= int(np.prod(self.image.shapes[name])) - size:
                raise ValueError(f"{name}: elements outside")
            slot = gs.slot_io(self.image.names.index(name))
            self.consts.save(plane + first * x.k, slot, at, size)
        self.going[x.part[0][1]] = self.signal(self.e_consts, self.consts)

    def split_last(self, b: Codes, to: Planes) -> None:
        """The last segment of an ``archive``."""
        if b.kind != SIGNED or b.shared or (b.rows, b.width) != (to.segs[-1][1], to.n):
            raise ValueError("split_last needs the private signed codes of the segment")
        if self.open and self.open[1] & {to.part[0][1], b.root}:
            self._sync()
        self._use(b, "all")
        self._split(b, [(0, b.rows)], b.width, to.part[-1:], False)

    def _split(self, b: Codes, segs, width, part, turned) -> None:
        mg.split_bytes(
            self.e_main, self.main, self.e_turn, self.turn, self.signal,
            segs, width, (b.at, b.stride), part, turned,
        )  # fmt: skip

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
        self._split(b, planes.segs, ng.r16(n), planes.part, planes.turned)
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
        segs, wide = b.segs, ng.r16(b.n)
        outs = min(mg.job_outs(b.k), wide)
        grid = {"a": (a.scale * scale, 0), "b": (b.scale, 0), "y": cal}
        block = mg.requant_words(grid, outs)
        rq = self.constant(block)
        out = self._new(into, a.rows, b.n, *cal, UNSIGNED)
        marks = self.mem.at, self.mem.scratch
        sums = [self.mem(4 * a.rows * outs) for _ in range(min(2, -(-wide // outs)))]
        root = b.part[0][1]
        ready = [self.coming.pop(root)] if root in self.coming else []
        waits = mg.products(
            self.mats, self.signal, segs, a.rows, wide, outs, (rq, rq + len(block) // 2),
            a.at, b.part, lambda own, _: sums[own], (out.at, out.stride),
            [self.signal(self.e_main, self.main), *ready], a.kind == SHIFTED,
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
    program, inputs, outputs, cores=1, codes=None, ring=None
) -> tuple[list, bytes]:
    """``(queues, npu_params)`` of ``program(p)`` on each core. It runs until the sizes
    that addresses depend on no longer change."""
    sizes, tables = (0, 0, 0), {}
    for _ in range(5):
        image, own = Image(inputs, outputs, sizes, tables, codes, ring), {}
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


def build(program, inputs, outputs, cores=1, codes=None, ring=None):
    """The compiled model of ``program``; tensors are ``(name, shape)``. ``codes``:
    bytes per element (2 or 1) of those that hold codes, not float32. ``ring``: bytes of weights each
    core holds at once."""
    queues, par = compile_queues(program, inputs, outputs, cores, codes, ring)
    return ng.wrap(queues, par, list(inputs), list(outputs), cores, codes)


# -- attention -------------------------------------------------------------------


def attention_io(heads: int, rows: int, slots: int, size: int) -> tuple[list, list]:
    cache = [heads, slots, size]
    inputs = [("k", cache), ("q", [heads, rows, size]), ("v", cache)]
    return inputs, [("y", [heads, rows, size])]


def attention(
    heads: int, rows: int, slots: int, size: int, scale: float, cal: dict, codes=False
):
    """``softmax(q @ k.T * scale) @ v`` per head, as a program for ``build``. With
    ``codes`` ``k`` and ``v`` are inputs of signed 16-bit codes (``build(codes={"k": 2, "v": 2})``)."""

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
    return build(program, *io, cores, dict.fromkeys("kv", 2) if codes else None)


def signed_codes(x: np.ndarray, cal) -> np.ndarray:
    """What ``load`` makes of a float32 input: the contents of a 16-bit one."""
    return np.clip(np.rint(x * (1 / np.float32(cal[0]))), -32768, 32767).astype("<i2")


class Shape(NamedTuple):
    """The attention half of a decoder layer: ``heads`` query heads of ``size``, of which
    ``heads / cached`` share a head of the cache of ``slots`` positions; the last ``rows``
    positions are new. The last ``recent`` positions of the cache of v are passed as codes
    (0: as many as leave whole segments of a product). ``in_place``: the new positions come
    out as the cache is passed, in outputs of the cache's shape of which only the first
    ``rows`` positions of each head are written. A host that binds them to the cache
    itself, ``n`` positions further on, has them at position ``n`` without a copy."""

    rows: int
    slots: int
    heads: int
    cached: int
    size: int
    recent: int = 0
    in_place: bool = False

    @property
    def last(self) -> int:
        if self.recent:
            return self.recent
        whole = (self.slots - ng.r16(self.rows)) // mg.SEGMENT
        return self.slots - whole * mg.SEGMENT


def decoder_attention(sh: Shape, w: dict, eps: float, scale: float, cal: dict):
    """``x + norm(attention(norm(x)))`` as a program for ``build``: projections ``qkv`` and
    ``o``, norms of q and k, rotary position, cache, mask. ``w``: the matrices ``qkv`` (the
    outputs are q, k, v) and ``o`` and the gains ``g_in``, ``g_q``, ``g_k``, ``g_out``.

    Inputs: ``x``; ``cos`` and ``rot`` (minus the sines, then the sines) of the new
    positions; ``mask``, added to the scores; the cache without the new positions, as
    ``cache_inputs`` arranges it. Outputs: ``y`` and the new positions of the cache as
    signed 16-bit codes on the grids ``k`` and ``v`` of ``cal``."""
    part = attention_part(sh, w, eps, scale, cal)

    def program(p: Program) -> None:
        y, _ = part(p)
        p.store("y", y)

    return program


def _project(p: Program, x: Codes, c, weights: dict, of: str, gain, massive, cal, name: str):  # fmt: skip
    """``x @ weights[of]``, plus the channel ``massive`` that is kept apart in ``c``, whose
    factor of the norm is ``gain``."""
    w, scales = weights[of], weights.get(of + "_scales")
    if massive is None:
        return p.linear(x, w, cal[name], scales=scales)
    rest = w.copy()
    rest[massive] = 0
    y = p.linear(x, rest, cal[name + "_m"], scales=scales)
    row = np.float64(w[massive]) * gain
    return p.add_outer(y, c, row, cal[name + "_c"], cal[name])


def attention_part(
    sh: Shape, w: dict, eps: float, scale: float, cal: dict, massive=None
):
    """``decoder_attention`` without the last store: a function of the ``Program`` that
    returns the residual stream and, with ``massive``, that channel, which then is an input
    of its own, ``c``, and 0 in ``x``."""
    rows, slots, heads, cached, size = sh[:5]
    last = sh.last
    archive = slots - last
    width, past, each = w["qkv"].shape[0], slots - rows, heads // cached
    full = heads * size

    def turn(p: Program, x: Codes, cos, rot, name: str, cal_y, into=None) -> Codes:
        """Rotary position on ``x [positions, size]``."""
        half = size // 2
        a = p.mul(x, cos, cal[name + "_cos"])
        b = p._new(None, x.rows, size, *cal[name + "_sin"], UNSIGNED)
        for one, other in ((0, half), (half, 0)):
            p.mul(
                x.columns(other, half), rot.columns(one, half), cal[name + "_sin"],
                into=b.columns(one, half),
            )  # fmt: skip
        return p.recode(p.add(a, b, cal[name + "_turned"], into=a), cal_y, SIGNED, into=into or b)  # fmt: skip

    def program(p: Program) -> tuple:
        first, count = mg.shares(heads, 1, p.cores)[p.core]
        own = range(first, first + count)
        # Heads of one cache head are computed together, as more rows of one product:
        # the matrix engines then read the cache once.
        groups = {}
        for h in own:
            groups.setdefault(h // each, []).append(h)
        most = max(1, min(max(map(len, groups.values()), default=1), ROWS_MAX // rows))
        # Before all else, so that nothing has used this memory when the copy engine fills
        # it, which can be as soon as it has the weights of the first projection.
        s = p._new(None, most * rows, slots, *cal["s"], UNSIGNED)
        # memory for two cache heads, if there is room: one is brought while the
        # other is used
        space = 4 * slots * size + 4 * last * size
        spare = p.image.ring + (p.room() >> 3)
        sets = min(len(groups), 2 if p.room() > 2 * space + spare else 1)
        store = [
            (
                p.planes(size, slots, turned=True),
                p.archive(slots, last, size),
                p._new(None, last, size, *cal["v"], SIGNED),
            )
            for _ in range(sets)
        ]
        x = p.load("x", (rows, width), cal["x"], kind=UNSIGNED, shared=True)
        cos, rot = (p.load(t, (rows, size), cal[t], kind=UNSIGNED) for t in ("cos", "rot"))  # fmt: skip
        cos, rot = (p.repeat(t, most) for t in (cos, rot))
        mask = p.load("mask", (rows, slots), cal["mask"], kind=UNSIGNED, shared=True)
        if massive is None:
            c = apart = None
            n = p.rms(x, w["g_in"], eps, cal["norm"])
        else:
            at, own_rows = p.share(rows)
            c = p.load("c", (min(own_rows, 1), max(own_rows, 1)), cal["c"], at, kind=UNSIGNED)  # fmt: skip
            n, apart = p.rms(x, w["g_in"], eps, cal["norm"], more=c)
        gain = None if massive is None else w["g_in"][massive]
        qkv = _project(p, n, apart, w, "qkv", gain, massive, cal, "qkv")
        att = p._new(None, rows, full, *cal["att"], UNSIGNED, True)
        qkv_own, mask, att_own = p.own(qkv), p.own(mask), p.own(att)

        def heads_of(at: int, n: int) -> Codes:
            """``[n * rows, size]`` from ``n * size`` columns of the projection."""
            if rows == 1:
                return qkv_own.columns(at, n * size)._replace(rows=n, width=size, stride=2 * size)  # fmt: skip
            out = p._new(None, n * rows, size, *cal["qkv"], UNSIGNED)
            for i in range(n):
                p.copy(qkv_own.columns(at + i * size, size), out.part(i * rows, rows))
            return out

        def new(name: str, j: int, into: Codes | None) -> Codes:
            """The new positions of cache head ``j``."""
            if name == "k":
                k = p.rms(heads_of(full + j * size, 1), w["g_k"], eps, cal["k_norm"])
                return turn(p, k, cos.part(0, rows), rot.part(0, rows), "k", cal["k"], into)  # fmt: skip
            v = qkv_own.columns(full + (cached + j) * size, size)
            return p.recode(v, cal["v"], SIGNED, into)

        # one core writes the new positions of a head; they need memory of their own,
        # because the copy engine reads it at a time of its choice
        leaving = {
            (t, h // each): p._new(None, rows, size, *cal[t], SIGNED)
            for h in own
            for t in "kv"
            if h % each == 0
        }

        def bring(i: int, j: int) -> None:
            """The past of cache head ``j`` to memory ``i % sets``."""
            k, v, recent = store[i % sets]
            if past:
                p.fetch_planes(("k_high", "k_low"), j * past * size, k, past * size, i >= sets)  # fmt: skip
            if archive:
                p.fetch_planes(("v_high", "v_low"), j * archive * size, v, archive * size, i >= sets)  # fmt: skip
            if last > rows:
                n = last - rows
                p.fetch(
                    "v_recent", (n, size), cal["v"], j * n * size, recent.part(0, n)
                )

        def late(name: str, j: int) -> Codes:
            x = new(name, j, leaving.get((name, j)))
            if (name, j) in leaving and not (sh.in_place and name == "k"):
                p.emit(name + "_new", x, j * size * (last - rows if sh.in_place else rows))
            return x

        order = list(groups)
        for i, j in enumerate(order[:sets]):
            bring(i, j)
        for i, j in enumerate(order):
            k, v, recent = store[i % sets]
            marks = p.mem.at, p.mem.scratch
            p.split_rows(late("k", j), k, past)
            if sh.in_place and ("k", j) in leaving:
                names = "k_high_new", "k_low_new"
                p.emit_rows(names, k, past, rows, j * past * size)
            k = k._replace(scale=cal["k"][0])
            for at in range(0, len(groups[j]), most):
                h, n = groups[j][at], len(groups[j][at : at + most])
                before = p.mem.at, p.mem.scratch
                q = p.rms(heads_of(h * size, n), w["g_q"], eps, cal["q_norm"])
                q = turn(p, q, cos.part(0, n * rows), rot.part(0, n * rows), "q", cal["q"])  # fmt: skip
                scores = p.multiply(q, k, cal["s"], scale=scale, into=s)
                if at == 0:
                    p.copy(late("v", j), recent.part(last - rows, rows))
                    p.split_last(recent, v)
                    v = v._replace(scale=cal["v"][0])
                for m in range(n):
                    part = scores.part(m * rows, rows)
                    p.add(part, mask, cal["sm"], into=part)
                scores = scores._replace(scale=cal["sm"][0], zp=cal["sm"][1])
                # a head at a time: softmax needs as much memory again as its result
                each_time = n * rows if rows == 1 else rows
                for m in range(0, n * rows, each_time):
                    part = scores.part(m, each_time)
                    prob = p.softmax(part, cal["w"][0], into=part, shifted=True)
                prob = prob._replace(at=scores.at, rows=n * rows)
                to = att_own.columns(h * size, n * size)
                if rows == 1:
                    p.multiply(prob, v, cal["att"], into=to._replace(rows=n, width=size, stride=2 * size))  # fmt: skip
                    p.release_later(before)
                else:
                    y = p.multiply(prob, v, cal["att"])
                    for m in range(n):
                        p.copy(y.part(m * rows, rows), att_own.columns((h + m) * size, size))  # fmt: skip
                    p.release(before)
            if i + sets < len(order):
                bring(i + sets, order[i + sets])
            p.release(marks)
        o = p.linear(p.share_again(att), w["o"], cal["o"], scales=w.get("o_scales"))
        o = p.rms(o, w["g_out"], eps, cal["post"], into=o)
        if massive is not None:
            c = p.add(c, p.column(o, massive), cal["c_y"], into=c)
        return p.add(x, o, cal["y"], into=x), c

    return program


def decoder_attention_io(sh: Shape, width: int) -> tuple[list, list, tuple]:
    """``(inputs, outputs, bytes per element of those that hold codes)``."""
    rows, slots, _, cached, size = sh[:5]
    past, archive, new = slots - rows, slots - sh.last, [cached, rows, size]
    ins = [("x", [rows, width]), ("cos", [rows, size]), ("rot", [rows, size])]
    ins.append(("mask", [rows, slots]))
    if past:
        ins += [(n, [cached, past, size]) for n in ("k_high", "k_low")]
    if archive:
        ins += [(n, [cached, archive * size]) for n in ("v_high", "v_low")]
    if sh.last > rows:
        ins.append(("v_recent", [cached, sh.last - rows, size]))
    outs = [("y", [rows, width]), ("k_new", new), ("v_new", new)]
    if sh.in_place:
        if not past or sh.last < 2 * rows:
            raise ValueError("in_place: the cache has no room for new positions")
        outs = [outs[0], *((n + "_new", s) for n, s in ins if n in ("k_high", "k_low"))]
        outs.append(("v_new", ins[-1][1]))
    names = [n for n, _ in ins[4:]]
    codes = {n: 1 if n.endswith(("high", "low")) else 2 for n in names}
    return ins, outs, codes | {n: 2 if n in ("k_new", "v_new") else 1 for n, _ in outs[1:]}


def cache_inputs(sh: Shape, k: np.ndarray, v: np.ndarray) -> dict:
    """The cache inputs of ``decoder_attention`` from signed 16-bit codes ``[cached,
    slots - rows, size]``. Of k the high and low bytes, so that a position is one run of
    bytes. Of v the high and low bytes of all but the last positions, per segment of a
    product one run of positions for each column, then the last positions as codes. A
    model does not depend on the order of the positions but for ``mask``, so a host can
    move positions from ``v_recent`` to the bytes many at a time."""
    archive = sh.slots - sh.last
    out = {}
    if sh.slots > sh.rows:
        out |= {"k_high": (k >> 8).astype("i1"), "k_low": k.astype("u1")}
    if archive:
        runs = [v[:, i : i + n].swapaxes(1, 2) for i, n in mg.segments(archive)]
        flat = np.concatenate([r.reshape(sh.cached, -1) for r in runs], 1)
        out |= {"v_high": (flat >> 8).astype("i1"), "v_low": flat.astype("u1")}
    if sh.last > sh.rows:
        out["v_recent"] = v[:, archive:]
    return {n: np.ascontiguousarray(x) for n, x in out.items()}


def decoder_attention_inputs(sh: Shape, x: dict, cal: dict) -> dict:
    """The contents of the model's inputs for the float32 ones ``x``."""
    given = {n: a for n, a in x.items() if n not in ("k", "v")}
    if sh.slots == sh.rows:
        return given
    return given | cache_inputs(sh, *(signed_codes(x[t], cal[t]) for t in "kv"))


def random_decoder_layer(sh: Shape, width: int, inner: int, massive: int, seed=0):
    """``(weights, eps, scale, inputs)`` of a layer whose channel ``massive`` is large."""
    w, eps, scale, x = random_decoder_attention(sh, width, seed)
    rng = np.random.default_rng([seed, *sh, width, inner])
    w["gate_up"] = (rng.standard_normal((width, 2 * inner)) / width**0.5).astype("f4")
    w["down"] = (rng.standard_normal((inner, width)) / inner**0.5).astype("f4")
    w |= {g: rng.uniform(0.5, 1.5, width).astype("f4") for g in ("g_pre", "g_post")}
    x["x"][:, massive] = rng.uniform(100, 200, sh.rows)
    return w, eps, scale, x


def four_bits(w: dict, names=("qkv", "o", "gate_up", "down")) -> dict:
    """The layer with these weights rounded to 4 bits, one scale for each output. Codes of
    a better method (GPTQ) go in the same way: ``codes * scales`` and the scales."""
    w = dict(w)
    for n in names:
        s = np.maximum(np.abs(w[n]).max(0), 1e-12).astype(np.float32) / np.float32(7.5)
        w[n] = (np.clip(np.rint(w[n] / s), -8, 7) * s).astype(np.float32)
        w[n + "_scales"] = s
    return w


def _take_out(t: dict, massive: int) -> None:
    if "c" not in t:
        t["c"] = t["x"][:, massive].reshape(1, -1)
        t["x"] = t["x"].copy()
    t["x"][:, massive] = 0


def _projected(t: dict, name: str, w, gain, eps: float, massive) -> None:
    """``norm(x) @ w`` as ``t[name]``, and its parts for a channel kept apart."""
    w, gain = np.float64(w), np.float64(gain)
    c = 0 if massive is None else t["c"].T
    size = t["x"].shape[-1]
    rt = np.sqrt((np.square(t["x"]).sum(-1, keepdims=True) + c * c) / size + eps)
    t[name] = t["x"] / rt * gain @ w
    if massive is not None:
        t[name + "_m"], t[name + "_c"] = t[name], c / rt * gain[massive] * w[massive]
        t[name] = t[name + "_m"] + t[name + "_c"]


def _residual(t: dict, d: np.ndarray, massive) -> None:
    if massive is not None:
        t["c_y"] = t["c"] + d[:, massive]
        d = d.copy()
        d[:, massive] = 0
    t["y"] = t["x"] + d


def calibrate_norm(x: np.ndarray, g, eps: float, c=None) -> dict:
    """``norm_gen.calibrate``, or for ``rms(more=c)``, a channel ``c [1, rows]`` that is 0
    in ``x``."""
    if c is None:
        return ng.calibrate(x, g, eps)
    c = c.reshape(-1, 1)
    t = {"a": x, "c": c, "sq": x * x, "sqc": c * c, "eps": np.array([eps])}
    t["mean"] = t["sq"].mean(-1, keepdims=True)
    t["ms"] = t["mean"] + t["sqc"] / x.shape[-1]
    t["var"] = t["ms"] + eps
    t["rt"] = np.sqrt(t["var"])
    t["unit"], t["unitc"] = x / t["rt"], c / t["rt"]
    if g is not None:
        t["g"], t["y"] = np.asarray(g, np.float64), t["unit"] * g
    return {n: ng.minmax16(v) for n, v in t.items()}


def mlp_part_values(x: np.ndarray, c, w: dict, eps: float, massive=None) -> dict:
    """Every tensor of ``mlp_part`` in float64."""

    def norm(v, g, eps=eps):
        return v / np.sqrt((v * v).mean(-1, keepdims=True) + eps) * g

    t = {"x": np.float64(x)} | ({} if c is None else {"c": np.float64(c)})
    _projected(t, "both", w["gate_up"], w["g_pre"], eps, massive)
    gate, t["up"] = np.split(t["both"], 2, -1)
    t["act"] = ng.silu(gate)
    t["prod"] = norm(t["act"], 1, TINY) * norm(t["up"], 1, TINY)
    t["down"] = t["prod"] @ np.float64(w["down"])
    _residual(t, norm(t["down"], w["g_post"]), massive)
    return t


def decoder_layer_values(sh, w, eps, scale, x, massive) -> dict:
    """``{"attention": ..., "mlp": ...}``: every tensor in float64. ``x["x"]`` is the whole
    residual stream."""
    a = decoder_attention_values(sh, w, eps, scale, x, massive)
    return {"attention": a, "mlp": mlp_part_values(a["y"], a["c_y"], w, eps, massive)}


def calibrate_decoder_layer(sh, w, eps, scale, x, massive) -> dict:
    a = calibrate_decoder_attention(sh, w, eps, scale, x, massive)
    t = decoder_layer_values(sh, w, eps, scale, x, massive)["mlp"]
    m = {n: ng.minmax16(v) for n, v in t.items()}
    m["norm"] = calibrate_norm(t["x"], w["g_pre"], eps, t["c"])
    m["gate_unit"] = calibrate_norm(t["act"], None, TINY)
    m["up_unit"] = calibrate_norm(t["up"], None, TINY) | {"a": m["both"]}
    m["post"] = calibrate_norm(t["down"], w["g_post"], eps)
    return fit_sums({"attention": a, "mlp": m})


def sum_grid(y, *parts) -> tuple[float, int]:
    """The grid ``y``, widened as far as the adder of ``parts`` needs."""
    low, high = -y[1] * y[0], (65535 - y[1]) * y[0]
    zeros = sum(s * zp for s, zp in parts)
    low = min(low, (high - zeros) / 2 * (1.01 if high < zeros else 0.99))
    scale, zp = ng.minmax16(np.array([low, high]))
    return max(scale, 0.501 * max(s for s, _ in parts)), zp


def fit_sums(cal: dict) -> dict:
    """The adder needs an output step of at least half of each input step, and its offset,
    in output steps ``zp - (sum of the inputs' zeros)``, must stay under 65536. A sum whose
    parts cancel may have neither: widen those grids, and all copies of them."""
    a, m = (dict(cal[half]) for half in ("attention", "mlp"))

    def fit(t: dict, name: str, *parts) -> None:
        t[name] = sum_grid(t[name], *parts)

    for t, name in ((a, "qkv"), (m, "both")):
        fit(t, name, t[name + "_m"], t[name + "_c"])
    for n in ("q", "k"):
        fit(a, n + "_turned", a[n + "_cos"], a[n + "_sin"])
        a[n + "_norm"] = a[n + "_norm"] | {"a": a["qkv"]}
    fit(a, "sm", a["s"], a["mask"])
    fit(a, "y", a["x"], a["post"]["y"])
    fit(a, "c_y", a["c"], a["post"]["y"])
    m["x"], m["c"] = a["y"], a["c_y"]
    m["norm"] = m["norm"] | {"a": m["x"], "c": m["c"]}
    m["up_unit"] = m["up_unit"] | {"a": m["both"]}
    fit(m, "y", m["x"], m["post"]["y"])
    fit(m, "c_y", m["c"], m["post"]["y"])
    return {"attention": a, "mlp": m}


def merge_calibrations(cals: list[dict]) -> dict:
    """Grids that cover the ranges of all of ``cals`` (nested alike); for a layer pass the
    result to ``fit_sums``."""
    out = {}
    for name, first in cals[0].items():
        all_of = [c[name] for c in cals]
        if isinstance(first, dict):
            out[name] = merge_calibrations(all_of)
        elif not any(zp for _, zp in all_of):
            out[name] = (max(s for s, _ in all_of), 0)
        else:
            ends = [((0 - zp) * s, (65535 - zp) * s) for s, zp in all_of]
            out[name] = ng.minmax16(np.array(ends))
    return out


def decoder_layer_inputs(sh: Shape, x: dict, cal: dict, massive: int) -> dict:
    """The contents of the model's inputs. ``x["x"]`` is the whole residual stream."""
    rest = x["x"].copy()
    rest[:, massive] = 0
    apart = {"x": rest, "c": np.ascontiguousarray(x["x"][:, massive].reshape(1, -1))}
    return decoder_attention_inputs(sh, x | apart, cal["attention"])


def decoder_layer_model(sh, w, eps, scale, cal, massive, cores=1, ring=0x100000, drop=False):  # fmt: skip
    ins, outs, codes = decoder_layer_io(sh, w["qkv"].shape[0], drop)
    program = decoder_layer(sh, w, eps, scale, cal, massive, drop)
    return build(program, ins, outs, cores, codes, ring)


def decoder_attention_values(sh: Shape, w: dict, eps: float, scale: float, x: dict, massive=None) -> dict:  # fmt: skip
    """Every tensor of ``decoder_attention`` in float64. ``x["k"]`` and ``x["v"]`` are
    float caches here. With ``massive`` that channel is taken out of ``x`` (or is ``c``)."""
    rows, _, heads, cached, size = sh[:5]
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
    if massive is not None:
        _take_out(t, massive)
    _projected(t, "qkv", w["qkv"], w["g_in"], eps, massive)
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
    _residual(t, norm(t["o"], w["g_out"]), massive)
    return t


def calibrate_decoder_attention(sh, w, eps, scale, x, massive=None) -> dict:
    t = decoder_attention_values(sh, w, eps, scale, x, massive)
    cal = {n: ng.minmax16(v) for n, v in t.items()}
    cal |= {n: (float(np.abs(t[n]).max()) / 32767.5, 0) for n in "qkv"}
    cal["w"] = (float(t["w"].max()) / 65535, 0)
    for name, of, g in (("q_norm", "q0", "g_q"), ("k_norm", "k0", "g_k"), ("post", "o", "g_out")):  # fmt: skip
        cal[name] = ng.calibrate(t[of], w[g], eps)
    cal["norm"] = calibrate_norm(t["x"], w["g_in"], eps, t.get("c"))
    # q and k are parts of one tensor, so their norms read its grid
    cal["q_norm"]["a"] = cal["k_norm"]["a"] = cal["qkv"]
    return cal


def decoder_attention_model(sh, w, eps, scale, cal, cores=1, ring=0xC0000):
    ins, outs, codes = decoder_attention_io(sh, w["qkv"].shape[0])
    program = decoder_attention(sh, w, eps, scale, cal)
    return build(program, ins, outs, cores, codes, ring)


def random_decoder_attention(sh: Shape, width: int, seed: int = 0):
    """``(weights, eps, scale, inputs)`` with a causal mask."""
    rows, slots, heads, cached, size = sh[:5]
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


def mlp_part(w: dict, eps: float, cal: dict, massive=None):
    """The MLP half of PLaMo 3's layer, a function of a ``Program``, the residual stream and
    the channel kept apart: ``x + norm(down(unit(silu(gate)) * unit(up)))``, where ``unit``
    is a norm without a factor. The last norm undoes it; it keeps the products of all rows
    in one range. ``w``: ``gate_up``, ``down``, ``g_pre``, ``g_post``;
    ``gate_up_scales`` and ``down_scales`` for 4-bit weights (see ``linear``)."""
    half = w["gate_up"].shape[1] // 2

    def part(p: Program, x: Codes, c) -> tuple:
        if massive is None:
            n, apart, gain = p.rms(x, w["g_pre"], eps, cal["norm"]), None, None
        else:
            n, apart = p.rms(x, w["g_pre"], eps, cal["norm"], more=c)
            gain = w["g_pre"][massive]
        both = _project(p, n, apart, w, "gate_up", gain, massive, cal, "both")
        gate, up = both.columns(0, half), both.columns(half, half)
        gate = p.silu(gate, cal["act"], into=gate)
        gate = p.rms(gate, None, TINY, cal["gate_unit"], into=gate)
        up = p.rms(up, None, TINY, cal["up_unit"], into=up)
        prod = p.mul(gate, up, cal["prod"], into=gate)
        d = p.linear(prod, w["down"], cal["down"], scales=w.get("down_scales"))
        d = p.rms(d, w["g_post"], eps, cal["post"], into=d)
        if massive is not None:
            c = p.add(c, p.column(d, massive), cal["c_y"], into=c)
        return p.add(x, d, cal["y"], into=x), c

    return part


TINY = 1e-12  # epsilon of a norm that only sets the range


def decoder_layer(
    sh: Shape, w: dict, eps: float, scale: float, cal: dict, massive: int, drop=False
):
    """A whole layer of PLaMo 3 as a program for ``build``. ``w``: the weights of both
    halves. ``cal``: ``calibrate_decoder_layer``. ``massive``: the channel of the residual
    stream whose values are far larger than the others', kept apart from them.

    Inputs and outputs are those of ``decoder_attention``, and ``c [1, rows]`` and ``c_y``,
    the massive channel. It must be 0 in ``x`` and is 0 in ``y``. ``drop``: ``y`` comes
    without it, which needs it to be the last one."""
    width = w["qkv"].shape[0]
    if drop and massive != width - 1:
        raise ValueError("only the last channel can be dropped")
    first = attention_part(sh, w, eps, scale, cal["attention"], massive)
    second = mlp_part(w, eps, cal["mlp"], massive)

    def program(p: Program) -> None:
        marks = p.mem.at, p.mem.scratch
        x, c = first(p)
        p.release(marks, wait_for_copies=True)
        if p.share(sh.rows)[1]:  # what is left of the first half, to its start
            c = p.copy(c, p.mine(sh.rows, c.cal))
        p.free_after(x)
        x, c = second(p, x, c)
        p.store("y", x.columns(0, width - 1) if drop else x)
        p.store("c_y", c, p.share(sh.rows)[0])

    return program


def decoder_layer_io(sh: Shape, width: int, drop=False) -> tuple[list, list, dict]:
    ins, outs, codes = decoder_attention_io(sh, width)
    c, y = [1, sh.rows], ("y", [sh.rows, width - drop])
    return [ins[0], ("c", c), *ins[1:]], [y, ("c_y", c), *outs[1:]], codes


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
