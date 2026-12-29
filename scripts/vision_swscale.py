"""ffmpeg's `scale` filter, which also converts pixel formats, in exact integer arithmetic (scripts/vision_ints.py).

This is libswscale 6.1 as it runs on x86-64 with AVX2, whose rounding the flags choose: rows are scaled into 15 bits, then the
columns; with the default flags the columns are the sum of the upper halves of 16-bit products (yuv2yuvX.asm), but the last two
rows of the luma are done in C, and with `accurate_rnd` or `bitexact` all are. What goes through code that is not written down
here is refused by name.
"""
import math

# name: log2 shrink of the chroma's width and height
YUV = {"yuv420p": (1, 1), "yuv422p": (1, 0), "yuv444p": (0, 0), "yuv440p": (0, 1)}
RGB = {"gbrp": "gbr", "rgb24": "rgb", "bgr24": "bgr"}
ALGORITHMS = ("fast_bilinear", "bilinear", "bicubic", "experimental", "neighbor", "area", "bicublin", "gauss", "sinc", "lanczos", "spline")
OTHER = ("accurate_rnd", "full_chroma_int", "full_chroma_inp", "bitexact", "print_info")
MATRICES = {"bt709": (117489, 138438, 13975, 34925), "fcc": (104448, 132798, 24759, 53109), "smpte240m": (117579, 136230, 16907, 35559),
            "bt601": (104597, 132201, 25675, 53279), "bt2020": (110013, 140363, 12277, 42626)}
MATRICES |= dict.fromkeys(("bt470", "smpte170m", "auto"), MATRICES["bt601"])


def parse_flags(text):
    """The names of sws_flags, as av_opt_set reads them: a name replaces the default, +name adds to it."""
    flags = {"bicubic"}
    if text and text[0] not in "+-":
        flags = set()
        text = "+" + text
    while text:
        sign, text = text[0], text[1:]
        end = min([i for i in (text.find("+"), text.find("-")) if i >= 0], default=len(text))
        name, text = text[:end], text[end:]
        name = {"point": "neighbor"}.get(name, name)
        if name not in ALGORITHMS and name not in OTHER:
            raise ValueError(f"the scaling flag {name}")
        flags = flags | {name} if sign == "+" else flags - {name}
    some = flags & set(ALGORITHMS)
    if len(some) > 1:
        raise ValueError(f"more than one scaling algorithm: {', '.join(sorted(some))}")
    if "fast_bilinear" in flags:
        raise ValueError("fast_bilinear is not supported: its result depends on the processor")
    return flags - {"print_info"} | (set() if some else {"bicubic"})


# --- The weights (initFilter of libswscale/utils.c)

def _cdiv(a, b):
    """C's division, for b > 0."""
    return a // b if a >= 0 else -(-a // b)


def _spline(a, b, c, d, dist):
    while dist > 1.0:
        a, b, c, d, dist = 0.0, b + 2.0 * c + 3.0 * d, c + 3.0 * d, -b - 3.0 * c - 6.0 * d, dist - 1.0
    return ((d * dist + c) * dist + b) * dist + a


SPREAD = {"area": 1, "bicubic": 4, "bilinear": 2, "gauss": 8, "sinc": 20, "spline": 20, "experimental": 8}


