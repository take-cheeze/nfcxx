"""Filters that work on a picture's spectrum (vf_fftdnoiz.c, vf_fftfilt.c, vf_convolve.c), written on planes.

The Fourier transforms are radix-2 in float32 operators, not av_tx's, whose assembly differs with the CPU. A result is within
1 of ffmpeg's: it is rounded (or cut off) from a float that is that near to ffmpeg's. No arguments about order of sums
are made for them beyond that.

The blocks or rows of a picture are side by side in one tensor, and a transform of length n runs along an axis in all of them at
once: stage by stage, each a Gather of the two places of every butterfly, a product with its twiddle factors and a sum."""
import numpy as np

from vision_ffmpeg_text import Expression

f32, f64 = np.float32, np.float64


def _within(t, most):
    """A Real that is known to be at most `most` in size, which its operands' ranges do not tell."""
    return t._made(t.name, -most, most)


def _size(t):
    return max(abs(t.lo), abs(t.hi), 1.0)


def _factors(g, axis, values, h, w):
    """values along the axis, the same in every block and every row or column."""
    values = np.tile(np.asarray(values, f32), (w if axis == 3 else h) // len(values))
    return g.real_cols(values, h, f32) if axis == 3 else g.real_rows(values, w, f32)


def _fft(g, re, im, axis, n, inverse, imaginary=True):
    """The transforms of length n, a power of 2, of each run of n places along the axis. inverse: not divided by n.
    imaginary: whether the imaginary part is wanted."""
    h, w = re.h, re.w
    long = w if axis == 3 else h
    bits = n.bit_length() - 1
    order = np.array([int(format(i, f"0{bits}b")[::-1], 2) for i in range(n)])
    base = np.repeat(np.arange(long // n) * n, n)
    local = np.tile(np.arange(n), long // n)
    re, im = g.pick(re, axis, base + order[local]), g.pick(im, axis, base + order[local])
    most = max(_size(re), _size(im))
    for stage in range(bits):
        half = 1 << stage
        first = base + (local & ~half)
        second = base + (local | half)
        sign = np.where(local[:n] & half, -1.0, 1.0)
        angle = (2 if inverse else -2) * np.pi * (local[:n] & (half - 1)) / (2 * half)
        ar, ai, br, bi = (g.pick(t, axis, at) for t, at in ((re, first), (im, first), (re, second), (im, second)))
        cos, sin = sign * np.cos(angle), sign * np.sin(angle)
        last = stage == bits - 1
        if stage == 0:  # the factor is 1
            s = _factors(g, axis, sign, h, w)
            re, im = ar + br * s, ai + bi * s
        else:
            c, s = _factors(g, axis, cos, h, w), _factors(g, axis, sin, h, w)
            re = ar + _within(br * c - bi * s, most * 2)
            im = ai + _within(bi * c + br * s, most * 2) if imaginary or not last else im
        most *= 2
        re, im = _within(re, most), _within(im, most)
    return re, im


def _log2_above(x):
    """The least power of 2 that is at least x."""
    return 1 << (x - 1).bit_length()


# --- fftdnoiz, a block's transform, its small coefficients made smaller, and back

def _fftdnoiz(g, planes, a):
    block, over, hard = a["block"], a["overlap"], a["hard"]
    sigma, amount = f32(a["sigma"]), f32(a["amount"])
    step, half = block - over, over // 2
    limit = f32(f32(1) - amount)
    depthless = f32(sigma / f32(block * block))
    # the window: hanning of block + 1 places, and the products of two of them
    lut = np.array([0.5 * (1 - np.cos(2 * np.pi * i / block)) for i in range(block + 1)], f32)
    window = (lut[:block, None] * lut[None, :block]).astype(f32)
    scale = f32(f32(1) / f32(block * block))
    out = []
    for p in planes:
        nx, ny = (p.w + step - 1) // step, (p.h + step - 1) // step
        # the places of the blocks, and in each how many rows and columns are read: behind them the last one read stands again
        in_y, in_x = ([np.minimum(np.arange(block), min(block, long - k * step + half) - 1) for k in range(count)] for long, count in ((p.h, ny), (p.w, nx)))
        rows = np.concatenate([np.abs(k * step + at - half) for k, at in enumerate(in_y)])
        cols = np.concatenate([k * step + np.abs(at - half) for k, at in enumerate(in_x)])
        h, w = ny * block, nx * block
        x = g.real(g.pick(g.pick(p, 2, rows), 3, cols))
        # (what stands again has the window of where it was read)
        x = x * scale * g.real_plane(window[np.ix_(np.concatenate(in_y), np.concatenate(in_x))])
        zero = g.real_plane(np.zeros((h, w), f32))
        re, im = _fft(g, x, zero, 3, block, False)
        re, im = _fft(g, re, im, 2, block, False)
        power = _within(re * re, _size(re) ** 2) + _within(im * im, _size(im) ** 2)
        power = power._made(power.name, 0, power.hi)
        if hard:
            full = g.real_plane(np.ones((h, w), f32))
            factor = g.real_above(float(depthless), power, full * float(limit), full)
        else:
            q = (power - float(depthless)) / (power + float(f32(1e-15)))
            factor = _within(q, 1.0).max(float(limit))
        re, im = _within(re * factor, _size(re)), _within(im * factor, _size(im))
        re, im = _fft(g, re, im, 2, block, True)
        re, _ = _fft(g, re, im, 3, block, True, imaginary=False)
        # a pixel is in one block's middle
        at_y, at_x = (np.arange(long) // step * block + half + np.arange(long) % step for long in (p.h, p.w))
        v = g.pick(g.pick(re, 2, at_y), 3, at_x)
        divide = window[np.ix_(half + np.arange(p.h) % step, half + np.arange(p.w) % step)]
        out.append((v / g.real_plane(divide)).nearest())
    return out


# --- fftfilt, the spectrum of a whole plane times a number for each place of it

def _extend(long, size):
    """The places that copy_rev gives: the plane, mirrored about its end with its last sample, then towards its start."""
    at = np.arange(size)
    turn = long + (size - long) // 2
    return np.where(at < long, at, np.where(at < turn, 2 * long - at - 1, size - at))


def _weights(text, w, h, across, down):
    """The table that multiplies the spectrum, [across, down] places: across is the x of the expression."""
    e = Expression(text, ("X", "Y", "W", "H", "WS", "HS"))
    table = np.empty((down, across), f64)
    env = {"W": float(w), "H": float(h), "WS": float(across), "HS": float(down)}
    cache = {}
    used = e.used
    for x in range(across):
        env["X"] = float(x)
        for y in range(down):
            env["Y"] = float(y)
            key = (x if "X" in used else 0, y if "Y" in used else 0)
            if key not in cache:
                cache[key] = e(env)
            table[y, x] = cache[key]
    return table


def _fftfilt(g, planes, a):
    out = []
    for p in planes:
        across, down = 1 << p.w.bit_length(), 1 << p.h.bit_length()
        x = g.real(g.pick(g.pick(p, 2, range(p.h)), 3, _extend(p.w, across)))
        zero = g.real_plane(np.zeros((p.h, across), f32))
        re, im = _fft(g, x, zero, 3, across, False)
        # as av_tx's real transform lays it out: re and im of the frequencies below the half one after the other, in `across` columns
        evens = np.arange(across) // 2
        odd = g.real_cols((np.arange(across) % 2).astype(f32), p.h, f32)
        data = g.pick(re, 3, evens) * (1.0 - odd) + g.pick(im, 3, evens) * odd
        data = _within(data, _size(re))
        data = g.pick(data, 2, _extend(p.h, down))
        zero = g.real_plane(np.zeros((down, across), f32))
        vr, vi = _fft(g, data, zero, 2, down, False)
        weight = _weights(a["weight"], p.w, p.h, across, down)
        # the same layout down: place j of a column is the real (j even) or imaginary (j odd) part of frequency j // 2; the frequency
        # down/2 is past the places and is not multiplied
        half = down // 2 + 1
        wr = np.ones((half, across))
        wi = np.ones((half, across))
        wr[:down // 2], wi[:down // 2] = weight[0::2], weight[1::2]
        vr, vi = g.pick(vr, 2, range(half)), g.pick(vi, 2, range(half))
        vr = vr * g.real_plane(wr.astype(f32))
        vi = vi * g.real_plane(wi.astype(f32))
        dc = np.zeros((half, across), f32)
        dc[0, 0] = across * down * a["dc"]
        vr = vr + g.real_plane(dc)
        # back: the whole spectrum of a real signal from its half; the imaginary parts of frequencies 0 and down/2 are not read
        at = np.concatenate([np.arange(half), np.arange(down // 2 - 1, 0, -1)])
        sign = np.concatenate([[0], np.ones(down // 2 - 1), [0], -np.ones(down // 2 - 1)])
        re, im = g.pick(vr, 2, at), g.pick(vi, 2, at) * g.real_rows(sign.astype(f32), across, f32)
        re, _ = _fft(g, re, im, 2, down, True, imaginary=False)
        data = g.pick(re, 2, range(p.h))
        # the same across: columns 2k and 2k+1 are the parts of frequency k; the frequency across/2 is 0
        half = across // 2
        at = np.concatenate([np.arange(half), [0], np.arange(half - 1, 0, -1)])
        keep = g.real_cols((at < half).astype(f32) * (np.arange(across) != half), p.h, f32)
        sign = np.concatenate([[0], np.ones(half - 1), [0], -np.ones(half - 1)])
        re = g.pick(data, 3, 2 * at) * keep
        im = g.pick(data, 3, 2 * at + 1) * g.real_cols(sign.astype(f32), p.h, f32)
        re, _ = _fft(g, re, im, 3, across, True, imaginary=False)
        v = g.pick(re, 3, range(p.w)) * float(f32(f32(1) / f32(across * down)))
        out.append(v.nearest())
    return out


# --- convolve and xcorrelate, the product of two pictures' spectra

def _transform(g, x, n):
    zero = g.real_plane(np.zeros((n, n), f32))
    re, im = _fft(g, x, zero, 3, n, False)
    return _fft(g, re, im, 2, n, False)


def _sums(g, p):
    """The sum of the plane's pixels, as an image of one pixel."""
    return g.pick(g.cumsum(g.pick(g.cumsum(p, 3), 3, [p.w - 1]), 2), 2, [p.h - 1])


def _spread(g, one, h, w):
    """An image of one pixel, all over h by w."""
    return g.pick(g.pick(one, 3, [0] * w), 2, [0] * h)


def _product(g, a, b, noise, scale):
    """(a * (b + noise)) if scale is None, else a * conj(b) * scale."""
    (re, im), (ire, iim) = a, b
    if scale is None:
        ire = ire + float(noise)
    else:
        ire, iim = ire * float(scale), iim * float(-scale)
    one = _within(ire * re, _size(ire) * _size(re)) - _within(iim * im, _size(iim) * _size(im))
    two = _within(iim * re, _size(iim) * _size(re)) + _within(ire * im, _size(ire) * _size(im))
    return one, two


def _back(g, re, im, n):
    re, im = _fft(g, re, im, 2, n, True)
    return _fft(g, re, im, 3, n, True, imaginary=False)[0]


def _centred(long, n):
    """The places of a picture in the middle of n places, its edges carried outwards."""
    return np.clip(np.arange(n) - (n - long) // 2, 0, long - 1)


def _convolve(g, planes, a):
    """planes: the picture, the impulse."""
    p, q = planes
    n = _log2_above(max(p.w, p.h))
    main = g.real(g.pick(g.pick(p, 2, _centred(p.h, n)), 3, _centred(p.w, n)))
    # the impulse, by the sum of its pixels
    total = g.real(_sums(g, q), f32)
    total = _spread(g, total.max(1.0), n, n)
    one = g.real_plane(np.ones((n, n), f32))
    k = g.real(g.pick(g.pick(q, 2, _centred(q.h, n)), 3, _centred(q.w, n)))
    k = k * (one / total)
    k = _within(k, 255.0)
    re, im = _product(g, _transform(g, main, n), _transform(g, k, n), f32(a["noise"]), None)
    v = _back(g, _within(re, _size(re)), _within(im, _size(im)), n)
    # the quarters changed round, then cut off to a byte
    at_y, at_x = ((np.arange(long) - long // 2) % n for long in (p.h, p.w))
    v = g.pick(g.pick(v, 2, at_y), 3, at_x)
    return [(v * float(f32(f32(1) / f32(n * n)))).byte()]


def _normal(g, p, n):
    """The plane less its mean, over its deviation, in the first corner of n by n."""
    wh = p.w * p.h
    total = _sums(g, p)
    top = g.div(g.mul(p, p), 256)
    rest = g.sub(g.mul(p, p), g.mul(top, 256))
    rest.lo, rest.hi = 0, 255  # which their ranges do not tell
    squares = g.real(_sums(g, top), f64) * 256.0 + g.real(_sums(g, rest), f64)
    mean = g.real(total, f64) * (1.0 / wh)
    var = squares * (1.0 / wh) - mean * mean
    dev = _within(var, 255.0 ** 2).max(0.0).sqrt()
    mean = _spread(g, mean, n, n).to(f32)
    scale = _spread(g, dev, n, n).max(1e-6).to(f32)
    at_y, at_x = (np.minimum(np.arange(n), long - 1) for long in (p.h, p.w))
    inside = g.real_plane(np.outer(np.arange(n) < p.h, np.arange(n) < p.w).astype(f32))
    x = g.real(g.pick(g.pick(p, 2, at_y), 3, at_x)) - mean
    x = x / scale
    return _within(x * inside, 1e4)


def _xcorrelate(g, planes, a):
    """planes: the picture, the other one."""
    p, q = planes
    n = _log2_above(max(p.w, p.h))
    one, two = _transform(g, _normal(g, p, n), n), _transform(g, _normal(g, q, n), n)
    scale = f32(f32(1) / f32(n * n))
    re, im = _product(g, one, two, 0, scale)
    v = _back(g, _within(re, _size(re)), _within(im, _size(im)), n)
    v = g.pick(g.pick(v, 2, range(p.h)), 3, range(p.w))
    return [(v * float(f32(f32(scale * f32(255)) * f32(16)))).byte()]


WRITTEN = {
    "fftdnoiz": (("sigma", "amount", "block", "overlap", "hard"), _fftdnoiz),
    "fftfilt": (("weight", "dc"), _fftfilt),
    "convolve": (("noise",), _convolve),
    "xcorrelate": ((), _xcorrelate),
}
