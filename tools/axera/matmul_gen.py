"""Generate an AX650 ``MatMul`` of two activations with no template.

``matmul_model(rows, k, n, cal)`` returns the compiled model of ``y = a @ b`` for
``a [rows, k]``, ``b [k, n]``, all 16-bit: signed codes for ``a`` and ``b`` (zero
point 0), an affine ``y``. No Pulsar2 output is read; see
``docs/notes/axera-matmul-templateless.md``.

The program
-----------

The matrix engines multiply 16-bit inputs by 8-bit weights, so ``b`` is split into
two byte planes, ``b = 256 * high + low`` (``high`` signed, ``low`` unsigned), and
every input segment takes two passes. Each pass scales its products and adds them to
32-bit sums; the last one writes ``y``.

* main engine: QUANT ``a``; per tile of columns QUANT ``b``;
* copy engine 3: transpose the tile (``[k, n]`` to ``[n, k]``), one job per segment;
* main engine: high bytes, then low bytes of each transposed segment;
* matrix engines 1 and 0: a share of the tile's columns each, up to ``GROUPS``
  groups of 16 outputs per job, low then high plane of each segment;
* main engine: DEQUANT the tile of ``y``.

Two sets of tile buffers let one tile be prepared while the other is multiplied.
On three cores every core runs all this for its own share of the columns; the codes of
``a`` are shared.

``k`` is cut into segments of at most 576 inputs, as in the linear layer. The
requantization block of a pass is 16 bytes per two outputs: the output's zero point
as a bias, and the multiplier ``s_a * s_b / s_y`` (times 256 for the high plane).

The registers of each job are those of native builds; the order of the jobs, the
tiles and the addresses are the generator's own.
"""

from __future__ import annotations

import itertools
import os
import sys

import numpy as np

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

import graph_stitch as gs
import norm_gen as ng
from linear_gen import A2, A7, IO_JOB, KINDS, SPLIT_3, Queue, _fill, _zero, sig, wait
from norm_gen import Copy, Main, Memory, bits, vec, wrap

ROWS_MAX = 128
GROUPS = 16  # groups of 16 outputs in one matrix job (the most in a native build)
WEIGHT_BLOCKS = 32  # groups * weight blocks a matrix job holds (more stops the card)
SEGMENT = 576  # inputs of one matrix job
TILE = 256  # columns of ``b`` processed at once


def segments(k: int) -> list[tuple[int, int]]:
    """``(first input, inputs)`` of each segment."""
    return [(i, min(SEGMENT, k - i)) for i in range(0, k, SEGMENT)]


