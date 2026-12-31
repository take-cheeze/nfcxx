"""ffmpeg's video sources whose picture changes with time (libavfilter/vsrc_*.c of 6.1.1), and allrgb and allyuv, whose
pictures are too large to be constants. Their frames are drawn here, in Python, after the C code, and are inputs of the model
(its property `drawn`): the model does not compute them.

    picture(name, args, fmt, layout, size) -> ((w, h), full, matrix, seconds or None, draw)
    draw() yields the planes of frame 0, 1, ..., one of each component of the format
"""
import ctypes
import fractions
import hashlib
import math

import numpy as np

from vision_ffmpeg_sources import _int, rate, seconds
from vision_ffmpeg_text import colour, options, switch

_COMMON = ["size/s", "rate/r", "duration/d", "sar"]
# name -> (positional options, the formats the graph may say behind it, whether it must say one)
MOVING = {
    "testsrc": ([*_COMMON, "decimals/n"], ("rgb24",), False),
    "testsrc2": ([*_COMMON, "alpha"], ("gray", "yuv420p", "yuv422p", "yuv440p", "yuv444p", "yuva420p", "yuva422p", "yuva444p",
                                       "rgb24", "bgr24", "rgba", "bgra", "argb", "abgr", "gbrp", "gbrap"), True),
    "allrgb": (["rate/r", "duration/d", "sar"], ("rgb24",), False),
    "allyuv": (["rate/r", "duration/d", "sar"], ("yuv444p", "gbrp"), True),
    # it draws one bit a pixel (monoblack); format=gray behind it makes 0 and 255 of them
    "cellauto": (["filename/f", "pattern/p", "rate/r", "size/s", "rule", "random_fill_ratio/ratio", "random_seed/seed", "scroll",
                  "start_full/full", "stitch"], ("gray",), True),
    # one bit a pixel, too, but rgb24 with mold or colours
    "life": (["filename/f", "size/s", "rate/r", "rule", "random_fill_ratio/ratio", "random_seed/seed", "stitch", "mold", "life_color",
              "death_color", "mold_color"], ("gray", "rgb24"), True),
    # it draws rgb0, whose first three bytes rgb24 keeps
    "sierpinski": (["size/s", "rate/r", "seed", "jump", "type"], ("rgb24",), True),
    "gradients": (["size/s", "rate/r", *(f"c{i}" for i in range(8)), "x0", "y0", "x1", "y1", "nb_colors/n", "seed", "duration/d",
                   "speed", "type/t"], ("rgba",), False),
    "mptestsrc": (["rate/r", "duration/d", "test/t", "max_frames/m"], ("yuv420p",), False),
}
# the most pixels of a picture
MOST = 1 << 24

# avpriv_vga16_font of libavutil/xga_font_data.c, the characters that testsrc2 writes: 16 rows of 8 bits
_FONT = {c: bytes.fromhex(h) for c, h in zip("0123456789: .", (
    "00003c66c3c3dbdbc3c3663c00000000", "00001838781818181818187e00000000", "00007cc6060c183060c0c6fe00000000",
    "00007cc606063c060606c67c00000000", "00000c1c3c6cccfe0c0c0c1e00000000", "0000fec0c0c0fc060606c67c00000000",
    "00003860c0c0fcc6c6c6c67c00000000", "0000fec606060c183030303000000000", "00007cc6c6c67cc6c6c6c67c00000000",
    "00007cc6c6c67e0606060c7800000000", "00000000181800000018180000000000", "00000000000000000000000000000000",
    "00000000000000000000181800000000"))}
_U32 = 0xffffffff


class _Lfg:
    """av_lfg_init and av_lfg_get."""

    def __init__(self, seed):
        self.state, self.index, tmp = [0] * 64, 0, bytes(16)
        for i in range(8, 64, 4):
            tmp = hashlib.md5(seed.to_bytes(4, "little") + bytes([i]) + tmp[5:]).digest()
            self.state[i:i + 4] = (int.from_bytes(tmp[k:k + 4], "little") for k in (0, 4, 8, 12))

    def get(self):
        s, i = self.state, self.index
        s[i & 63] = (s[(i - 24) & 63] + s[(i - 55) & 63]) & _U32
        self.index += 1
        return s[i & 63]


def _seed(o, key="random_seed"):
    v = _int(o, key, -1, -1, _U32)
    if v == -1:
        raise ValueError("a random seed: give seed=")
    return v


