"""ffmpeg's datascope and pixscope, after the C of 6.1.1 (vf_datascope.c, drawutils.c): the values of the pixels in a window of the
frame, written out in the 8x8 CGA font. Every number has its own place, so the pixel of the picture that looks at the value
v is a table of v; which pixel of the input it is comes from a number of the picture's row and one of its column."""
import numpy as np

# The glyphs of 0 to 9 and A to F of libavutil's avpriv_cga_font, a byte for each row, the left pixel in the top bit
_FONT = """7cc6cedef6e67c00 307030303030fc00 78cc0c3860ccfc00 78cc0c380ccc7800 1c3c6cccfe0c1e00 fcc0f80c0ccc7800
3860c0f8cccc7800 fccc0c1830303000 78cccc78cccc7800 78cccc7c0c187000 3078ccccfccccc00 fc66667c6666fc00
3c66c0c0c0663c00 f86c6666666cf800 fe6268786862fe00 fe6268786860f000""".split()
GLYPHS = np.array([[[b >> (7 - x) & 1 for x in range(8)] for b in bytes.fromhex(g)] for g in _FONT], np.int32)
_ALPHA = (0x10307 * 255 + 3) >> 8  # of an opaque colour, in ff_blend_mask


def blend(dst, src, mask):
    """blend_pixel of drawutils.c. mask: 0..255, the mean of the mask's bits times 255 over the pixels one byte stands for.
    It is in 32 bits unsigned: an opaque colour weighs 251 more than all, so black on a full mask wraps to 255."""
    a = np.asarray(mask, np.uint64) * _ALPHA
    return (((np.uint64(0x1010101) - a) * np.asarray(dst, np.uint64) + a * np.asarray(src, np.uint64))
            & np.uint64(0xffffffff)) >> np.uint64(24)


def _text(canvas, text, x, y, colour, vertical, sh, sw):
    """draw_text on one plane whose bytes stand for (1 << sh) x (1 << sw) pixels; the frame's size is that of `canvas`
    times these, or one less."""
    plane, fh, fw = canvas
    for ch in text:
        glyph = GLYPHS[int(ch, 16)]
        mask = np.zeros((8 + (1 << sh), 8 + (1 << sw)), np.int64)
        oy, ox = y & ~((1 << sh) - 1), x & ~((1 << sw) - 1)
        mask[y - oy:y - oy + 8, x - ox:x - ox + 8] = glyph * 255
        mask[max(fh - oy, 0):], mask[:, max(fw - ox, 0):] = 0, 0  # outside of the frame
        h, w = mask.shape
        h, w = -(-h >> sh), -(-w >> sw)
        mask = np.pad(mask, ((0, (h << sh) - mask.shape[0]), (0, (w << sw) - mask.shape[1])))
        m = mask.reshape(h, 1 << sh, w, 1 << sw).sum((1, 3)) >> (sh + sw)
        y0, x0 = oy >> sh, ox >> sw
        h, w = max(min(h, plane.shape[0] - y0), 0), max(min(w, plane.shape[1] - x0), 0)
        under = plane[y0:y0 + h, x0:x0 + w]
        under[...] = blend(under, colour, m[:h, :w])
        x, y = (x, y + 8) if vertical else (x + 8, y)