class MatmulMain(Main):
    """The main engine's jobs on signed 16-bit codes."""

    def quant_s16(self, slot, word, dst, s, width, rows, pitch, stride) -> None:
        """Graph input to signed codes: ``rows`` runs of ``width`` elements,
        ``pitch`` elements apart in the input and ``stride`` bytes in ``dst``."""
        src = {0x280: 0x80, 0x290: 0x1003FD00, 0x2A0: 4 * width - 1}
        src |= {0x2B0: slot, 0x2C0: 0x10} | _zero(0x2D0, 0x340)
        if rows > 1:
            src |= {0x2D0: 4 * pitch, 0x310: rows - 1}
        self.unit(
            0x100,
            src | {0x350: 0x1E00, 0x930: 0},
            a8=(0x2B0, 0x2C0),
            before=(0x2C0, (A7, 0x100, 0x80 + word // 0x20)),
        )
        lane = bits(1 / np.float32(s))
        self.unit(0x1, self._core(lane, 0xA, vec(width, 8), 0, 0, 5, width))
        self._dst(2 * width, dst, stride, rows)
        self._finish(0x100)

    def dequant_part(self, slot, word, src, s, zp, width, rows, stride, pitch) -> None:
        """Codes to ``rows`` runs of ``width`` elements, ``pitch`` apart in the output."""
        more = rows > 1
        self.unit(
            0x100,
            {0x280: 0x80, 0x290: 0x3FD00, 0x2A0: 2 * width - 1, 0x2B0: 0, 0x2C0: src}
            | _zero(0x2D0, 0x340)
            | ({0x2D0: stride, 0x310: rows - 1} if more else {})
            | {0x350: 0, 0x930: 0},
            a8=(0x2B0,),
        )
        self.unit(0x1, self._core(bits(s), 4, vec(width), zp, 0, 0xA, width))
        before = (0x730, (A7, 0x100, 0x80 + word // 0x20))
        self._dst(4 * width, 0, 4 * pitch, rows, (slot, 0x10), before)
        self._finish(0x100)

    def high_bytes(self, src: int, dst: int, k: int, rows: int) -> None:
        """``dst [rows, k]`` int8: the high bytes of the codes in ``src``."""
        self.unit(
            0x100,
            {0x280: 8, 0x290: 0x3FD00, 0x2A0: 2 * k - 1, 0x2B0: 0, 0x2C0: src}
            | _zero(0x2D0, 0x340)
            | {0x2D0: 2 * k, 0x310: rows - 1, 0x350: 0, 0x930: 0},
            a8=(0x2B0,),
        )
        self.unit(
            0x1,
            {0xC00: 0, 0xC10: 0x20, 0xC20: 0, 0x1BE0: 0, 0x1FE0: 0}
            | {0xDC0: 0x2006000 | k},
        )
        self._dst(k, dst, k, rows)
        self._finish(0x100)

    def low_bytes(self, src: int, high: int, dst: int, count: int) -> None:
        """``dst = src - 256 * high`` over ``count`` elements (uint8)."""
        self.unit(
            0x500,
            {0x280: 0x80, 0x290: 0x1FC80, 0x2A0: 2 * count - 1, 0x2B0: 0, 0x2C0: src}
            | _zero(0x2D0, 0x340)
            | {0x350: 0, 0x930: 0, 0x4D0: 0x403FC80, 0x4E0: count - 1, 0x4F0: 0}
            | {0x500: high}
            | _zero(0x510, 0x580)
            | {0x590: 0, 0xA50: 0},
            a8=(0x2B0, 0x4F0),
        )
        self.unit(
            0x1,
            {0xC00: 0, 0xC10: 0x480, 0xC20: 0, 0x1BE0: 0, 0x1FE0: 0, 0xDF0: 0x1451A4}
            | {0xE30: 0x100001, 0xE40: 0x82000, 0xE50: 0x100, 0xE60: 0}
            | {0x1A60: 0x305, 0x1A70: 0xF, 0x1A80: 0x1F, 0x1A90: 0, 0x1AD0: 0}
            | {0x1B10: 0, 0x1B50: 2, 0x1B60: count - 1}
            | _fill(0xF50, 0xFC0, bits(256.0))
            | _fill(0xFD0, 0x1040, bits(1.0)),
        )
        self._dst(count, dst)
        self._finish(0x500)


class Matrix(Queue):
    """A matrix engine that multiplies ``x [rows, k]`` by planes of bytes."""

    def __init__(self, n_io: int):
        super().__init__(0)
        self.raw(A7, gs.a7_head(n_io), 0)

    def load_requant(self, at: int, outs: int, blocks: int) -> None:
        self.unit(
            0x10000,
            {0x240: 8 * outs - 1, 0x250: 0, 0x260: at}
            | _zero(0x270, 0x2F0)
            | _zero(0x300, 0x330),
            a8=(0x250,),
        )
        g = outs // 16 - 1
        self.unit(0x2, {0x350: g << 8 | (blocks - 1), 0x360: 0, 0x370: 0x50818})
        self.write(0x230, 0x10002)
        self.launch(0x2000000)

    def load_plane(self, at: int, outs: int, ks: int, high: bool, blocks: int) -> None:
        """``outs`` rows of ``ks`` bytes: 36-byte blocks of 16 rows, twice."""
        end, g = (at + ks * outs) // 32, outs // 16 - 1
        if g:
            loops = {0x270: 16 * ks, 0x280: 36 if blocks > 1 else 0, 0x290: ks}
            loops |= {0x2A0: 32 * ks if g > 1 else 0, 0x2B0: 1, 0x2C0: blocks - 1}
            loops |= {0x2D0: 15, 0x2E0: g // 2}
        elif blocks > 1:
            loops = {0x270: 36, 0x280: ks, 0x2B0: blocks - 1, 0x2C0: 15}
        else:
            loops = {0x270: ks, 0x2B0: 15}
        self.unit(
            0x10000,
            {0x240: 35, 0x250: 0, 0x260: at}
            | _zero(0x270, 0x2E0)
            | loops
            | {0x2F0: 0x2000}
            | {0x300: 0x1FF7FC00 | end >> 10, 0x310: 0x3FF - ((end - 1) >> 10)}
            | {0x320: 0x3FFFFC00 | end & 0x3FF, 0x330: -end & 0x3FF},
            a8=(0x250,),
        )
        part = ks % 36
        self.unit(
            0x2,
            {
                0x350: g << 4 | (blocks - 1),
                0x360: (1 << part) - 1,
                0x370: 0x5085C | (0x20 if high else 0) | (0x4000 if part else 0),
            },
        )
        self.write(0x230, 0x10002)
        self.launch(0x2000000)

    def compute(
        self, x, x_stride, ks, rows, outs, sums, y, y_stride, kind, high, shifted=False
    ):
        """One pass. ``kind``: the first (A), a middle (M) or the last (B).
        ``shifted``: ``x`` holds unsigned codes minus 32768, else signed codes."""
        blocks, g, more = -(-ks // 36), outs // 16 - 1, rows - 1
        full = (ks % 36) // 18 if ks % 36 else 2
        flat = x_stride == 2 * ks or rows == 1  # x has no gaps between rows
        mode = 0x03A05 | (0x40000 if kind == "B" and 2 * outs * rows % 64 else 0)
        self.unit(0x4, {0x390: mode | (blocks - 1 + 32 * g) << 19})
        size = 2 * ks * (rows if flat else 1) - 1
        loop = (0, 0) if flat else (x_stride, more)
        if kind == "A":
            self.unit(
                0x8000,
                {0xCC0: 0x1FF00, 0xCD0: size, 0xCE0: 0, 0xCF0: x}
                | _zero(0xD00, 0xD80)
                | {0xD00: loop[0], 0xD40: loop[1]},
                a8=(0xCE0,),
            )
        else:
            s_loop = (0, 0) if flat else (4 * outs, more)
            self.unit(
                0xC000,
                {0xBA0: 0xFE80, 0xBB0: size, 0xBC0: 0, 0xBD0: x}
                | _zero(0xBE0, 0xC60)
                | {0xBE0: loop[0], 0xC20: loop[1], 0xCC0: 0x101FE80}
                | {0xCD0: 4 * outs * (rows if flat else 1) - 1, 0xCE0: 0, 0xCF0: sums}
                | _zero(0xD00, 0xD80)
                | {0xD00: s_loop[0], 0xD40: s_loop[1], 0xF40: 0, 0xF50: 0},
                a8=(0xBC0, 0xCE0),
            )
        code = {"A": 0x6000000, "M": 0x6010000, "B": 0x3010000}[kind]
        # bit 28: signed weight bytes; bit 31: signed x, else 32768 is added to it
        pass_ = 0x1000000 | bool(high) << 28 | (not shifted) << 31
        sum_step = 0 if kind == "A" else 4 * outs * (rows if flat else 1)
        self.unit(
            0x1,
            {
                0x380: (g + 1) * blocks * rows - 1,
                0x3A0: pass_ | (0 if flat or kind == "A" else more),
                0x3B0: g * 0x2200000 | (blocks - 1) << 17 | (blocks - 1) << 12 | more,
                0x3C0: g << 24 | more,
                0x3D0: code,
                0x3E0: outs // 2 if kind == "B" else outs * rows,
                0x3F0: sum_step,
                0x400: (ks // 16 * rows - 1) * 0x10001,
                0x410: 0x200000,
                0x420: (2 * full + 1) << 24 | (blocks - 1) << 12 | more,
                0x430: (ks // 2) * 0x100001,
                0x440: (1 << 2 * (ks % 18)) - 1,
                0x470: 0,
                0x480: 0x80 if kind == "A" else 0x40,
                0x4D0: 0x76543210,
            },
        )
        if kind == "B":
            out = {0x1040: 2 * outs - 1, 0x1050: 0, 0x1060: y} | _zero(0x1070, 0x10F0)
            if more:
                out |= {0x1070: y_stride, 0x10B0: more}
        else:
            out = {0x1040: 4 * outs * rows - 1, 0x1050: 0, 0x1060: sums}
            out |= _zero(0x1070, 0x10F0)
        self.unit(0x100000, out, a8=(0x1050,))
        self.write(0x230, 0x108001 if kind == "A" else 0x10C001)
        self.launch(0x1000000)


def transpose(q: Copy, src, dst, rows, stride, cols) -> None:
    """The first ``cols`` columns of ``rows`` rows of 16-bit elements, ``stride``
    bytes apart: element ``(r, c)`` goes to place ``c * rows + r``. Both sizes are
    multiples of 16."""
    blocks, tall = cols // 16, rows // 16
    q.unit(
        0x100,
        {0x4D0: 0x1000210, 0x150: 0, 0x160: 31, 0x170: 0, 0x180: src, 0x190: stride}
        | {0x1A0: 32, 0x1B0: 0, 0x1C0: 0, 0x1D0: rows - 1, 0x1E0: blocks - 1}
        | {0x1F0: 0, 0x200: 0, 0x210: 0, 0x6B0: 0},
        a8=(0x170,),
    )
    last = rows * blocks - 1
    q.unit(
        0x1,
        {0x4E0: last, 0x4F0: 0, 0x500: 0, 0x510: last, 0x520: 0, 0x530: 0x1C7}
        | {0x540: 0x1B3, 0x550: 0x1A1, 0x560: 0x190, 0x570: 0},
    )
    out = {0x390: 511, 0x3A0: 0, 0x3B0: dst, 0x3C0: 512} | _zero(0x3D0, 0x440)
    if tall == 1:
        out[0x400] = blocks - 1
    else:
        out |= {0x390: 31, 0x3C0: 32 * tall, 0x3D0: 32, 0x3E0: 512 * tall}
        out |= {0x400: 15, 0x410: tall - 1, 0x420: blocks - 1}
    q.unit(0x100000, out, a8=(0x3A0,))
    q.write(0x4C0, 0x100101)
    q.launch()


def requant_words(cal: dict, outs: int) -> bytes:
    """The requantization blocks of the low and the high plane."""
    m = np.float64(cal["a"][0]) * np.float64(cal["b"][0]) / np.float64(cal["y"][0])
    zp = np.full(outs, cal["y"][1], "<f4").tobytes()
    return b"".join(zp + np.full(outs, m * f, "<f4").tobytes() for f in (1, 256))


def job_outs(k: int) -> int:
    """Outputs of one matrix job: a power of two times 16 whose weights fit."""
    blocks, g = -(-min(k, SEGMENT) // 36), GROUPS
    while g * blocks > WEIGHT_BLOCKS:
        g //= 2
    return 16 * g


def split_bytes(e_main, q, e_copy, turn, signal, segs, width, b, part, turned) -> int:
    """The byte planes of ``width`` columns (a multiple of 16) of ``b``, codes in memory
    at ``(address, bytes from row to row)``. ``part``: per segment, buffers for the
    transposed codes and the two planes. With ``turned`` ``b`` holds ``[width, k]``
    already and is not transposed. Returns the wait for the finished planes."""
    if turned:
        if len(segs) > 1 or b[1] != 2 * segs[0][1]:
            raise ValueError("a transposed b must be one dense segment")
        part = [(b[0], *part[0][1:])]
    else:
        turn.raw(A2, 0, signal(e_main, q))
        for (i, ks), (whole, _, _) in zip(segs, part, strict=True):
            step = min(ng.TRANSPOSE_MAX // ks * 16, width)  # columns in one job
            for c in range(0, width, step):
                source = b[0] + b[1] * i + 2 * c
                m = min(step, width - c)
                transpose(turn, source, whole + 2 * ks * c, ks, b[1], m)
        q.raw(A2, 0, signal(e_copy, turn))
    for (_, ks), (whole, high, low) in zip(segs, part, strict=True):
        q.high_bytes(whole, high, ks, width)
        step = IO_JOB // ks // 16 * 16
        for c in range(0, width, step):
            m = min(step, width - c)
            q.low_bytes(whole + 2 * ks * c, high + ks * c, low + ks * c, ks * m)
    return signal(e_main, q)


def products(
    mats, signal, segs, rows, width, outs, rq, a, part, sums, y, waits, shifted=False
) -> list[int]:
    """``y = a @ b`` from the byte planes of ``b`` (``part``, as for ``split_bytes``) on
    the matrix engines ``mats`` (queue number -> queue). ``y``: ``(address, bytes from
    row to row)``. ``sums(engine, column)``: the address of a job's sums. ``shifted``:
    ``a`` holds unsigned codes minus 32768. ``waits``: what each engine waits for
    first. Returns the waits for the finished ``y``."""
    k, done = sum(ks for _, ks in segs), []
    starts = range(0, width, outs)
    for own, (e, mat) in enumerate(mats.items()):
        jobs = [(c, min(outs, width - c)) for c in starts[own::2]]
        if not jobs:
            continue
        for w in waits:
            mat.raw(A2, 0, w)
        for c, m in jobs:
            for s, ((i, ks), (_, high, low)) in enumerate(zip(segs, part, strict=True)):
                for upper, plane in enumerate((low, high)):
                    blocks = -(-ks // 36)
                    end = upper and s == len(segs) - 1
                    kind = "B" if end else "M" if s or upper else "A"
                    # a window of m biases and m multipliers
                    mat.load_requant(rq[upper] + 4 * (outs - m), m, blocks)
                    mat.load_plane(plane + ks * c, m, ks, bool(upper), blocks)
                    mat.compute(
                        a + 2 * i, 2 * k, ks, rows, m, sums(own, c),
                        y[0] + 2 * c, y[1], kind, bool(upper), shifted,
                    )  # fmt: skip
        done.append(signal(e, mat))
    return done


def multiply(
    engines: dict, signal, segs, rows, width, outs, rq, a, b, part, sums, y, ready=(),
) -> list[int]:  # fmt: skip
    """``y = a @ b`` for ``width`` columns of codes in memory: ``split_bytes``, then
    ``products``. ``engines``: queue number -> queue of one core's main engine, copy
    engine 3 and two matrix engines, in this order. ``ready``: more waits for the
    matrix engines' first job."""
    (e_main, q), (e_copy, turn), *mats = engines.items()
    planes = split_bytes(
        e_main, q, e_copy, turn, signal, segs, width, b, part, turned=False
    )
    return products(
        dict(mats), signal, segs, rows, width, outs, rq, a, part,
        lambda _, c: sums + 4 * rows * c, y, [planes, *ready],
    )  # fmt: skip


def shares(count: int, unit: int, cores: int) -> list[tuple[int, int]]:
    """``(first, count)`` per core: near equal parts in multiples of ``unit``."""
    units = -(-count // unit)
    cut = [min(count, unit * (units * c // cores)) for c in range(cores + 1)]
    return [(a, b - a) for a, b in itertools.pairwise(cut)]


def matmul_queues(rows: int, k: int, n: int, cal: dict, slot_table=None, cores=1):
    """``(queues, words, outs)``: the engine queues, the byte offsets of the IO jobs
    and the outputs a requantization block holds."""
    what = f"matmul {rows}x{k} by {k}x{n}"
    if not (1 <= rows <= ROWS_MAX and 16 <= k <= 8192 and k % 16 == 0 and n >= 1):
        raise ValueError(f"{what}: 1..{ROWS_MAX} rows, k a multiple of 16 up to 8192")
    if cal["a"][1] or cal["b"][1]:
        raise ValueError(f"{what}: a and b must have zero point 0 (signed codes)")
    if cores not in KINDS:
        raise ValueError(f"{what}: 1 or 3 cores")
    segs, outs = segments(k), min(job_outs(k), ng.r16(n))
    n_io, kinds, mem = 3, KINDS[cores], Memory(cores)
    engine = {kind: kinds.index(kind) for kind in (2, 1, 4)}  # of core 0
    main = [MatmulMain(n_io) for _ in range(cores)]
    c3, c4 = ([Copy(v, n_io) for _ in range(cores)] for v in (3, 4))
    mats = [Matrix(n_io) for _ in range(2 * cores)]
    word = [{t: mem(4) for t in "aby"} for _ in range(cores)]
    block = 8 * outs
    rq = [mem(block), mem(block)]
    a = mem(2 * k * rows)
    room = (mem.high - mem.at) // cores

    columns = shares(n, 16, cores)
    plans, size = [], max(m for _, m in columns)
    tile = TILE
    while True:
        copies = 1 if size <= tile else 2  # a tile is prepared while one is multiplied
        need = copies * ng.r16(min(tile, size)) * (6 * k + 6 * rows) + 0x2000
        if tile <= 32 or need <= room:
            break
        tile //= 2
    for first, count in columns:
        tiles = [(first + i, min(tile, count - i)) for i in range(0, count, tile)]
        held, wide = [], ng.r16(min(tile, count))  # columns held at once
        for _ in range(min(copies, len(tiles))):
            codes, part = mem(2 * k * wide), []
            for _, ks in segs:
                part.append([mem(2 * ks * wide), mem(ks * wide), mem(ks * wide)])
            held.append((codes, part, mem(4 * rows * wide), mem(2 * rows * wide)))
        plans.append((tiles, held))

    # every core converts some rows of ``a``; a small one is left to core 0
    split = cores if k * rows > SPLIT_3 and rows >= cores else 1
    a_rows = shares(rows, 1, split) + [(0, 0)] * (cores - split)
    total = split + 2 * sum(len(tiles) for tiles, _ in plans)
    const, words, seen = len(requant_words(cal, outs)), [], [0] * len(kinds)

    def param(core: int, tensor: str, offset: int) -> None:
        """The next IO job's offset, to the core's word for ``tensor``."""
        q, at = main[core], gs.param_offset(total, const, len(words))
        q.param(gs.slot_param("bay".index(tensor)), at, word[core][tensor])
        words.append(offset)

    def io(core: int, tensor: str) -> tuple[int, int]:
        return gs.slot_io("bay".index(tensor)), word[core][tensor]

    def signal(e: int, queue) -> int:
        seen[e] += 1
        queue.raw(A2, 0, sig(e, seen[e]))
        return wait(e, seen[e])

    c4[0].load(0, rq[0], block)
    signal(engine[4], c4[0])
    c4[0].load(block, rq[1], block)
    loaded = signal(engine[4], c4[0])
    ready = [[loaded] for _ in range(cores)]  # what each core's first products wait for
    for core, (at, m) in enumerate(a_rows):
        if not m:
            continue
        param(core, "a", 4 * k * at)
        r, w = (1, k * m) if k * m <= IO_JOB else (m, k)
        main[core].quant_s16(
            *io(core, "a"), a + 2 * k * at, cal["a"][0], w, r, k, 2 * k
        )
        if cores > 1:
            done = signal(engine[2] + core, main[core])
            for other in range(cores):
                if other != core:  # its own later signal covers a core's own rows
                    ready[other].append(done)

    for core, (tiles, held) in enumerate(plans):
        q, turn, pending = main[core], c3[core], {}

        def store(t: int, q=q, core=core, tiles=tiles, held=held, pending=pending):
            """DEQUANT tile ``t`` once the matrix engines have written it."""
            at, cols = tiles[t]
            for w in pending.pop(t):
                q.raw(A2, 0, w)
            param(core, "y", 4 * at)
            r, w = rows, cols
            if cols == n == ng.r16(n) and cols * rows <= IO_JOB:
                r, w = 1, cols * rows
            y = held[t % len(held)][3]
            q.dequant_part(*io(core, "y"), y, *cal["y"], w, r, 2 * ng.r16(cols), n)

        for t, (at, cols) in enumerate(tiles):
            width = ng.r16(cols)
            codes, part, sums, y = held[t % len(held)]
            param(core, "b", 4 * at)
            q.quant_s16(*io(core, "b"), codes, cal["b"][0], cols, k, n, 2 * width)
            ids = [engine[2] + core, engine[1] + core, 2 * core + 1, 2 * core]
            unit = (q, turn, mats[2 * core + 1], mats[2 * core])
            pending[t] = multiply(
                dict(zip(ids, unit, strict=True)), signal, segs, rows, width, outs, rq, a,
                (codes, 2 * width), part, sums, (y, 2 * width),
                ready[core] if t == 0 else (),
            )  # fmt: skip
            if t >= len(held) - 1:
                store(t - len(held) + 1)
        for t in sorted(pending):
            store(t)

    own = {0: mats, 2: main, 1: c3, 4: c4}
    queues = [own[kind][e - kinds.index(kind)] for e, kind in enumerate(kinds)]
    waits = [signal(e, x) for e, x in enumerate(queues)][1:]
    if slot_table is not None:
        if sorted(slot_table) != sorted(waits):
            raise ValueError("slot_table is not this model's final waits")
        waits = list(slot_table)
    for w in waits:
        queues[0].raw(A2, 0, w)
    queues[0].raw(A2, 0, gs.SYNC_END)
    if len(words) != total:
        raise ValueError("the number of IO jobs is not what the offsets assume")
    return [x.pad() for x in queues], words, outs


def matmul_model(rows: int, k: int, n: int, cal: dict, slot_table=None, cores=1):
    """The compiled model of ``y = a @ b``. ``cal``: ``(scale, zero point)`` of
    ``a``, ``b`` and ``y``."""
    queues, words, outs = matmul_queues(rows, k, n, cal, slot_table, cores)
    par = ng.io_words(requant_words(cal, outs), words)
    return wrap(queues, par, [("b", [k, n]), ("a", [rows, k])], ("y", [rows, n]), cores)


def calibrate(a, b) -> dict:
    """Symmetric 16-bit grids of ``a`` and ``b``, an affine one of the product."""
    s = lambda v: (float(np.abs(v).max()) / 32767.5, 0)
    return {"a": s(a), "b": s(b), "y": ng.minmax16(np.float64(a) @ np.float64(b))}


def simulate(a, b, cal: dict) -> np.ndarray:
    """The product of the rounded inputs on the output grid."""

    def code(v, s):
        return np.clip(np.rint(v * (1 / np.float32(s))), -32768, 32767)

    m = np.float64(cal["a"][0]) * cal["b"][0] / cal["y"][0]
    qa, qb = (code(v, cal[t][0]).astype(np.float64) for v, t in ((a, "a"), (b, "b")))
    q = np.clip(np.rint(qa @ qb * m + cal["y"][1]), 0, 65535)
    return (q - cal["y"][1]) * cal["y"][0]


def random_shape(rng) -> tuple[int, int, int]:
    """``(rows, k, n)``, small ones more often."""
    rows = int(np.exp(rng.uniform(0, np.log(ROWS_MAX + 1))))
    k = 16 * int(np.exp(rng.uniform(0, np.log(161))))
    n = int(np.exp(rng.uniform(0, np.log(2049))))
    return rows, k, n if rng.random() < 0.5 else ng.r16(n)


def _device(shapes, seed: int = 0, cores: int = 1) -> int:
    """Generated products on the card (``AXCL_LXD_VM``) against ``simulate``."""
    path = os.path.join(os.environ.get("AXERA_MATMUL_GEN_OUT", "."), "matmul.axmodel")
    bad = 0
    for rows, k, n, *own in shapes:
        cores = own[0] if own else cores
        rng = np.random.default_rng([seed, rows, k, n])
        a = (rng.uniform(-1, 0.8, (rows, k)) * 10 ** rng.uniform(-1, 1)).astype("f4")
        b = (rng.uniform(-0.7, 1, (k, n)) * 10 ** rng.uniform(-1, 1)).astype("f4")
        cal, what = calibrate(a, b), f"{rows} x {k} by {k} x {n}, {cores} core(s): "
        try:
            model = matmul_model(rows, k, n, cal, cores=cores)
        except ValueError as e:
            print(what + f"refused: {e}", flush=True)
            continue
        got = ng._run(path, model, {"a": a, "b": b})
        if isinstance(got, str):
            bad += 1
            print(what + "device error", got[-160:], flush=True)
            continue
        off = np.abs(got.reshape(rows, n) - simulate(a, b, cal)) / cal["y"][0]
        ok = off.max() < 2
        bad += not ok
        print(f"{what}at most {off.max():.2f} steps from the rounded product"
              f"{'' if ok else f'  WRONG in {int((off >= 2).sum())} of {off.size}'}", flush=True)  # fmt: skip
    print(f"{len(shapes)} products, {bad} bad")
    return 1 if bad else 0


def main(argv: list[str]) -> int:
    if len(argv) >= 2 and argv[0] == "device":
        return _device([tuple(int(v) for v in a.split(",")) for a in argv[1:]])
    if len(argv) in (3, 4) and argv[0] == "random":
        rng = np.random.default_rng(int(argv[2]))
        shapes = [random_shape(rng) for _ in range(int(argv[1]))]
        return _device(shapes, int(argv[2]), int(argv[3]) if len(argv) == 4 else 1)
    print("usage: matmul_gen.py device ROWS,K,N[,CORES] ...   (needs AXCL_LXD_VM)")
    print("       matmul_gen.py random COUNT SEED [CORES]")
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