def _number(o, key, default, lo, hi):
    try:
        v = float(o.get(key, default))
    except ValueError:
        raise ValueError(f"{key}={o[key]}: a number") from None
    if not lo <= v <= hi:
        raise ValueError(f"{key}={o[key]}")
    return v


def _rescale(a, b, c):
    """av_rescale: a * b / c rounded to the nearest, halves away from 0."""
    q = (abs(a * b) + c // 2) // c
    return q if a * b >= 0 else -q


# --- testsrc

_SEGMENTS = ((1, 0, 5, 1), (1, 6, 5, 1), (1, 12, 5, 1), (0, 1, 1, 5), (0, 7, 1, 5), (6, 1, 1, 5), (6, 7, 1, 5))
_DIGITS = (0x7d, 0x60, 0x37, 0x67, 0x6a, 0x4f, 0x5f, 0x61, 0x7f, 0x6f)


def _testsrc(o, w, h):
    step = 1 / rate(o)  # the time base
    decimals = _int(o, "decimals", 0, 0, 17)
    # the bars and the circle
    bars = np.empty(w, np.int64)
    colour_, rest = 0, 0
    for x in range(w):
        bars[x] = colour_
        rest += 8
        if rest >= w:
            rest -= w
            colour_ += 1
    radius = (w + h) // 4
    x, y = np.arange(w, dtype=np.int64), np.arange(h, dtype=np.int64)[:, None]
    quad = w * w // 4 + h * h // 4 - radius * radius + y * (1 - h) + y * (y - 1) + x * (1 - w) + x * (x - 1)
    icolour = np.where(quad < 0, bars ^ 7, bars)
    still = np.stack([np.where(icolour >> k & 1, 255, 0) for k in range(3)], -1).astype(np.uint8)
    # the colours of the sliding line
    grads, grad, rgrad = [], 0, 0
    for x in range(w):
        grads.append(grad)
        grad += 1536 // w
        rgrad += 1536 % w
        if rgrad >= 1536:
            grad += 1
            rgrad -= 1536
    grads = np.array(grads, np.int64)
    top, seg = h * 3 // 4, w // 80

    def draw():
        n = 0
        while True:
            a = still.copy()
            g = (grads + 256 * n * step.numerator // step.denominator % 1536) % 1536
            r = np.select([(g < 256) | (g >= 1280), (g >= 512) & (g < 1024), g < 512], [255, 0, 511 - g], g - 1024)
            green = np.select([g >= 1024, (g >= 256) & (g < 768), g < 256], [0, 255, g], 1023 - g)
            b = np.select([g < 512, (g >= 768) & (g < 1280), g < 768], [0, 255, g - 512], 1535 - g)
            a[top:top + h // 8 + 1] = np.stack([r, green, b], -1).astype(np.uint8)
            # the digits
            if seg >= 1 and h >= 13 * seg and float(step) * n * 10.0 ** decimals < 2 ** 31 - 1:
                second = n * step.numerator * 10 ** decimals // step.denominator
                at, row = w - (w - seg * 64) // 2, (h - seg * 13) // 2
                for _ in range(8):
                    at -= 8 * seg
                    a[row:row + 13 * seg, at:at + 8 * seg] = 0
                    for k, (sx, sy, sw, sh) in enumerate(_SEGMENTS):
                        if _DIGITS[second % 10] >> k & 1:
                            a[row + sy * seg:row + (sy + sh) * seg, at + sx * seg:at + (sx + sw) * seg] = 255
                    second //= 10
                    if not second:
                        break
            yield [a[..., k] for k in range(3)]
            n += 1
    return draw


# --- testsrc2 (and drawutils.c)

def _draw_colour(comps, rgba):
    """ff_draw_color: the value of each component."""
    rgbad = [v / 255. for v in rgba]
    if "r" in comps:
        v = dict(zip("rgb", rgbad[:3]))
        values = [v.get(c) for c in comps]
    else:
        cr, cg, cb = .299, .587, .114
        bs, rs = 0.5 / (cb - 1.0), 0.5 / (cr - 1.0)
        table = ((cr, cg, cb), (bs * cr, bs * cg, 0.5), (0.5, rs * cg, rs * cb))
        yuv = [rgbad[0] * m[0] + rgbad[1] * m[1] + rgbad[2] * m[2] for m in table]
        values = []
        for c, v in zip(comps, yuv):
            v *= (224. if c in "uv" else 219.) / 255.
            v += (128. if c in "uv" else 16.) / 255.
            values.append(v)
        values += [None] * (len(comps) - len(values))
    return [rgba[3] if c == "a" else int(v * 255 + 0.5) for c, v in zip(comps, values)]


def _bounds(sub, x, w):
    """subsampling_bounds: (the pixels before the first whole block, whole blocks, pixels behind the last one)"""
    mask = (1 << sub) - 1
    start = min(-x & mask, w)
    w -= start
    return start, w >> sub, w & mask


class _Canvas:
    def __init__(self, comps, sub, w, h):
        self.comps, self.sub, self.w, self.h = comps, sub, w, h
        self.planes = [np.zeros((-(-h >> sh), -(-w >> sw)), np.uint8) for sw, sh in sub]

    def fill(self, argb, x, y, w, h):
        values = _draw_colour(self.comps, (argb >> 16 & 255, argb >> 8 & 255, argb & 255, argb >> 24))
        for p, v, (sw, sh) in zip(self.planes, values, self.sub):
            wp, hp = -(-w >> sw), -(-h >> sh)
            p[y >> sh:(y >> sh) + hp, x >> sw:(x >> sw) + wp] = v

    def rectangle(self, argb, x0, y0, w, h):
        """ff_blend_rectangle."""
        a = argb >> 24
        if x0 < 0:
            w, x0 = w + x0, 0
        if y0 < 0:
            h, y0 = h + y0, 0
        w, h = min(w, self.w - x0), min(h, self.h - y0)
        if w <= 0 or h <= 0 or not a:
            return
        values = _draw_colour(self.comps, (argb >> 16 & 255, argb >> 8 & 255, argb & 255, a))
        alpha = 0x10203 * a + 2
        for p, v, c, (sw, sh) in zip(self.planes, values, self.comps, self.sub):
            if c == "a":
                continue
            left, wide, right = _bounds(sw, x0, w)
            top, high, bottom = _bounds(sh, y0, h)
            along = ([((left * alpha) >> sw, 1)] if left else []) + ([(alpha, wide)] if wide else []) + ([((right * alpha) >> sw, 1)] if right else [])
            rows = ([(1, True)] if top else []) + ([(high, False)] if high else []) + ([(1, True)] if bottom else [])
            row = y0 >> sh
            for count, half in rows:
                col = x0 >> sw
                for k, (part, n) in enumerate(along):
                    if half:  # a row that is only partly in: half of the alpha, then the part of the block
                        whole = not (left and k == 0 or right and k == len(along) - 1)
                        part = alpha >> 1 if whole else (((left if left and k == 0 else right) * (alpha >> 1)) >> sw)
                    t = p[row:row + count, col:col + n].astype(np.uint64)
                    p[row:row + count, col:col + n] = ((t * (0x1010101 - part) + v * part) & _U32) >> 24
                    col += n
                row += count

    def mask(self, argb, mask, x0, y0):
        """ff_blend_mask; mask: the alpha of each pixel, 0 to 255."""
        a = argb >> 24
        mh, mw = mask.shape
        if x0 < 0:
            mask, mw, x0 = mask[:, -x0:], mw + x0, 0
        if y0 < 0:
            mask, mh, y0 = mask[-y0:], mh + y0, 0
        mw, mh = min(mw, self.w - x0), min(mh, self.h - y0)
        if mw <= 0 or mh <= 0 or not a:
            return
        mask = mask[:mh, :mw].astype(np.int64)
        values = _draw_colour(self.comps, (argb >> 16 & 255, argb >> 8 & 255, argb & 255, a))
        alpha = (0x10307 * a + 3) >> 8
        for p, v, c, (sw, sh) in zip(self.planes, values, self.comps, self.sub):
            if c == "a":
                continue

            def starts(sub, at, n):
                first, whole, last = _bounds(sub, at, n)
                got = [0] if first else []
                got += [first + (i << sub) for i in range(whole)]
                return got + ([first + (whole << sub)] if last else [])
            xs, ys = starts(sw, x0, mw), starts(sh, y0, mh)
            total = np.add.reduceat(np.add.reduceat(mask, ys, 0), xs, 1)
            part = ((total >> (sw + sh)) * alpha).astype(np.uint64)
            row, col = y0 >> sh, x0 >> sw
            t = p[row:row + len(ys), col:col + len(xs)].astype(np.uint64)
            p[row:row + len(ys), col:col + len(xs)] = ((t * (0x1010101 - part) + v * part) & _U32) >> 24


def _gradient(index):
    """color_gradient."""
    low, high = index & 255, 255 - (index & 255)
    return (0xFF0000 + (low << 8), 0x00FF00 + (high << 16), 0x00FF00 + low, 0x0000FF + (high << 8), 0x0000FF + (low << 16), 0xFF0000 + high)[index >> 8]


def _testsrc2(o, comps, sub, w, h):
    step = 1 / rate(o)
    opacity = _int(o, "alpha", 255, 0, 255) << 24
    hmax, vmax = map(max, zip(*sub))

    def to_sub(shift, way, v):
        """ff_draw_round_to_sub."""
        if not shift:
            return v
        if way >= 0:
            v += (1 << shift) - 1 if way else 1 << (shift - 1)
        return v >> shift << shift

    def tx(way, v):
        return to_sub(hmax, way, v)

    def ty(way, v):
        return to_sub(vmax, way, v)

    def turned(n, p, q):
        """av_rescale_q of the frame's number, from the time base into p / q."""
        return _rescale(n, step.numerator * q, step.denominator * p)
    # the random alpha of the checker: the i-th step of r = r * 1664525 + 1013904223 is mul[i] * r + add[i]
    mul, add, m, c = [], [], 1, 0
    for _ in range(256):
        m, c = m * 1664525 & _U32, (c * 1664525 + 1013904223) & _U32
        mul.append(m)
        add.append(c)
    mul, add = np.array(mul, np.uint64), np.array(add, np.uint64)

    def draw():
        n = 0
        while True:
            f = _Canvas(comps, sub, w, h)
            x = 0
            for i in range(1, 7):
                x2 = tx(0, _rescale(i, w, 6))
                f.fill((0xFF0000 if i & 1 else 0) | (0x00FF00 if i & 2 else 0) | (0x0000FF if i & 4 else 0) | opacity, x, 0, x2 - x, h)
                x = x2
            if h >= 64:  # the oblique gradient
                dx = tx(1, 1)
                y0, g0 = turned(n, 2, h - 16), turned(n, 1, 128)
                for x in range(0, w, dx):
                    g = (_rescale(x, 6 * 256, w) + g0) % (6 * 256)
                    y = (y0 + _rescale(x, h // 2, w)) % (2 * (h - 16))
                    if y > h - 16:
                        y = 2 * (h - 16) - y
                    f.fill(_gradient(g) | opacity, x, ty(0, y), dx, 16)
            if w >= 64 and h >= 64:  # the hands of a clock
                size = (min(w, h) - 32) >> 1
                steps, xc, yc, cycle = max(4, size >> 5), (w >> 2) + (w >> 1), h >> 2, size << 2
                for k in range(3):
                    pos = turned(n, 64 >> (k << 1), cycle) % cycle
                    xh = pos if pos < size else size if pos < 2 * size else 3 * size - pos if pos < 3 * size else 0
                    yh = 0 if pos < size else pos - size if pos < 2 * size else size if pos < 3 * size else cycle - pos
                    xh, yh = xh - (size >> 1), yh - (size >> 1)
                    for i in range(1, steps + 1):
                        f.fill((0xBBBBBB ^ (0xFF << (k << 3))) & 0xffffff | opacity, tx(-1, _rescale(xh, i, steps) + xc),
                               ty(-1, _rescale(yh, i, steps) + yc), 8, 8)
                # the beating rectangles
                size_l = (min(w, h) - 16) >> 2
                cycle, xc, yc = size_l << 3, w >> 2, (h >> 2) + (h >> 1)
                xm1, xm2, ym1, ym2 = tx(-1, xc - 8), tx(1, xc + 8), ty(-1, yc - 8), ty(1, yc + 8)
                size = turned(n, 4, cycle)
                phase, size = size // size_l, size % size_l
                if phase & 1:
                    size = size_l - size
                phase = (phase >> 1) & 3
                x1, x2, y1, y2 = tx(-1, xc - 4 - size), tx(1, xc + 4 + size), ty(-1, yc - 4 - size), ty(1, yc + 4 + size)
                grey = 0xFF808080
                if phase in (0, 2):
                    f.fill(grey, x1, ym1, x2 - x1, ym2 - ym1)
                if phase in (1, 2):
                    f.fill(grey, xm1, y1, xm2 - xm1, y2 - y1)
                if phase == 3:
                    f.fill(grey, x1, y1, x2 - x1, y2 - y1)
            # the checker of noise
            r = n & _U32
            for y in range(_rescale(5, h, 8), _rescale(7, h, 8) - 15, 16):
                for x in range(_rescale(5, w, 8), _rescale(7, w, 8) - 15, 16):
                    if (x ^ y) & 16:
                        continue
                    values = (mul * np.uint64(r) + add) & np.uint64(_U32)
                    r = int(values[-1])
                    f.mask(0xFF00FF80, (values >> np.uint64(24)).reshape(16, 16), x, y)
            if w >= 16 and h >= 16:  # the bouncing square
                bw, bh = w - 8, h - 8
                x, y = turned(n, 233, 55 * bw) % (bw << 1), turned(n, 233, 89 * bh) % (bh << 1)
                x = (bw << 1) - x if x > bw else x
                y = (bh << 1) - y if y > bh else y
                f.fill(0xFF8000FF, tx(-1, x), ty(-1, y), 8, 8)
            # the time and the number
            time = turned(n, 1, 1000) % 86400000
            f.rectangle(0xC0000000, 2, 2, 100, 36)
            text = "%02d:%02d:%02d.%03d\n%12d" % (time // 3600000, time // 60000 % 60, time // 1000 % 60, time % 1000, n)
            for line, chars in enumerate(text.split("\n")):
                for k, ch in enumerate(chars):
                    glyph = np.unpackbits(np.frombuffer(_FONT[ch], np.uint8)[:, None], axis=1)
                    f.mask(0xFFFF8000, glyph * 255, 4 + 8 * k, 4 + 16 * line)
            yield f.planes
            n += 1
    return draw


# --- allrgb, allyuv

def _all(name):
    def draw():
        x, y = np.arange(4096), np.arange(4096)[:, None]
        if name == "allrgb":
            made = [np.broadcast_to(x, (4096, 4096)), np.broadcast_to(y, (4096, 4096)), (x >> 8) | ((y >> 8) << 4)]
        else:
            luma = np.concatenate([np.arange(2048) // 8, np.arange(2048)[::-1] // 8]) % 256
            block, j = np.arange(2048) & ~7, np.arange(2048) % 8
            u = y % 16 + j * 16
            u = np.broadcast_to(u, (4096, 2048))
            chroma = np.zeros((4096, 4096), np.int64)
            chroma[:, block + j] = u
            chroma[:, 4095 - block - j] = 128 + u
            made = [np.broadcast_to(luma, (4096, 4096)), chroma, np.broadcast_to(256 * y // 4096, (4096, 4096))]
        made = [m.astype(np.uint8) for m in made]  # allyuv writes its three planes as they come, also of gbrp
        while True:
            yield [m.copy() for m in made]
    return draw


# --- cellauto, life, sierpinski

def _cellauto(o, size):
    rule = _int(o, "rule", 110, 0, 255)
    ratio = _number(o, "random_fill_ratio", 1 / 1.61803398874989484820, 0, 1)
    scroll, full, stitch = (switch(o.get(k, "1")) for k in ("scroll", "start_full", "stitch"))
    pattern = o.get("pattern")
    if "filename" in o:
        raise ValueError("a pattern from a file")
    if pattern is not None:
        row = pattern.split("\n")[0]
        if "size" in o:
            w, h = size(o["size"])
            if len(pattern) > w:
                raise ValueError("a pattern wider than the picture")
        else:
            w = len(pattern)
            h = int(w * 1.61803398874989484820)
    else:
        w, h = size(o.get("size", "320x518"))
    if not w or not h or w * h > MOST:
        raise ValueError(f"a source of {w}x{h} pixels")
    first = np.zeros(w, np.uint8)
    if pattern is not None:
        at = (w - len(pattern)) // 2
        first[at:at + len(row)] = [33 <= ord(c) <= 126 for c in row]
    else:
        lfg = _Lfg(_seed(o))
        first[:] = [lfg.get() / _U32 <= ratio for _ in range(w)]
    table = np.array([rule >> v & 1 for v in range(8)], np.uint8)

    def draw():
        rows = np.zeros((h, w), np.uint8)
        rows[0] = first
        at = generation = 0

        def evolve():
            nonlocal at, generation
            prev = rows[at]
            left, right = np.roll(prev, 1), np.roll(prev, -1)
            if not stitch:
                left[0] = right[-1] = 0
            at = (at + 1) % h
            rows[at] = table[left << 2 | prev << 1 | right]
            generation += 1
        if full:
            for _ in range(h - 1):
                evolve()
        while True:
            top = (at + 1) % h if scroll and generation >= h else 0
            yield [np.roll(rows, -top, 0) * np.uint8(255)]
            evolve()
    return (w, h), draw


def _life(o, size, fmt):
    if "filename" in o:
        raise ValueError("a grid from a file")
    w, h = size(o.get("size", "320x240"))
    if w * h > MOST:
        raise ValueError(f"a source of {w}x{h} pixels")
    text = o.get("rule", "B3/S23")
    born = stay = 0
    if text[:1] in "bBsS" and text:
        if not all(part[:1] in "bBsS" and part[:1] and all(c in "012345678" for c in part[1:]) and len(set(part[1:])) == len(part[1:])
                   for part in text.split("/")) or len({p[:1].lower() for p in text.split("/")}) != len(text.split("/")):
            raise ValueError(f"the rule {text}")
        for part in text.split("/"):
            bits = sum(1 << int(c) for c in part[1:])
            born, stay = (bits, stay) if part[0] in "bB" else (born, bits)
    elif text.isdigit():
        born, stay = int(text) & 511, int(text) >> 9 & 0xffff
    else:
        raise ValueError(f"the rule {text}")
    ratio = _number(o, "random_fill_ratio", 1 / 1.61803398874989484820, 0, 1)
    stitch = switch(o.get("stitch", "1"))
    mold = _int(o, "mold", 0, 0, 255)
    alive_c, dead_c, mold_c = (np.array(colour(o.get(k, d))[:3], np.int64) for k, d in (("life_color", "white"), ("death_color", "black"), ("mold_color", "black")))
    coloured = mold or (alive_c != 255).any() or (dead_c != 0).any()
    if (fmt == "rgb24") != bool(coloured):
        raise ValueError("life draws gray frames (format=gray), or rgb24 ones with mold or colours (format=rgb24)")
    lfg = _Lfg(_seed(o))
    first = np.array([lfg.get() / _U32 <= ratio for _ in range(w * h)], bool).reshape(h, w)

    def draw():
        grid = np.where(first, 255, 0).astype(np.int64)
        while True:
            if not coloured:
                yield [np.where(grid == 255, 255, 0).astype(np.uint8)]
            else:
                age = np.minimum((255 - grid) * mold, 255)[..., None]
                dead = ((dead_c * 256 + (mold_c - dead_c) * age + 128) * 257) >> 16 if mold else np.broadcast_to(dead_c, (h, w, 3))
                a = np.where((grid == 255)[..., None], alive_c, dead).astype(np.uint8)
                yield [a[..., k] for k in range(3)]
            live = (grid == 255).astype(np.int64)
            padded = np.pad(live, 1, mode="wrap" if stitch else "constant")
            count = sum(padded[1 + dy:h + 1 + dy, 1 + dx:w + 1 + dx] for dy in (-1, 0, 1) for dx in (-1, 0, 1) if dx or dy)
            alive = (np.where(grid == 255, stay, born) >> count) & 1
            grid = np.where(alive == 1, 255, np.maximum(grid - 1, 0))
    return (w, h), draw


def _sierpinski(o, w, h):
    seed = _seed(o, "seed")
    jump = _int(o, "jump", 100, 1, 10000)
    kind = {"carpet": 0, "0": 0, "triangle": 1, "1": 1}.get(o.get("type", "0"))
    if kind is None:
        raise ValueError(f"type={o['type']}")

    def draw():
        lfg = _Lfg(seed)
        x = y = tx = ty = 0
        while True:
            if x == tx and y == ty:
                r, mod = lfg.get(), 2 * jump + 1
                tx += (r & 0xffff) % mod - jump
                ty += (r >> 16) % mod - jump
            else:
                x += (x < tx) - (x > tx)
                y += (y < ty) - (y > ty)
            px = np.broadcast_to(x + np.arange(w, dtype=np.int64), (h, w))
            py = np.broadcast_to(y + np.arange(h, dtype=np.int64)[:, None], (h, w))
            if kind:
                black = (px & py) != 0
            else:
                black, a, b = np.zeros((h, w), bool), px, py
                live = (a != 0) & (b != 0)
                while live.any():
                    hit = live & (np.abs(np.fmod(a, 3)) == 1) & (np.abs(np.fmod(b, 3)) == 1)
                    black |= hit
                    a, b = np.sign(a) * (np.abs(a) // 3), np.sign(b) * (np.abs(b) // 3)
                    live &= ~hit & (a != 0) & (b != 0)
            a = np.where(black, 0, 255).astype(np.uint8)
            yield [a, a.copy(), a.copy()]
    return draw


# --- gradients

def _gradients(o, w, h):
    n = _int(o, "nb_colors", 2, 2, 8)
    kind = {"linear": 0, "radial": 1, "circular": 2, "spiral": 3}.get(o.get("type", "0"))
    kind = _int(o, "type", 0, 0, 3) if kind is None else kind
    if any(o.get(f"c{i}", "random") == "random" for i in range(n)):
        raise ValueError(f"random colours: give c0 to c{n - 1}")
    colours = np.array([colour(o[f"c{i}"]) if i < n else (0, 0, 0, 0) for i in range(8)], np.float32)
    at = [_int(o, k, -1, -1) for k in ("x0", "y0", "x1", "y1")]
    if any(not 0 <= v < m for v, m in zip(at, (w, h, w, h))):
        lfg = _Lfg(_seed(o, "seed"))
        at = [v if 0 <= v < m else lfg.get() % m for v, m in zip(at, (w, h, w, h))]
    speed = np.float32(_number(o, "speed", 0.01, 0.00001, 1))
    libm = ctypes.CDLL("libm.so.6")
    for name, count in (("sinf", 1), ("cosf", 1), ("atan2f", 2), ("fmodf", 2)):
        f = getattr(libm, name)
        f.restype, f.argtypes = ctypes.c_float, [ctypes.c_float] * count
    atan2f = np.frompyfunc(libm.atan2f, 2, 1)
    f32 = np.float32

    def draw():
        pts = 0
        px, py = np.arange(w, dtype=np.float32)[None, :], np.arange(h, dtype=np.float32)[:, None]
        px, py = np.broadcast_to(px, (h, w)), np.broadcast_to(py, (h, w))
        while True:
            angle = f32(libm.fmodf(f32(pts) * speed, f32(2.0 * math.pi)))
            w2, h2 = f32(w) / f32(2), f32(h) / f32(2)
            c, s = f32(libm.cosf(angle)), f32(libm.sinf(angle))
            x0, y0, x1, y1 = (f32(v) for v in at)
            fx0 = (x0 - w2) * c - (y0 - h2) * s + w2
            fy0 = (x0 - w2) * s + (y0 - h2) * c + h2
            fx1 = (x1 - w2) * c - (y1 - h2) * s + w2
            fy1 = (x1 - w2) * s + (y1 - h2) * c + h2
            opx, opy, odx, ody = px - fx0, py - fy0, fx1 - fx0, fy1 - fy0
            if kind == 0:
                length, along = odx * odx + ody * ody, opx * odx + opy * ody
            elif kind == 1:
                length, along = np.sqrt(odx * odx + ody * ody), np.sqrt(opx * opx + opy * opy)
            else:
                length = f32(math.pi * 2.0)
                turn = atan2f(opx, opy).astype(np.float64) + math.pi
                if kind == 3:
                    turn = turn + (px / max(fx0, fx1)).astype(np.float64)
                    turn = np.fmod(turn.astype(np.float32), f32(2.0 * math.pi))
                along = turn.astype(np.float32)
            with np.errstate(all="ignore"):
                factor = along / length
            factor = np.where(factor > 0, np.minimum(factor, f32(1)), f32(0))
            scaled = factor * f32(n + (kind >= 2) - 1)
            i = np.floor(scaled).astype(np.int64)
            j = i + 1
            last = i >= n - 1
            i, j = np.where(last, n - 1, i), np.where(last, 0, j)
            x = scaled - i.astype(np.float32)
            y = f32(1) - x
            out = np.rint(colours[i] * y[..., None] + colours[j] * x[..., None])
            out = np.where((factor <= 0)[..., None], colours[0], np.where((factor >= 1)[..., None], colours[n - 1], out)).astype(np.uint8)
            yield [out[..., k] for k in range(4)]
            pts += 1
    return draw


# --- mptestsrc

_MPTESTS = "dc_luma dc_chroma freq_luma freq_chroma amp_luma amp_chroma cbp mv ring1 ring2 all".split()


def _mptestsrc(o):
    text = o.get("test", "all")
    test = _MPTESTS.index(text) if text in _MPTESTS else _int(o, "test", 10, 0, 10)
    most = _int(o, "max_frames", 30, 1)
    cos = np.array([[(math.sqrt(0.125) if i == 0 else 0.5) * math.cos((math.pi / 8.0) * i * (j + 0.5)) for j in range(8)] for i in range(8)])

    def idct(src):
        """src: [blocks, 8, 8] of integers; the sums in the order of the C loops, one term after the other."""
        src = src.astype(np.float64)
        tmp = sum(cos[k, :][None, None, :] * src[:, :, k:k + 1] for k in range(8))
        out = sum(cos[k, :][None, :, None] * tmp[:, k:k + 1, :] for k in range(8))
        return np.clip(np.rint(out), 0, 255).astype(np.uint8)

    def basis(plane, places):
        """places: (x, y, amp, freq, dc) of blocks."""
        src = np.zeros((len(places), 64), np.int64)
        for k, (_, _, amp, freq, dc) in enumerate(places):
            src[k, 0] = dc
            if amp:
                src[k, freq] = amp
        for (x, y, *_), block in zip(places, idct(src.reshape(-1, 8, 8))):
            plane[y:y + 8, x:x + 8] = block

    def draw():
        n = 0
        while True:
            luma, u, v = np.zeros((512, 512), np.uint8), np.full((256, 256), 128, np.uint8), np.full((256, 256), 128, np.uint8)
            frame, mod = n // most, n % most
            tt = test
            if tt == 10 and mod:
                tt = frame % 10
            if tt in (0, 1):
                plane, color = (luma if tt == 0 else u), mod
                for y in range(0, 256, 16):
                    for x in range(0, 256, 16):
                        plane[y:y + 8, x:x + 8] = color & 255
                        color += 1
            elif tt in (2, 3):
                basis(luma if tt == 2 else u, [(16 * (f % 8), 16 * (f // 8), 4 * (96 + mod), f, 1024) for f in range(64)])
            elif tt in (4, 5):
                basis(luma if tt == 4 else u, [(16 * (k % 16), 16 * (k // 16), 4 * (mod + k), 1, 1024) for k in range(256)])
            elif tt == 6:
                places = [[], [], []]
                for cbp in range(64):
                    x, y = 16 * (cbp % 8), 16 * (cbp // 8)
                    for bit, (p, dx, dy) in enumerate(((0, 2 * x, 2 * y), (0, 2 * x + 8, 2 * y), (0, 2 * x, 2 * y + 8), (0, 2 * x + 8, 2 * y + 8),
                                                       (1, x, y), (2, x, y))):
                        if cbp >> bit & 1:
                            places[p].append((dx, dy, (64 + mod) * 4, 1, 1024))
                for plane, mine in zip((luma, u, v), places):
                    basis(plane, mine)
            elif tt == 7:
                for y in range(256):
                    if not y & 16:
                        luma[y, :256] = (np.arange(256) + mod * 8 // (y // 32 + 1)) & 255
            elif tt == 8:
                color = 0
                for y in range(mod, 256, 16):
                    for x in range(mod, 256, 16):
                        luma[y:y + 16, x:x + 16] = (color if (x + y) & 16 else -color) & 255
                        color += 1
            elif tt == 9:
                x, y = np.arange(256), np.arange(256)[:, None]
                d = np.hypot(x - 128, y - 128)
                inside = d / 20 - (d / 20).astype(np.int64) < mod / 30.0
                luma[:256, :256] = np.where(inside, 255, x)
                luma[:256, 256:] = np.where(inside, 0, x)
            yield [luma, u, v]
            n += 1
    return draw


def read(name, args):
    return options(name, args, MOVING[name][0])


def picture(name, args, fmt, layout, size):
    """fmt: the format that the graph wants; layout: vision_ffmpeg.FORMATS[fmt]; size: the parser of the sizes of the command line."""
    o = read(name, args)
    rate(o)
    if o.get("sar", "1") not in ("1", "1/1", "1:1"):
        raise ValueError("a sample aspect ratio")
    sub, comps = layout[:2]
    full = matrix = None
    if name in ("cellauto", "life"):
        (w, h), draw = _cellauto(o, size) if name == "cellauto" else _life(o, size, fmt)
        return (w, h), full, matrix, None, draw
    if name in ("allrgb", "allyuv"):
        w = h = 4096
    elif name == "mptestsrc":
        w = h = 512
    else:
        w, h = size(o.get("size", "640x480" if name in ("sierpinski", "gradients") else "320x240"))
    if name == "testsrc2":
        sw, sh = map(max, zip(*sub))
        w, h = w >> sw << sw, h >> sh << sh
    if w * h > MOST:
        raise ValueError(f"a source of {w}x{h} pixels")
    if not w or not h:
        raise ValueError("an empty picture")
    if name == "testsrc":
        draw = _testsrc(o, w, h)
    elif name == "testsrc2":
        draw = _testsrc2(o, comps, sub, w, h)
    elif name in ("allrgb", "allyuv"):
        draw = _all(name)
    elif name == "sierpinski":
        draw = _sierpinski(o, w, h)
    elif name == "gradients":
        draw = _gradients(o, w, h)
    else:
        draw = _mptestsrc(o)
    return (w, h), full, matrix, seconds(o), draw
