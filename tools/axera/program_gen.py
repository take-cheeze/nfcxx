"""Join generated operations into one AX650 program, with no template.

A ``Program`` holds one core's engine queues and memory. Operations take and return
``Codes``, 16-bit codes in on-chip memory, so only ``load`` and ``store`` move float32
tensors::

    def f(p):
        q, k = p.load("q", (64, 64), cal["q"]), p.load("k", (2048, 64), cal["k"])
        w = p.softmax(p.matmul(q, k, cal["s"], turned=True), cal["w"][0])
        p.store("y", w)

    model = build(f, inputs, outputs, cores=3)

``f`` runs once per core and takes its share of the work by ``p.core``. Every operation
takes ``into``: codes no longer needed, whose memory is used again.

``attention_model`` is the first joined program: ``softmax(q @ k.T * scale) @ v`` for
any number of heads. See ``docs/notes/axera-joined-program.md``.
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
import matmul_gen as mg
import norm_gen as ng
from linear_gen import A2, IO_JOB, KINDS, MEMORY, SCRATCH_BYTES, sig, wait

#: Registers some jobs inherit, with the values they have in a model of one operation.
#: 0x7C0 is left at 0x600 (float32 output) by a DEQUANT job.
BEFORE_SPLIT = dict.fromkeys(
    (0x7C0, 0xB70, 0xBF0, 0xDC0, 0xE80, 0xE90, 0xEA0, 0xEB0, 0xEC0, 0x1B10), 0
)
BEFORE_SOFTMAX = {0x7C0: 0, 0xDC0: 0, 0x1B10: 0, 0x1B50: 4}
BEFORE_SOFTMAX |= dict.fromkeys(range(0xFD0, 0x1050, 0x10), 0)
SIGNED, UNSIGNED, SHIFTED = "signed", "unsigned", "unsigned minus 32768"


class Codes(NamedTuple):
    """``[rows, width]`` 16-bit codes at ``at``; a row takes ``stride`` bytes."""

    at: int
    rows: int
    width: int
    scale: float
    zp: int
    kind: str

    @property
    def stride(self) -> int:
        return 2 * ng.r16(self.width)

    @property
    def size(self) -> int:
        return self.rows * self.stride


class Image:
    """What the cores share: the tensors, and the contents of ``npu_params``.
    ``sizes``: its number of IO jobs and constant bytes, which the addresses in it
    depend on (``compile_queues`` finds them)."""

    def __init__(self, inputs, outputs, sizes=(0, 0)):
        self.shapes = dict([*inputs, *outputs])
        self.names, self.sizes = list(self.shapes), sizes
        self.words, self.const = [], b""


class Program:
    """One core's queues and its share of the memory."""

    def __init__(self, image: Image, core: int = 0, cores: int = 1):
        self.image, self.core, self.cores = image, core, cores
        n_io, kinds = len(image.names), KINDS[cores]
        self.main = mg.MatmulMain(n_io)
        self.turn, self.consts = ng.Copy(3, n_io), ng.Copy(4, n_io)
        self.e_main, self.e_turn, self.e_consts = (
            kinds.index(kind) + core for kind in (2, 1, 4)
        )
        self.mats = {2 * core + i: mg.Matrix(n_io) for i in (1, 0)}
        self.queues = {
            self.e_main: self.main, self.e_turn: self.turn, self.e_consts: self.consts
        } | self.mats  # fmt: skip
        share = MEMORY[cores] // cores // 32 * 32
        self.mem = ng.Memory(cores, core * share, (core + 1) * share)
        self.mem.scratch += core * (SCRATCH_BYTES // cores // 32 * 32)
        self.seen, self.loaded = dict.fromkeys(self.queues, 0), {}
        self.word = self.mem(4)
        # a product still being computed: waits, its operand and result, memory marks
        self.open: tuple | None = None

    def signal(self, e: int, queue) -> int:
        self.seen[e] += 1
        queue.raw(A2, 0, sig(e, self.seen[e]))
        return wait(e, self.seen[e])

    def _sync(self) -> None:
        """Wait for the last product and free its buffers."""
        if self.open:
            waits, _, (self.mem.at, self.mem.scratch) = self.open
            self.open = None
            for w in {w >> 20: w for w in waits}.values():  # an engine's last signal
                self.main.raw(A2, 0, w)

    def _new(self, into: Codes | None, *args) -> Codes:
        """Codes in new memory or in that of ``into``."""
        out = Codes(0, *args)
        if into is None:
            return out._replace(at=self.mem(out.size))
        if into.size < out.size:
            raise ValueError("the memory to use again is too small")
        return out._replace(at=into.at)

    def constant(self, data: bytes) -> int:
        """The address of bytes that copy engine 4 loads at the start. They lie at the
        top of the memory, which no other buffer reaches. The main engine waits for
        them here; the matrix engines wait for a later signal of the main engine."""
        if data not in self.loaded:
            image = self.image
            self.mem.high -= ng.r32(len(data))
            at = self.mem.high
            if at < self.mem.at:
                raise ValueError("the constants do not fit the memory")
            if data not in image.const:
                image.const += data
            self.consts.load(image.const.index(data), at, len(data))
            self.loaded[data] = at
            self.main.raw(A2, 0, self.signal(self.e_consts, self.consts))
        return self.loaded[data]

    def _settle(self, values: dict) -> None:
        """Set what the next job inherits, where an earlier job left something else."""
        for reg, val in values.items():
            if self.main.state.get(reg, 0) != val:
                self.main.write(reg, val)

    def _io(self, name: str, at: int, codes: Codes) -> tuple:
        """Load the offset of element ``at`` of tensor ``name`` for the next job."""
        image = self.image
        size = int(np.prod(image.shapes[name]))
        if not 0 <= at <= size - codes.rows * codes.width:
            raise ValueError(f"{name}: elements outside of {image.shapes[name]}")
        index = image.names.index(name)
        offset = gs.param_offset(*image.sizes, len(image.words))
        self.main.param(gs.slot_param(index), offset, self.word)
        image.words.append(4 * at)
        r, w = codes.rows, codes.width
        if w % 16 == 0 and r * w <= IO_JOB:
            r, w = 1, r * w
        return gs.slot_io(index), self.word, r, w

    # -- operations --------------------------------------------------------------

    def load(self, name: str, shape, cal, at: int = 0, into=None) -> Codes:
        """Elements ``at`` on of a float32 input, as signed codes ``[rows, width]``.
        With ``into`` it can run while a product is computed."""
        if cal[1]:
            raise ValueError(f"{name}: signed codes have zero point 0")
        if into is None or self.open and into.at in self.open[1]:
            self._sync()
        out = self._new(into, *shape, cal[0], 0, SIGNED)
        slot, word, r, w = self._io(name, at, out)
        self.main.quant_s16(slot, word, out.at, cal[0], w, r, out.width, out.stride)
        return out

    def store(self, name: str, x: Codes, at: int = 0) -> None:
        """Write unsigned codes to a float32 output, from element ``at`` on."""
        if x.kind != UNSIGNED:
            raise ValueError(f"{name}: only unsigned codes are written")
        self._sync()
        slot, word, r, w = self._io(name, at, x)
        self.main.dequant_part(slot, word, x.at, x.scale, x.zp, w, r, x.stride, x.width)

    def matmul(
        self, a: Codes, b: Codes, cal, turned=False, scale=1.0, into=None
    ) -> Codes:
        """``a @ b * scale``, or ``a @ b.T * scale`` with ``turned``, on ``cal``'s grid.
        ``b`` may be used again at once, ``a`` after the next operation but ``load``."""
        if a.kind == UNSIGNED or a.zp or b.kind != SIGNED:
            raise ValueError("matmul needs signed codes (a: or a softmax's, shifted)")
        k, n = (b.width, b.rows) if turned else (b.rows, b.width)
        if a.width != k or k % 16 or not 16 <= k <= 8192 or a.rows > mg.ROWS_MAX:
            raise ValueError(f"matmul {a.rows}x{a.width} by {k}x{n} is not supported")
        if turned and (k > mg.SEGMENT or n % 16):
            raise ValueError("b.T needs rows of at most 576 and a multiple of 16 rows")
        self._sync()
        segs, wide = mg.segments(k), ng.r16(n)
        outs = min(mg.job_outs(k), wide)
        grid = {"a": (a.scale * scale, 0), "b": (b.scale, 0), "y": cal}
        block = mg.requant_words(grid, outs)
        rq = self.constant(block)
        out = self._new(into, a.rows, n, *cal, UNSIGNED)
        marks, tile = (self.mem.at, self.mem.scratch), mg.TILE
        while True:
            held = 1 if wide <= tile else 2  # one is prepared, one is multiplied
            room = held * tile * ((2 if turned else 4) * k + 4 * a.rows) + 0x2000
            if tile <= 32 or room <= self.mem.high - self.mem.at:
                break
            tile //= 2
        width, buffers, waits = min(tile, wide), [], []
        for _ in range(held):
            part = []
            for _, ks in segs:
                whole = 0 if turned else self.mem(2 * ks * width)
                part.append((whole, self.mem(ks * width), self.mem(ks * width)))
            buffers.append((part, self.mem(4 * a.rows * width)))
        self._settle(BEFORE_SPLIT)
        engines = {self.e_main: self.main, self.e_turn: self.turn} | self.mats
        for t, c in enumerate(range(0, wide, tile)):
            part, sums = buffers[t % held]
            if t >= held:  # the last user of these buffers
                for w in waits.pop(0):
                    self.main.raw(A2, 0, w)
            source = (b.at + c * b.stride if turned else b.at + 2 * c, b.stride)
            waits.append(mg.multiply(
                engines, self.signal, segs, a.rows, min(tile, wide - c), outs,
                (rq, rq + len(block) // 2), a.at, source, part, sums,
                (out.at + 2 * c, out.stride), turned=turned, shifted=a.kind == SHIFTED,
            ))  # fmt: skip
        self.open = [w for own in waits for w in own], {a.at, out.at}, marks
        return out

    def softmax(self, x: Codes, scale: float, into=None, shifted=False) -> Codes:
        """Softmax of each row, on a grid of zero point 0 and step ``scale``.
        ``shifted``: as an operand ``a`` of ``matmul``, not for ``store``."""
        if x.kind != UNSIGNED:
            raise ValueError("softmax needs unsigned codes")
        self._sync()
        kind = SHIFTED if shifted else UNSIGNED
        out = self._new(into, x.rows, x.width, scale, 0, kind)
        marks = self.mem.at, self.mem.scratch
        tmp = self.mem(x.size)
        self._settle(BEFORE_SOFTMAX)
        args = (x.scale, scale, x.width, x.rows, x.stride, shifted)
        self.main.softmax(x.at, tmp, out.at, *args)
        self.mem.at, self.mem.scratch = marks
        return out


def compile_queues(program, inputs, outputs, cores=1) -> tuple[list, bytes]:
    """``(queues, npu_params)`` of ``program(p)`` on each core. It runs twice: the
    first time to count what the addresses in the second depend on."""
    sizes = (0, 0)
    for _ in range(2):
        image, own = Image(inputs, outputs, sizes), {}
        for core in range(cores):
            p = Program(image, core, cores)
            program(p)
            p._sync()
            own |= {e: (p, q) for e, q in p.queues.items()}
        last, sizes = sizes, (len(image.words), len(image.const))
    if last != sizes:
        raise ValueError("the program is not the same on its second run")
    waits = [p.signal(e, q) for e, (p, q) in sorted(own.items())][1:]
    for w in waits:
        own[0][1].raw(A2, 0, w)
    own[0][1].raw(A2, 0, gs.SYNC_END)
    queues = [q.pad() for _, (_, q) in sorted(own.items())]
    return queues, ng.io_words(image.const, image.words)


def build(program, inputs, outputs, cores=1):
    """The compiled model of ``program``; tensors are ``(name, shape)``."""
    queues, par = compile_queues(program, inputs, outputs, cores)
    return ng.wrap(queues, par, list(inputs), list(outputs), cores)


# -- attention -------------------------------------------------------------------


def attention_io(heads: int, rows: int, slots: int, size: int) -> tuple[list, list]:
    cache = [heads, slots, size]
    inputs = [("k", cache), ("q", [heads, rows, size]), ("v", cache)]
    return inputs, [("y", [heads, rows, size])]


def attention(heads: int, rows: int, slots: int, size: int, scale: float, cal: dict):
    """``softmax(q @ k.T * scale) @ v`` per head, as a program for ``build``."""

    def program(p: Program) -> None:
        part, cache = rows * size, slots * size
        q = k = s = w = y = None
        own = range(p.core, heads, p.cores)
        for h in own:
            if h == own[0]:
                q = p.load("q", (rows, size), cal["q"], h * part)
                k = p.load("k", (slots, size), cal["k"], h * cache)
            s = p.matmul(q, k, cal["s"], turned=True, scale=scale, into=s)
            v = p.load("v", (slots, size), cal["v"], h * cache, into=k)
            w = p.softmax(s, cal["w"][0], into=w, shifted=True)
            y = p.matmul(w, v, cal["y"], into=y)
            if h != own[-1]:  # the next head's inputs, while this one is multiplied
                q = p.load("q", (rows, size), cal["q"], (h + p.cores) * part, into=q)
                k = p.load("k", (slots, size), cal["k"], (h + p.cores) * cache, into=v)
            p.store("y", y, h * part)

    return program


def attention_model(heads, rows, slots, size, scale, cal, cores=1):
    io = attention_io(heads, rows, slots, size)
    return build(attention(heads, rows, slots, size, scale, cal), *io, cores)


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
    for *case, cores in cases:
        x, scale = random_inputs(np.random.default_rng(case), *case)
        cal, what = calibrate(x, scale), "heads {}, rows {}, slots {}, size {}, {} core(s): ".format(*case, cores)  # fmt: skip
        try:
            model = attention_model(*case, scale, cal, cores)
        except ValueError as e:
            print(what + f"refused: {e}", flush=True)
            continue
        got = ng._run(path, model, x)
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
        return _device([tuple(int(v) for v in a.split(",")) for a in argv[1:]])
    print("usage: program_gen.py device HEADS,ROWS,SLOTS,SIZE,CORES ...")
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
