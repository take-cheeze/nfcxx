"""ffmpeg's datascope, after the C of 6.1.1 (vf_datascope.c, drawutils.c): the values of the pixels in a window of the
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


WRITTEN = {"datascope": (("w", "h", "x", "y", "mode", "axis", "components", "dec", "comps", "shift_h", "shift_w",
                          "black", "white", "yellow", "gray", "packed"), _datascope)}