def _datascope(g, planes, a):
    w, h, mode, dec = a["w"], a["h"], a["mode"], a["dec"]
    shift_h, shift_w, black = a["shift_h"], a["shift_w"], a["black"]
    ncomp = len([c for c in a["comps"] if c != "x"])
    alpha = a["comps"].find("a")
    shown = [p for p in range(ncomp) if a["components"] >> p & 1]
    pp = max(len(shown), 1)
    chars = 2 + dec
    digits = 3 if dec else 2
    in_h, in_w = planes[0].h, planes[0].w
    xoff = yoff = 0
    if a["axis"]:
        yoff = len(str(a["x"] + w // (chars * 10))) * 10  # ffmpeg's xmaxlen: the height of the column numbers
        xoff = len(str(a["y"] + h // (pp * 12))) * 10  # ymaxlen: the width of the row numbers
        if h < yoff or w < xoff:
            raise ValueError("datascope: the picture is too small for the numbers of its axes")
    cw, ch = chars * 10, pp * 12
    across = max(min((w - xoff) // cw if w > xoff else 0, in_w - a["x"]), 0)
    down = max(min((h - yoff) // ch if h > yoff else 0, in_h - a["y"]), 0)

    # What is the same for every frame: the background, and the axes
    still = []
    for q in range(len(planes)):
        sh, sw = shift_h[q], shift_w[q]
        plane = np.full((-(-h >> sh), -(-w >> sw)), black[q], np.uint8)
        if a["axis"]:
            canvas = plane, h, w
            y_count, x_count = (h - yoff) // ch, (w - xoff) // cw

            def fill(x, y, fw, fh, q=q, plane=plane, sh=sh, sw=sw):
                plane[y >> sh:(y >> sh) + -(-fh >> sh), x >> sw:(x >> sw) + -(-fw >> sw)] = a["gray"][q]

            def text(s, x, y, vertical):
                if q != alpha and a["comps"][q] != "x":
                    _text(canvas, s, x, y, a["yellow"][q], vertical, sh, sw)
            for y in range(y_count):
                fill(0, yoff + y * ch + (pp + 1) * pp - 2, xoff, 10)
                text(str(a["y"] + y), 2, yoff + y * ch + (pp + 1) * pp, False)
            for x in range(x_count):
                fill(xoff + x * cw + 2 * chars - 2, 0, 10, yoff)
                text(str(a["x"] + x), xoff + x * cw + 2 * chars, 2, True)
        still.append(plane)

    def fixed(q):
        flat = still[q]
        if (flat == flat.flat[0]).all():
            return g.flat(flat.shape[0], flat.shape[1], int(flat.flat[0]))
        # the rows that there are, once each, and which of them every row is
        rows, which = np.unique(flat, axis=0, return_inverse=True)
        h, w = flat.shape
        at = g.add(g.rows(which.reshape(-1).astype(np.int64) * w, w), g.cols(np.arange(w), h))
        return g.table(rows.reshape(-1).astype(np.int32), at)

    if not across or not down:
        return [fixed(q) for q in range(len(planes))]

    out = []
    for q in range(len(planes)):
        sh, sw = shift_h[q], shift_w[q]
        qh, qw = still[q].shape
        # the pixel of the luma where each row and column of this plane starts, its cell and its place in that
        y, x = (np.arange(qh) << sh) - yoff, (np.arange(qw) << sw) - xoff
        in_row, in_col = (y >= 0) & (y < down * ch), (x >= 0) & (x < across * cw)
        row, col = np.where(in_row, y // ch, 0), np.where(in_col, x // cw, 0)
        dy, dx = y % ch - 2, x % cw - 2
        line = np.where((dy >= 0) & (dy < 10 * pp), dy // 10, -1)  # which number of the cell
        gy, gx = np.where(line >= 0, dy % 10, 0), dx % 8
        nth = np.where((dx >= 0) & (dx < 8 * chars), dx // 8, -1)  # which digit of it
        glyph_row = in_row & (line >= 0) & (line < len(shown)) & (gy < 8)
        glyph_col = in_col & (nth >= 0) & (nth < digits)  # the newline after the digits takes no room

        def value(p, q=q):
            """The pixels of the input's plane p that the cells show."""
            ys = np.minimum((a["y"] + row) >> shift_h[p], planes[p].h - 1)
            xs = np.minimum((a["x"] + col) >> shift_w[p], planes[p].w - 1)
            return g.taken(planes[p], g.add(g.rows(ys * planes[p].w, qw), g.cols(xs, qh)))

        def product(r, c):
            return g.mul(g.rows(r.astype(np.int64), qw), g.cols(c.astype(np.int64), qh))

        cell = product(in_row, in_col)
        color2 = mode == 2
        blended = q != alpha and a["comps"][q] != "x" and bool(shown)
        own = value(q) if color2 or (mode == 1 and blended) else None
        v = fixed(q)
        if color2:
            v = g.where("Greater", cell, 0, own, v)
        if blended:
            # the value whose digit is at each place: that of the component of its line of the cell
            number = value(shown[0])
            for k in range(1, len(shown)):
                number = g.where("Equal", g.rows(np.where(line == k, 1, 0), qw), 1, value(shown[k]), number)
            # for each place of a glyph that a byte of this plane stands for (digit, row, column) and each value: how
            # many of the pixels there are set
            by, bx = 8 >> sh, 8 >> sw
            v_ = np.arange(256)
            code = [v_ // 100, v_ // 10 % 10, v_ % 10] if dec else [v_ >> 4, v_ & 15]
            blocks = GLYPHS.reshape(16, by, 1 << sh, bx, 1 << sw).sum((2, 4))
            count = np.stack([blocks[code[n]].transpose(1, 2, 0) for n in range(digits)])  # digit, row, column, value
            key = g.add(g.rows(np.where(glyph_row, gy >> sh, 0) * bx * 256, qw),
                        g.cols((np.where(glyph_col, nth, 0) * by * bx + np.where(glyph_col, gx >> sw, 0)) * 256, qh))
            # (digit, row, column) is digit * by * bx + row * bx + column
            isg = product(glyph_row, glyph_col)
            mean = (np.arange((1 << sh + sw) + 1) * 255) >> (sh + sw)
            sets = g.table(count.reshape(-1).astype(np.int32), g.add(key, number))
            if mode == 0:
                table = blend(black[q], a["white"][q], mean)
                drawn = g.table(table.astype(np.int32), sets)
            else:
                under = np.arange(256)[None, :]
                if mode == 1:
                    table = blend(black[q], under, mean[:, None])
                else:  # on the colour itself, in the colour that is far from it. ffmpeg makes that of the first three
                    # bytes of a pixel only: the fourth of argb and abgr, which has a colour, is written in 0
                    far = 0 if a["packed"] and q == 3 else np.where(under > 127, 0, 255)
                    table = blend(under, far, mean[:, None])
                drawn = g.table(table.reshape(-1).astype(np.int32), g.add(g.mul(sets, 256), own))
            v = g.where("Greater", isg, 0, drawn, v)
        out.append(v)
    return out


# The glyphs that pixscope writes, by the code that they have here: a space, the point, the digits, then letters
_LETTERS = {"C": "3c66c0c0c0663c00", "H": "ccccccfccccccc00", "A": "3078ccccfccccc00", "V": "cccccccccc783000", "G": "3c66c0c0ce663e00",
            "M": "c6eefefed6c6c600", "I": "7830303030307800", "N": "c6e6f6decec6c600", "X": "c6c66c38386cc600", "R": "fc66667c6c66e600",
            "S": "78cce0701ccc7800", "T": "fcb4303030307800", "D": "f86c6666666cf800", "Y": "cccccc7830307800", "U": "ccccccccccccfc00",
            "B": "fc66667c6666fc00"}
_CODES = {c: i for i, c in enumerate([" ", ".", *"0123456789", *_LETTERS])}
SCOPE_GLYPHS = np.stack([np.zeros((8, 8), np.int64)] + [np.array([[b >> (7 - x) & 1 for x in range(8)] for b in bytes.fromhex(g)])
                        for g in ["0000000000303000", *_FONT[:10], *_LETTERS.values()]])


def _rectangle(shape, x, y, w, h, alpha, sh, sw):
    """ff_blend_rectangle on one plane: what each of its bytes weighs the colour by (0: it is left alone). x, y, w, h are of the
    frame's size, (height, width) = shape."""
    out = np.zeros((-(-shape[0] >> sh), -(-shape[1] >> sw)), np.int64)
    if x < 0:
        w, x = w + x, 0
    if y < 0:
        h, y = h + y, 0
    w, h = min(w, shape[1] - x), min(h, shape[0] - y)
    if w <= 0 or h <= 0 or not alpha:
        return out

    def parts(at, n, s):
        head = min(-at & (1 << s) - 1, n)
        return head, (n - head) >> s, (n - head) & (1 << s) - 1
    left, across, right = parts(x, w, sw)
    top, down, bottom = parts(y, h, sh)
    cols = ([left] if left else []) + [None] * across + ([right] if right else [])
    rows = ([alpha >> 1] if top else []) + [alpha] * down + ([alpha >> 1] if bottom else [])
    for i, a in enumerate(rows):
        for j, part in enumerate(cols):
            out[(y >> sh) + i, (x >> sw) + j] = a if part is None else (part * a) >> sw
    return out


def _blended(g, plane, rectangles):
    """The plane with these (weights, colour) blended over it, one after the other: each byte has one of a few functions."""
    ids, tables = np.zeros((plane.h, plane.w), np.int64), [np.arange(256, dtype=np.uint64)]
    for weights, colour in rectangles:
        keys, ids = np.unique(ids << 32 | weights, return_inverse=True)
        ids = ids.reshape(plane.h, plane.w)
        a = (keys & 0xffffffff).astype(np.uint64)
        tables = [((np.uint64(0x1010101) - x) * tables[k >> 32] + x * np.uint64(colour)) >> np.uint64(24) & np.uint64(255) if x
                  else tables[k >> 32] for k, x in zip(keys, a)]
    if len(tables) == 1 and (tables[0] == np.arange(256)).all():
        return plane
    return g.table(np.concatenate(tables).astype(np.int32), g.add(g.mul(g.plane(ids), 256), plane))


def _reduced(g, v, how):
    """The one number that `how` of two makes of all of an image."""
    for axis in (3, 2):
        while v.size[axis - 2] > 1:
            n = v.size[axis - 2]
            v = how(g.pick(v, axis, range((n + 1) // 2)), g.pick(v, axis, range(n // 2, n)))
    return v


def _added(g, v):
    """The sum of all of a Real, halves added to halves (every sum here is far from inexact), a rest to what there is at the end."""
    for axis in (3, 2):
        rests = []
        while (v.w if axis == 3 else v.h) > 1:
            n = v.w if axis == 3 else v.h
            half = n // 2
            if n & 1:
                rests.append(g.pick(v, axis, [n - 1]))
            v = g.pick(v, axis, range(half)) + g.pick(v, axis, range(half, 2 * half))
        for rest in rests:
            v = v + rest
    return v


def _printed(g, v, decimals):
    """The whole number that printf writes the digits of for "%.<decimals>f" of a double v >= 0: v * 10^decimals, halves to even."""
    scale = 10. ** decimals
    high = v.to(np.float32).to(np.float64)
    a, b = high * scale, (v - high) * scale  # both exact, and so is v * scale = a + b
    n = (a + b).floor()
    r = (a - n - .5) + b
    whole = n.int()
    one, zero = g.flat(1, 1, 1), g.flat(1, 1, 0)
    odd = g.sub(whole, g.mul(g.div(whole, 2), 2))
    half = g.real_above(0, r, g.real(zero, np.float64), g.real(odd, np.float64))  # at or above the half: up where n is odd
    up = g.real_above(r, 0, g.real(one, np.float64), half).int()
    return g.add(whole, up)


def _pixscope(g, planes, a):
    px, py, sw_, sh_, X, Y = (a[k] for k in ("x", "y", "w", "h", "wx", "wy"))
    comps, shift_h, shift_w = a["comps"], a["shift_h"], a["shift_w"]
    size = (planes[0].h, planes[0].w)
    alpha = comps.find("a")
    drawn = [q for q, c in enumerate(comps) if c not in "ax"]  # what blending and text write
    n = sw_ * sh_
    cw, ch = 300 // sw_, 300 // sh_
    off = int((300 - 4 - sw_ * cw) / 2)

    # the values of the pixels in the scope, per plane
    picked = []
    for q, plane in enumerate(planes):
        ys = (py + np.arange(sh_)) >> shift_h[q]
        xs = (px + np.arange(sw_)) >> shift_w[q]
        picked.append(g.taken(plane, g.plane(ys[:, None] * plane.w + xs[None, :])))

    out = []
    for q, plane in enumerate(planes):
        sh, sw = shift_h[q], shift_w[q]
        v = plane
        if q in drawn:
            v = _blended(g, v, [(_rectangle(size, X, Y, 300, 480, 0x10203 * a["dark_a"] + 2 if a["dark_a"] else 0, sh, sw), a["dark"][q])])
        # the cells with the colours of the pixels
        cell = np.zeros((v.h, v.w), np.int64)  # 0: none, else the number of the pixel + 1
        for y in range(sh_):
            for x in range(sw_):
                top, left = (y * ch + 2 + Y) >> sh, (x * cw + off + X) >> sw
                cell[top:top + -(-ch >> sh), left:left + -(-cw >> sw)] = y * sw_ + x + 1
        here = g.plane(cell)
        v = g.where("Greater", here, 0, g.taken(picked[q], g.clamp(g.sub(here, g.flat(v.h, v.w, 1)), 0, n - 1)), v)
        if q in drawn:
            lines = [("black", px - 2, py - 2, sw_ + 4, 1), ("white", px - 1, py - 1, sw_ + 2, 1), ("white", px - 1, py - 1, 1, sh_ + 2),
                     ("black", px - 2, py - 2, 1, sh_ + 4), ("white", px - 1, py + 1 + sh_, sw_ + 3, 1),
                     ("black", px - 2, py + 2 + sh_, sw_ + 4, 1), ("white", px + 1 + sw_, py - 1, 1, sh_ + 2),
                     ("black", px + 2 + sw_, py - 2, 1, sh_ + 5)]
            v = _blended(g, v, [(_rectangle(size, *r, 0x10203 * 255 + 2, sh, sw), a[c][q]) for c, *r in lines])
        out.append(v)

    # the numbers that are written
    stats = []
    for c in range(len([c for c in comps if c != "x"])):
        q = comps.index(("rgba" if "r" in comps else "yuva")[c]) if len(comps) > 1 else 0
        vals = picked[q]
        total = _added(g, g.real(vals, np.float64)).int()  # exact, as the float sum is
        squares = _added(g, g.real(g.mul(vals, vals), np.float64))
        average = g.real(total) / float(n)  # float32
        deviation = g.real(vals) - g.pick(g.pick(average, 3, [0] * sw_), 2, [0] * sh_)
        deviation = _added(g, deviation.square().to(np.float64))
        stats.append(dict(avg=_printed(g, average.to(np.float64), 1), min=_reduced(g, vals, g.min), max=_reduced(g, vals, g.max),
                          rms=_printed(g, (squares / float(n)).sqrt(), 1), std=_printed(g, (deviation / float(n)).sqrt(), 2)))

    def digits(v, count):
        got = []
        for k in range(count - 1, -1, -1):
            d = g.div(v, 10 ** k)
            got.append(g.add(g.clamp(g.sub(d, g.mul(g.div(d, 10), 10)), 0, 9), _CODES["0"]))
        return got

    def text(s):
        return [_CODES[c] for c in s]
    names = "RGBA" if "r" in comps else "YUVA"
    # (x, y, colour, the codes of its characters)
    rows = [(X + 28, Y + 305, "white", text("CH   AVG    MIN    MAX    RMS"))]
    for c, s in enumerate(stats):
        avg, rms = digits(s["avg"], 6), digits(s["rms"], 6)
        rows.append((X + 28, Y + 300 + 15 * (c + 1), f"ink{c}", [*text(names[c] + "  "), *avg[:5], _CODES["."], avg[5], 0,
                                                                *digits(s["min"], 5), 0, *digits(s["max"], 5), 0, *rms[:5], _CODES["."], rms[5]]))
    rows.append((X + 28, Y + 375, "white", text("CH   STD")))
    for c, s in enumerate(stats):
        std = digits(s["std"], 6)
        rows.append((X + 28, Y + 300 + 15 * (c + 6), f"ink{c}", [*text(names[c] + "  "), *std[:4], _CODES["."], *std[4:]]))

    codes, chars = [g.flat(1, 1, 0)], []  # chars: (x, y, colour, place in codes)
    colours = sorted({r[2] for r in rows})
    for x, y, colour, what in rows:
        for k, code in enumerate(what):
            if isinstance(code, int) and not code:
                continue
            codes.append(g.flat(1, 1, code) if isinstance(code, int) else code)
            chars.append((x + 8 * k, y, colours.index(colour), len(codes) - 1))
    codes = g.beside(*codes)

    for q in drawn:
        sh, sw = shift_h[q], shift_w[q]
        ay_, ax_ = 1 << sh, 1 << sw
        # the mean of a character's bits over each byte of the plane, by where in its first byte the character starts
        table = np.zeros((len(SCOPE_GLYPHS), ay_, ax_, 9, 9), np.int64)
        for ay in range(ay_):
            for ax in range(ax_):
                m = np.zeros((len(SCOPE_GLYPHS), 9 << sh, 9 << sw), np.int64)
                m[:, ay:ay + 8, ax:ax + 8] = SCOPE_GLYPHS * 255
                table[:, ay, ax] = m.reshape(-1, 9, ay_, 9, ax_).sum((2, 4)) >> (sh + sw)
        per = ay_ * ax_ * 81
        blends = np.stack([blend(np.arange(256)[None, :], a[c][q], np.arange(256)[:, None]) for c in colours])
        layers = []  # [which character, which byte of its block table, which colour, taken]
        v = out[q]
        for x, y, colour, place in chars:
            top, left = y >> sh, x >> sw
            h, w = -(-((y & ay_ - 1) + 8) >> sh), -(-((x & ax_ - 1) + 8) >> sw)
            for layer in layers:
                if not layer[3][top:top + h, left:left + w].any():
                    break
            else:
                layers.append([np.zeros((v.h, v.w), np.int64), np.zeros((v.h, v.w), np.int64), np.zeros((v.h, v.w), np.int64),
                               np.zeros((v.h, v.w), bool)])
                layer = layers[-1]
            which, at, hue, taken = layer
            which[top:top + h, left:left + w] = place
            at[top:top + h, left:left + w] = (((y & ay_ - 1) * ax_ + (x & ax_ - 1)) * 9 + np.arange(h)[:, None]) * 9 + np.arange(w)[None, :]
            hue[top:top + h, left:left + w] = colour
            taken[top:top + h, left:left + w] = True
        for which, at, hue, _ in layers:
            code = g.taken(codes, g.plane(which))
            mean = g.table(table.reshape(-1).astype(np.int32), g.add(g.mul(code, per), g.plane(at)))
            key = g.add(g.add(g.mul(g.plane(hue), 65536), g.mul(mean, 256)), v)
            v = g.table(blends.reshape(-1).astype(np.int32), key)
        out[q] = v
    return out


WRITTEN = {"pixscope": (("x", "y", "w", "h", "wx", "wy", "comps", "shift_h", "shift_w", "dark_a", "dark", "black", "white",
                         "ink0", "ink1", "ink2", "ink3"), _pixscope),
           "datascope": (("w", "h", "x", "y", "mode", "axis", "components", "dec", "comps", "shift_h", "shift_w",
                          "black", "white", "yellow", "gray", "packed"), _datascope)}