def _coefficient(kind, d, inc, fone, p0, p1):
    f = d * (1.0 / (1 << 30))
    if kind == "bicubic":
        b = int((0 if p0 is None else p0) * (1 << 24))
        c = int((0.6 if p1 is None else p1) * (1 << 24))
        if d >= 1 << 31:
            return 0
        dd = d * d >> 30
        ddd = dd * d >> 30
        if d < 1 << 30:
            v = (12 * (1 << 24) - 9 * b - 6 * c) * ddd + (-18 * (1 << 24) + 12 * b + 6 * c) * dd + (6 * (1 << 24) - 2 * b) * (1 << 30)
        else:
            v = (-b - 6 * c) * ddd + (6 * b + 30 * c) * dd + (-12 * b - 48 * c) * d + (8 * b + 24 * c) * (1 << 30)
        return _cdiv(v, (1 << 54) // fone)
    if kind == "experimental":
        a = 1.0 if p0 is None else p0
        c = math.cos(f * math.pi) if f < 1.0 else -1.0
        c = -math.pow(-c, a) if c < 0.0 else math.pow(c, a)
        return int((c * 0.5 + 0.5) * fone)
    if kind == "area":
        d2 = d - (1 << 29)
        v = 1 << 46 if d2 * inc < -(1 << 45) else (-d2 * inc + (1 << 45) if d2 * inc < 1 << 45 else 0)
        return v * (fone >> 46)
    if kind == "gauss":
        return int(2.0 ** (-(3.0 if p0 is None else p0) * f * f) * fone)
    if kind == "sinc":
        return int((math.sin(f * math.pi) / (f * math.pi) if d else 1.0) * fone)
    if kind == "lanczos":
        p = 3.0 if p0 is None else p0
        if f > p:
            return 0
        return int((math.sin(f * math.pi) * math.sin(f * math.pi / p) / (f * f * math.pi * math.pi / p) if d else 1.0) * fone)
    if kind == "bilinear":
        return max((1 << 30) - d, 0) * (fone >> 30)
    p = -2.196152422706632
    return int(_spline(1.0, 0.0, p, -p - 1.0, f) * fone)


def init_filter(inc, src, dst, align, one, kind, params, src_pos, dst_pos, bitexact, vec=None):
    """(first pixel, weights) for each pixel of the result. vec: a filter of the source (SwsFilter), which the weights are convolved with."""
    fone = 1 << (54 - min((src // dst).bit_length() - 1 if src // dst else 0, 8))
    p0, p1 = params
    if abs(inc - 0x10000) < 10 and src_pos == dst_pos:
        at, rows = list(range(dst)), [[fone] for _ in range(dst)]
    elif kind == "neighbor" or (kind == "area" and inc <= 1 << 16):
        n = 1 if kind == "neighbor" else 2
        x = ((dst_pos * inc) >> 8) - ((src_pos * 0x8000) >> 7)
        at, rows = [], []
        for _ in range(dst):
            xx = (x - ((n - 1) << 15) + (1 << 15)) >> 16
            at.append(xx)
            rows.append([fone] if n == 1 else [max(fone - abs((xx + j) * (1 << 16) - x) * (fone >> 16), 0) for j in range(2)])
            x += inc
    else:
        factor = math.ceil(2 * p0) if kind == "lanczos" and p0 is not None else 6 if kind == "lanczos" else SPREAD[kind]
        n = 1 + factor if inc <= 1 << 16 else 1 + (factor * src + dst - 1) // dst
        n = max(min(n, src - 2), 1)
        x = ((dst_pos * inc) >> 7) - ((src_pos * 0x10000) >> 7)
        at, rows, known = [], [], {}
        for _ in range(dst):
            xx = _cdiv(x - (n - 2) * (1 << 16), 1 << 17)
            at.append(xx)
            row = []
            for j in range(n):
                d = abs((xx + j) * (1 << 17) - x) << 13
                if inc > 1 << 16:
                    d = d * dst // src
                if d not in known:
                    known[d] = _coefficient(kind, d, inc, fone, p0, p1)
                row.append(known[d])
            rows.append(row)
            x += 2 * inc
    if vec is not None:
        size = len(rows[0])
        at = [p + (size - 1) // 2 - (size + len(vec) - 2) // 2 for p in at]
        wide = []
        for row in rows:
            got = [0] * (size + len(vec) - 1)
            for k, c in enumerate(vec):
                for j, f in enumerate(row):
                    got[k + j] = int(float(got[k + j]) + c * float(f))  # int64_t += double
            wide.append(got)
        rows = wide
    size, least = len(rows[0]), 0
    for i in range(dst - 1, -1, -1):  # near zeros go
        row, cut, few = rows[i], 0, size
        for _ in range(size):
            cut += abs(row[0])
            if cut > 0.002 * fone or (i < dst - 1 and at[i] >= at[i + 1]):
                break
            row.append(0)
            del row[0]
            at[i] += 1
        cut = 0
        for j in range(size - 1, 0, -1):
            cut += abs(row[j])
            if cut > 0.002 * fone:
                break
            few -= 1
        least = max(least, few)
    if least == 1 and align == 2:
        align = 1
    n = (least + align - 1) & ~(align - 1)
    if n >= 256:
        raise ValueError("scale: too great a reduction")
    out = []
    for i, row in enumerate(rows):
        row = [0 if j >= size or (bitexact and j >= least) else row[j] for j in range(n)]
        if at[i] < 0:
            for j in range(1, n):
                left = max(j + at[i], 0)
                v, row[j] = row[j], 0
                row[left] += v
            at[i] = 0
        if at[i] + n > src:
            shift, acc = at[i] + min(n - src, 0), 0
            for j in range(n - 1, -1, -1):
                if at[i] + j >= src:
                    acc += row[j]
                    row[j] = 0
            row = [0 if j < shift else row[j - shift] for j in range(n)] if shift >= 0 else row
            at[i] -= shift
            row[src - 1 - at[i]] += acc
        total = (sum(row) + one // 2) // one or 1
        error, whole = 0, []
        for v in row:
            v += error
            q = _cdiv(v + (total >> 1), total) if v >= 0 else _cdiv(v - (total >> 1), total)
            whole.append(q)
            error = v - q * total
        out.append(whole)
    return at, out


def blurred(g, v, vec):
    """A gray plane scaled to its own size with the source filter `vec` in both directions, with flags=bicubic or point: rows in 15
    bits, then columns as scale() does them (the last two rows in C)."""
    at, k = init_filter(1 << 16, v.w, v.w, 4, 1 << 14, "bicubic", (None, None), 128, 128, False, vec)
    across = g.clamp(g.shr(g.fir(v, 3, [[p + j for j in range(len(k[0]))] for p in at], k), 7), -2 ** 31, 32767)
    at, k = init_filter(1 << 16, v.h, v.h, 2, 1 << 12, "bicubic", (None, None), 128, 128, False, vec)
    at = [[p + j for j in range(len(k[0]))] for p in at]
    n = len(k[0])
    if n == 1:
        return g.clamp(g.shr(g.add(g.pick(across, 2, [min(p[0], across.h - 1) for p in at]), 64), 7))
    cut = max(v.h - 2, 0)
    parts = []
    if cut:
        parts.append(g.clamp(g.shr(g.fir(across, 2, at[:cut], k[:cut], (64 + 8 * (n - 1)) >> 4, each=16), 3)))
    if cut < v.h:
        parts.append(g.clamp(g.shr(g.fir(across, 2, at[cut:], k[cut:], 64 << 12), 19)))
    return parts[0] if len(parts) == 1 else g.stack(*parts)


# --- One conversion

def _place(shrink, pos, vertical):
    if pos == -513:
        pos = 128 if vertical and shrink == 1 else (128 << shrink) - 128
    return (pos + 128) >> shrink


def _to_yuv(table):
    """The weights of r, g, b for Y, U, V, in 15 bits (fill_rgb2yuv_table)."""
    one = 1 << 15
    if table == MATRICES["bt601"]:
        def of(c, k):
            return int(c * k / 255 * one + 0.5)
        return ((of(0.299, 219), of(0.587, 219), of(0.114, 219)), (-of(0.169, 224), -of(0.331, 224), of(0.5, 224)),
                (of(0.5, 224), -of(0.419, 224), -of(0.081, 224)))

    def rdiv(a, b):
        return _cdiv(a + (b >> 1), b) if a >= 0 else _cdiv(a - (b >> 1), b)
    vr, ub, ug, vg = table[0], table[1], -table[2], -table[3]
    big = 65536
    w, v = rdiv(big * big * ug, ub), rdiv(big * big * vg, vr)
    z = big * big - w - v
    cy, cu, cv = rdiv(big * 255 // 219 * z, big), rdiv(ub * z, big), rdiv(vr * z, big)
    return ((-rdiv(one * v, cy), rdiv(one * big * big, cy), -rdiv(one * w, cy)), (rdiv(one * v, cu), -rdiv(one * big * big, cu), rdiv(one * (z + w), cu)),
            (rdiv(one * (v + z), cv), -rdiv(one * big * big, cv), rdiv(one * w, cv)))


def _int16(f):
    r = (f + (1 << 15)) >> 16
    return max(-0x7FFF, min(r, 0x7FFF))


class _Back:
    """The numbers of ff_yuv2rgb_c_init_tables."""

    def __init__(self, table, full):
        crv, cbu, cgu, cgv = table[0], table[1], -table[2], -table[3]
        cy, oy = 1 << 16, 0
        if full:
            crv, cbu = crv * 224 // 255, cbu * 224 // 255
            cgu, cgv = _cdiv(cgu * 224, 255), _cdiv(cgv * 224, 255)
        else:
            cy, oy = cy * 255 // 219, 16 << 16
        self.y, self.off9, self.off3 = _int16(cy << 13), _int16(oy << 9), _int16(oy << 3)
        self.rv, self.gv, self.gu, self.bu = (_int16(c << 13) for c in (crv, cgv, cgu, cbu))
        self.cy, self.oy, self.first = cy, oy, (384 if full else 326) + 512
        self.t = [_cdiv((c << 16) + 0x8000, cy) for c in (crv, cgv, cgu, cbu)]


def _matrix(g, terms):
    """The sum of image * weight, and half, >> 22 and cut to 8 bits. swscale adds in 32 bits, which can wrap where the weights
    of the scaling overshoot; the sum here is of the upper and lower parts of the images, and wraps where that one does."""
    split = []
    for v, k in terms:
        high = g.shr(v, 11)
        low = g.sub(v, g.mul(high, 1 << 11))
        low.lo, low.hi = 0, 2047
        split.append((high, low, k))
    q = g.shr(g.add(g.sum([(h, k) for h, _, k in split]), g.shr(g.sum([(l, k) for _, l, k in split], 1 << 21), 11)), 11)
    least, most = (sum(f(v.lo * k, v.hi * k) for v, k in terms) + (1 << 21) for f in (min, max))
    if least < -2 ** 31 or most >= 2 ** 31:
        turns = g.shr(g.add(q, 512), 10)
        q = g.sub(q, g.mul(turns, 1024))
        q.lo, q.hi = -512, 511
    return g.clamp(q)


def scale(g, planes, a):
    """a: width, height, flags, in_format, out_format, in_range and out_range (1: full), in_matrix and out_matrix (names), params."""
    src, dst, flags = a["in_format"], a["out_format"], parse_flags(a["flags"])
    w, h = a["width"], a["height"]
    first = planes[0]
    if not {src, dst} <= {"gray", *YUV, *RGB}:
        raise ValueError(f"scale from {src} to {dst}")
    want = [(0, 0)] if src == "gray" else [(0, 0)] * 3 if src in RGB else [(0, 0)] + [YUV[src]] * 2
    if [v.size for v in planes] != [[-(-first.h >> b), -(-first.w >> a)] for a, b in want]:
        raise ValueError(f"planes of {', '.join(f'{v.w}x{v.h}' for v in planes)} are no {src}")
    if w < 1 or h < 1:
        raise ValueError(f"scale to {w}x{h}")
    params = [None if p != p else p for p in a["params"]]
    try:
        inv, table = MATRICES[a["in_matrix"]], MATRICES[a["out_matrix"]]
    except KeyError as e:
        raise ValueError(f"the colour matrix {e}") from None
    kind = next(iter(flags & set(ALGORITHMS)))
    accurate, exact = "accurate_rnd" in flags, "bitexact" in flags
    s_rgb, d_rgb = src in RGB, dst in RGB
    s_full, d_full = int(not s_rgb and a["in_range"]), int(not d_rgb and a["out_range"])
    same = [first.h, first.w] == [h, w]
    if not s_rgb and not d_rgb and inv != table:
        raise ValueError("scale from one YUV matrix to another")
    s_sub, d_sub = YUV.get(src, (0, 0)), YUV.get(dst, (0, 0))
    if same and (s_full == d_full or d_rgb):
        if s_rgb and d_rgb:
            return [planes[RGB[src].index(c)] for c in RGB[dst]]
        if src in ("yuv420p", "yuv422p") and dst in ("rgb24", "bgr24") and not accurate and h % 2 == 0:
            return _fast(g, planes, _Back(inv, s_full), dst, src == "yuv420p")
        if src == "bgr24" and dst == "yuv420p" and not accurate and w % 2 == 0:
            raise ValueError("bgr24 to yuv420p is only supported with the flag accurate_rnd")
        if not s_rgb and not d_rgb and (src == dst or "gray" in (src, dst) or s_sub == d_sub):
            grey = [g.flat(-(-h >> d_sub[1]), -(-w >> d_sub[0]), 128) for _ in range(2)] if dst != "gray" and src == "gray" else []
            return planes[:1] if dst == "gray" else planes + grey
    whole = d_rgb and ("full_chroma_int" in flags or w % 2 or s_sub == (0, 0) or dst == "gbrp")
    if d_rgb and not whole:
        d_sub = (1, 0)
    if s_rgb and "full_chroma_inp" not in flags and w >> d_sub[0] <= first.w >> 1:
        s_sub = (1, 0)
    if dst == "bgr24" and not whole and not exact:
        raise ValueError("scale to bgr24 is only supported with the flag bitexact, or full_chroma_int")
    size = lambda n, s: -(-n >> s)  # noqa: E731
    chroma = src != "gray" and dst != "gray"
    if s_rgb:
        r, gr, b = (planes[RGB[src].index(c)] for c in "rgb")
        weights = _to_yuv(table)
        half = s_sub[0]
        lum = g.shr(g.sum(zip((r, gr, b), weights[0]), 0x801 << 8), 9)
        if chroma:
            if half:
                n = first.w >> 1
                if first.w % 2:
                    raise ValueError("scale: a chroma of half the width, of RGB frames of an odd width, reads past the row")
                r, gr, b = (g.add(g.pick(v, 3, range(0, 2 * n, 2)), g.pick(v, 3, range(1, 2 * n, 2))) for v in (r, gr, b))
            chr_ = [g.shr(g.sum(zip((r, gr, b), k), 0x4001 << (8 + half)), 9 + half) for k in weights[1:]]
    else:
        lum, chr_ = planes[0], planes[1:]
    shift = 13 if s_rgb else 7

    def across(v, n, pos):
        inc = ((v.w << 16) + (n >> 1)) // n
        at, k = init_filter(inc, v.w, n, 4, 1 << 14, pos[0], params, *pos[1:], exact)
        at = [[p + j for j in range(len(k[0]))] for p in at]
        return g.clamp(g.shr(g.fir(v, 3, at, k), shift), -2 ** 31, 32767)
    kinds = ("bicubic", "bilinear") if kind == "bicublin" else (kind, kind)
    lum = across(lum, w, (kinds[0], 128, 128))
    convert = s_full != d_full and not d_rgb
    if convert:
        lum = g.shr(g.add(g.mul(lum, 14071), 33561947), 14) if s_full else g.shr(g.add(g.mul(g.clamp(lum, -2 ** 31, 30189), 19077), -39057361), 14)
    if chroma:
        chr_ = [across(v, size(w, d_sub[0]), (kinds[1], _place(s_sub[0], -513, False), _place(d_sub[0], -513, False))) for v in chr_]
        if convert:
            chr_ = [g.shr(g.add(g.mul(v, 1799), 4081085), 11) if s_full else
                    g.shr(g.add(g.mul(g.clamp(v, -2 ** 31, 30775), 4663), -9289992), 12) for v in chr_]

    def down(n, m, pos):
        inc = ((n << 16) + (m >> 1)) // m
        at, k = init_filter(inc, n, m, 2, 1 << 12, pos[0], params, *pos[1:], exact)
        return [[p + j for j in range(len(k[0]))] for p in at], k
    y_rows = down(lum.h, h, (kinds[0], 128, 128))
    if chroma or not d_rgb and dst != "gray":
        c_rows = down(chr_[0].h if chroma else first.h, size(h, d_sub[1]), (kinds[1], _place(s_sub[1], -513, True), _place(d_sub[1], -513, True)))
    if d_rgb:
        return _packed(g, lum, chr_ if chroma else None, y_rows, c_rows if chroma else None, _Back(inv, s_full), dst, whole)

    def rows(v, at, k, sub):
        n = len(k[0])
        if n == 1:  # yuv2plane1
            return g.clamp(g.shr(g.add(g.pick(v, 2, [min(p[0], v.h - 1) for p in at]), 64), 7))
        cut = 0 if accurate or exact else sum((y << sub) < h - 2 for y in range(len(at)))
        parts = []
        if cut:
            parts.append(g.clamp(g.shr(g.fir(v, 2, at[:cut], k[:cut], (64 + 8 * (n - 1)) >> 4, each=16), 3)))
        if cut < len(at):
            parts.append(g.clamp(g.shr(g.fir(v, 2, at[cut:], k[cut:], 64 << 12), 19)))
        return parts[0] if len(parts) == 1 else g.stack(*parts)
    out = [rows(lum, *y_rows, 0)]
    if chroma:
        out += [rows(v, *c_rows, d_sub[1]) for v in chr_]
    elif dst != "gray":  # the rows that swscale fills for gray, scaled like others: their sum may be rounded away from 128
        n, m = size(h, d_sub[1]), len(c_rows[1][0])
        cut = 0 if accurate or exact or m == 1 else sum((y << d_sub[1]) < h - 2 for y in range(n))
        values = [min(max((((64 + 8 * (m - 1)) >> 4) + sum((1 << 14) * c >> 16 for c in k)) >> 3, 0), 255) for k in c_rows[1][:cut]]
        out += [g.striped(values + [128] * (n - cut), size(w, d_sub[0]))] * 2
    return out


def _fast(g, planes, k, dst, halved):
    """yuv_2_rgb.asm: every two pixels, and with 4:2:0 every two rows, have the same chroma."""
    y, u, v = planes
    u, v = (g.pick(g.pick(c, 2, [i >> halved for i in range(y.h)]), 3, [i >> 1 for i in range(y.w)]) for c in (u, v))
    high = lambda x, off, c: g.shr(g.mul(g.add(g.mul(x, 8), -off), c), 16)  # noqa: E731
    y = high(y, k.off3, k.y)
    green = g.add(high(u, 1024, k.gu), high(v, 1024, k.gv))
    of = {"r": high(v, 1024, k.rv), "g": green, "b": high(u, 1024, k.bu)}
    return [g.clamp(g.add(y, of[c])) for c in RGB[dst]]


def _packed(g, lum, chroma, y_rows, c_rows, k, dst, whole):
    n, m = len(y_rows[1][0]), len(c_rows[1][0]) if chroma else 1
    round_ = 1 << 9 if whole else 1 << 18
    y_w, c_w = y_rows[1], c_rows[1] if chroma else None
    if chroma and dst != "gbrp" and m == 2 and n <= 2:
        for rows in (c_w, y_w) if n == 2 else (c_w,):
            if not all(sum(r) == 4096 and 0 <= r[1] <= 4096 for r in rows):
                raise ValueError("scale to RGB with these two weights for each row is not supported")
        if n == 2:
            round_ = 0  # yuv2rgb_2: no rounding
        else:
            c_w = [[2048, 2048] if r[1] >= 2048 else [4096, 0] for r in c_w]  # yuv2rgb_1: the mean of two rows, or the first
    elif not chroma and dst != "gbrp" and n == 2:
        raise ValueError("scale of gray to packed RGB with two weights for each row is not supported")
    y = g.fir(lum, 2, y_rows[0], y_w, round_)
    if whole:
        y = (g.add(g.shr(y, 10), -k.off9), k.y)
        if not chroma:
            return [_matrix(g, [y])] * 3
        u, v = (g.shr(g.fir(c, 2, c_rows[0], c_w, round_ - (128 << 19)), 10) for c in chroma)
        of = {"r": [y, (v, k.rv)], "g": [y, (v, k.gv), (u, k.gu)], "b": [y, (u, k.bu)]}
        return [_matrix(g, of[c]) for c in RGB[dst]]
    y = g.shr(y, 19)
    double = [i >> 1 for i in range(lum.w)]
    u, v = (g.pick(g.clamp(g.shr(g.fir(c, 2, c_rows[0], c_w, round_), 19)), 3, double) for c in chroma)
    rv, gv, gu, bu = k.t
    part = lambda x, c: g.add(g.shr(g.mul(x, c), 16), -(c >> 9))  # noqa: E731
    of = {"r": part(v, rv), "g": g.add(part(u, gu), part(v, gv)), "b": part(u, bu)}
    # the table holds pixel i = (-(384 << 16) - 512 * cy - oy + i * cy) >> 16, cut to 8 bits
    base = -(384 << 16) - 512 * k.cy - k.oy + 0x8000 + k.first * k.cy
    return [g.clamp(g.shr(g.add(g.mul(g.add(y, of[c]), k.cy), base), 16)) for c in RGB[dst]]


WRITTEN = {"scale": (("width", "height", "flags", "in_format", "out_format", "in_range", "out_range", "in_matrix", "out_matrix", "params"), scale)}
