"""OpenCV's functions, on images that write down what is done with them as an ONNX model.

    import vision_cv as cv2

    def edges(img):
        img = cv2.GaussianBlur(img, (5, 5), 0)
        return cv2.morphologyEx(img, cv2.MORPH_GRADIENT, None)

    model = cv2.trace(edges, (1080, 1920))                 # ai.onnx operators only
    model = cv2.trace(edges, (1080, 1920), custom=True)    # nodes of nfcxx.opencv, with their definitions
    fast = cv2.jit(edges)                                  # fast(numpy image): compiled for its size at the first call

The functions have OpenCV's names, arguments and results, bit for bit, for 8-bit images of one or three channels (a shape
of (rows, columns, 3); in the model [1, rows, columns, 3]). An argument for which that is not so is refused with a
ValueError. A function of one image is a node of a custom domain, whose lowering is proved (lean/Vision), but for cvtColor,
inRange and resize: those (scripts/vision_resize.py) and the functions of two images are written in standard operators and
tested, the latter on every pair of pixels, cvtColor on every colour.
An Image can also be cut (`img[10:50, 20:]`), mirrored (`img[::-1]`), and has `~img`, `img.T` and `img.shape`; of three
channels, `img[..., 0]` is one of them.
"""
import builtins

import numpy as np
from onnx import TensorProto, helper, numpy_helper

import vision_onnx
import vision_resize

BORDER_CONSTANT, BORDER_REPLICATE, BORDER_REFLECT, BORDER_WRAP, BORDER_REFLECT_101 = 0, 1, 2, 3, 4
BORDER_REFLECT101 = BORDER_DEFAULT = BORDER_REFLECT_101
THRESH_BINARY, THRESH_BINARY_INV, THRESH_TRUNC, THRESH_TOZERO, THRESH_TOZERO_INV = range(5)
MORPH_ERODE, MORPH_DILATE, MORPH_OPEN, MORPH_CLOSE, MORPH_GRADIENT, MORPH_TOPHAT, MORPH_BLACKHAT = range(7)
MORPH_RECT = 0
ROTATE_90_CLOCKWISE, ROTATE_180, ROTATE_90_COUNTERCLOCKWISE = range(3)
_BORDERS = {BORDER_REPLICATE: "replicate", BORDER_REFLECT: "reflect", BORDER_WRAP: "wrap", BORDER_REFLECT_101: "reflect101"}
INTER_NEAREST, INTER_LINEAR, INTER_CUBIC, INTER_AREA, INTER_LANCZOS4, INTER_LINEAR_EXACT, INTER_NEAREST_EXACT = range(7)
_INTER = {v: k for k, v in globals().items() if k.startswith("INTER_")}
_COLOURS = {"BGR2GRAY": 6, "RGB2GRAY": 7, "GRAY2BGR": 8, "BGR2RGB": 4, "BGR2YCrCb": 36, "RGB2YCrCb": 37, "YCrCb2BGR": 38, "YCrCb2RGB": 39,
            "BGR2HSV": 40, "RGB2HSV": 41, "BGR2HSV_FULL": 66, "RGB2HSV_FULL": 67, "BGR2YUV": 82, "RGB2YUV": 83, "YUV2BGR": 84, "YUV2RGB": 85}
globals().update({"COLOR_" + k: v for k, v in _COLOURS.items()})
COLOR_GRAY2RGB, COLOR_RGB2BGR = 8, 4
_THRESH = ("binary", "binary_inv", "trunc", "tozero", "tozero_inv")


class _Graph:
    def __init__(self):
        self.nodes, self.inits, self.count = [], {}, 0

    def name(self):
        self.count += 1
        return f"t{self.count}"

    def number(self, v):
        self.inits.setdefault(f"i32_{v}", numpy_helper.from_array(np.array(v, dtype=np.int32), f"i32_{v}"))
        return f"i32_{v}"

    def op(self, op, *ins, **attrs):
        out = self.name()
        self.nodes.append(helper.make_node(op, list(ins), [out], **attrs))
        return out


class Image:
    """An image of a function being traced. names: of its planes, one for each channel. shape: (rows, columns), or
    (rows, columns, 3)."""
    dtype = np.dtype(np.uint8)

    def __init__(self, graph, names, size):
        self.graph, self.names, self.size = graph, [names] if isinstance(names, str) else list(names), tuple(int(v) for v in size[:2])

    @property
    def shape(self):
        return self.size if len(self.names) == 1 else (*self.size, len(self.names))

    @property
    def ndim(self):
        return len(self.shape)

    def _node(self, name, size=None, domain=vision_onnx.CV, **attrs):
        """The operator on each plane."""
        outs = [self.graph.name() for _ in self.names]
        self.graph.nodes += [vision_onnx.custom_node(domain, name, i, o, **attrs) for i, o in zip(self.names, outs)]
        return Image(self.graph, outs, size or self.size)

    def _whole(self, name, channels, **attrs):
        """The operator on all planes at once."""
        outs = [self.graph.name() for _ in range(channels)]
        self.graph.nodes.append(vision_onnx.custom_node(vision_onnx.CV, name, self.names, outs, **attrs))
        return Image(self.graph, outs, self.size)

    def _lut(self, values):
        return self._node("LUT", table=[int(v) for v in values])

    def __invert__(self):
        return bitwise_not(self)

    @property
    def T(self):  # noqa: N802
        return transpose(self)

    def copy(self):
        return self

    def __getitem__(self, key):
        key = key if isinstance(key, tuple) else (key, slice(None))
        if len(self.names) > 1 and len(key) in (2, 3) and isinstance(key[-1], (int, np.integer)) and (key[0] is Ellipsis or len(key) == 3):
            _want(-len(self.names) <= key[-1] < len(self.names), f"the channel {key[-1]}")
            one = Image(self.graph, self.names[key[-1]], self.size)
            return one if key[0] is Ellipsis else one[key[:2]]
        if len(key) != 2 or not all(isinstance(k, slice) for k in key):
            raise ValueError("an image is cut by one or two slices")
        at, flip = [], []
        for k, n in zip(key, self.size):
            r = range(n)[k]
            if r.step not in (1, -1) or not len(r):
                raise ValueError(f"the slice {k} of {n}: only parts that are not empty, and steps of 1 and -1")
            at.append((builtins.min(r), len(r)))
            flip.append(r.step == -1)
        (y, h), (x, w) = at
        img = self
        if (h, w) != self.size:
            img = img._node("crop", (h, w), vision_onnx.FF, y=y, x=x, h=h, w=w)
        for code, on in enumerate(flip):
            img = img._node("Flip", flipCode=code) if on else img
        return img

    def __array__(self, *_, **__):
        raise ValueError("an image that is being traced has no pixels: use vision_cv's functions on it")


def _want(ok, what):
    if not ok:
        raise ValueError(what)


def _odd_square(size, what):
    if isinstance(size, (int, np.integer)):
        size = (size, size)
    w, h = (int(v) for v in size)
    _want(w == h and w % 2 == 1 and w > 0, f"{what}: only squares of an odd size, not {w}x{h}")
    return w


def _default_border(kind, what):
    _want(kind == BORDER_DEFAULT, f"{what}: only BORDER_DEFAULT")


# --- One image

def bitwise_not(src):
    return src._node("BitwiseNot")


def LUT(src, lut):  # noqa: N802
    lut = np.asarray(lut)  # the same table for each channel
    _want(lut.dtype == np.uint8 and lut.size == 256, "LUT: a table of 256 uint8")
    return src._lut(lut.ravel())


def threshold(src, thresh, maxval, type):  # noqa: A002
    _want(type in range(5), "threshold: only the five plain types")
    t, m = int(np.floor(thresh)), int(round(maxval))
    _want(0 <= t < 255 and 0 <= m <= 255, "threshold: only 0 <= thresh < 255 and 0 <= maxval <= 255")
    _want(type < 2 or t == thresh, "threshold: only a whole thresh")
    return float(t), src._node("Threshold", type=_THRESH[type], thresh=t, maxval=m)


def flip(src, flipCode):  # noqa: N803
    if flipCode < 0:
        return flip(flip(src, 0), 1)
    return src._node("Flip", flipCode=int(flipCode > 0))


def transpose(src):
    return src._node("Transpose", src.size[::-1])


def rotate(src, rotateCode):  # noqa: N803
    _want(rotateCode in range(3), "rotate: the code")
    if rotateCode == ROTATE_180:
        return flip(src, -1)
    return flip(transpose(src), int(rotateCode == ROTATE_90_CLOCKWISE))


def copyMakeBorder(src, top, bottom, left, right, borderType):  # noqa: N802, N803
    _want(borderType in _BORDERS, "copyMakeBorder: not the border of a constant")
    return src._node("CopyMakeBorder", (src.size[0] + top + bottom, src.size[1] + left + right), top=top, bottom=bottom,
                     left=left, right=right, borderType=_BORDERS[borderType])


def GaussianBlur(src, ksize, sigmaX, sigmaY=0, borderType=BORDER_DEFAULT):  # noqa: N802, N803
    _default_border(borderType, "GaussianBlur")
    n = _odd_square(ksize, "GaussianBlur")
    _want(sigmaX == 0 and sigmaY == 0 and n in (1, 3, 5), "GaussianBlur: only (3, 3) and (5, 5) with a sigma of 0")
    return src if n == 1 else src._node("GaussianBlur", ksize=n)


def blur(src, ksize, anchor=(-1, -1), borderType=BORDER_DEFAULT):  # noqa: N803
    _default_border(borderType, "blur")
    n = _odd_square(ksize, "blur")
    _want(tuple(anchor) in ((-1, -1), (n // 2, n // 2)), "blur: only the anchor in the middle")
    return src if n == 1 else src._node("Blur", ksize=n)


def boxFilter(src, ddepth, ksize, anchor=(-1, -1), normalize=True, borderType=BORDER_DEFAULT):  # noqa: N802, N803
    _want(ddepth in (-1, 0) and normalize, "boxFilter: only normalized, to 8 bits")
    return blur(src, ksize, anchor, borderType)


def filter2D(src, ddepth, kernel, anchor=(-1, -1), delta=0, borderType=BORDER_DEFAULT):  # noqa: N802, N803
    _default_border(borderType, "filter2D")
    k = np.asarray(kernel, dtype=np.float64)
    _want(ddepth in (-1, 0) and delta == 0 and k.ndim == 2, "filter2D: only to 8 bits, without delta")
    n = _odd_square(k.shape, "filter2D")
    _want(tuple(anchor) in ((-1, -1), (n // 2, n // 2)), "filter2D: only the anchor in the middle")
    for s in range(17):
        whole = np.ldexp(k, s)
        if np.array_equal(whole, np.round(whole)):
            return src._node("Filter2D", divisor=1 << s, kernel=[int(v) for v in whole.ravel()])
    raise ValueError("filter2D: only weights that are whole numbers of 1/65536")


def getStructuringElement(shape, ksize, anchor=(-1, -1)):  # noqa: N802
    _want(shape == MORPH_RECT, "getStructuringElement: only MORPH_RECT")
    return np.ones((ksize[1], ksize[0]), np.uint8)


def _window(kernel, iterations, what):
    kernel = np.ones((3, 3), np.uint8) if kernel is None else np.asarray(kernel)
    _want(kernel.ndim == 2 and kernel.all(), f"{what}: only a full rectangle as the kernel")
    _want(iterations >= 1, f"{what}: at least one iteration")
    return (_odd_square(kernel.shape, what) - 1) * int(iterations) + 1  # n times a box is a larger box


def _morph(src, name, kernel, iterations, borderType):  # noqa: N803
    _want(borderType == BORDER_CONSTANT, f"{name}: only the default border")
    n = _window(kernel, iterations, name)
    return src if n == 1 else src._node(name, ksize=n)


def erode(src, kernel, anchor=(-1, -1), iterations=1, borderType=BORDER_CONSTANT):  # noqa: N803
    _want(tuple(anchor) == (-1, -1), "erode: only the anchor in the middle")
    return _morph(src, "Erode", kernel, iterations, borderType)


def dilate(src, kernel, anchor=(-1, -1), iterations=1, borderType=BORDER_CONSTANT):  # noqa: N803
    _want(tuple(anchor) == (-1, -1), "dilate: only the anchor in the middle")
    return _morph(src, "Dilate", kernel, iterations, borderType)


def morphologyEx(src, op, kernel, iterations=1):  # noqa: N802
    def e(x):
        return erode(x, kernel, iterations=iterations)

    def d(x):
        return dilate(x, kernel, iterations=iterations)
    _want(op in range(7), "morphologyEx: the operation")
    return (lambda: e(src), lambda: d(src), lambda: d(e(src)), lambda: e(d(src)), lambda: subtract(d(src), e(src)),
            lambda: subtract(src, d(e(src))), lambda: subtract(e(d(src)), src))[op]()


# --- Colours and sizes

def split(src):
    return [Image(src.graph, n, src.size) for n in src.names]


def merge(mv):
    _want(len(mv) == 3 and all(isinstance(v, Image) and len(v.names) == 1 for v in mv), "merge: three images of one channel")
    _want(len({v.size for v in mv}) == 1 and all(v.graph is mv[0].graph for v in mv), "merge: images of one size")
    return Image(mv[0].graph, [v.names[0] for v in mv], mv[0].size)


def cvtColor(src, code):  # noqa: N802
    name = next((k for k, v in _COLOURS.items() if v == code), None)
    _want(name in vision_resize.COLOURS, f"cvtColor: only {', '.join('COLOR_' + k for k in _COLOURS)}")
    _want(len(src.names) == (1 if name == "GRAY2BGR" else 3), f"cvtColor: COLOR_{name} of {len(src.names)} channels")
    if name in ("GRAY2BGR", "BGR2RGB"):
        return Image(src.graph, src.names * 3 if name == "GRAY2BGR" else src.names[::-1], src.size)
    return src._whole("CvtColor", 1 if name.endswith("GRAY") else 3, code=name)


def inRange(src, lowerb, upperb):  # noqa: N802
    n = len(src.names)

    def bound(b):
        b = [b] if isinstance(b, (int, float, np.integer, np.floating)) else [v.item() if hasattr(v, "item") else v for v in b]
        _want(len(b) == n and all(float(v).is_integer() for v in b), f"inRange: {n} whole numbers for each bound")
        return [int(v) for v in b]
    return src._whole("InRange", 1, lowerb=bound(lowerb), upperb=bound(upperb))


def resize(src, dsize, fx=0, fy=0, interpolation=INTER_LINEAR):
    _want(interpolation in _INTER, "resize: the interpolation")
    if dsize is None:
        _want(fx > 0 and fy > 0, "resize: a size, or factors")
        dsize = round(src.size[1] * fx), round(src.size[0] * fy)
        exact = (dsize[0] / src.size[1], dsize[1] / src.size[0]) == (fx, fy)
        _want(exact, "resize: only factors that give whole sizes; give the size instead")
    else:
        _want(fx == 0 and fy == 0, "resize: a size, or factors")
    w, h = (int(v) for v in dsize)
    return src._node("Resize", (h, w), width=w, height=h, interpolation=_INTER[interpolation])


# --- Two images, or an image and a number

def _two(a, b, of, nodes):
    """of: the function of two numbers, for a table; nodes: the operators for two images."""
    if not isinstance(a, Image) or not isinstance(b, Image):
        img, k, left = (a, b, True) if isinstance(a, Image) else (b, a, False)
        _want(isinstance(img, Image) and isinstance(k, (int, np.integer)), "two images, or one and a whole number")
        _want(len(img.names) == 1, "a number with an image of three channels: cv2 takes it for the first channel only")
        return img._lut([int(np.clip(of(v, int(k)) if left else of(int(k), v), 0, 255)) for v in range(256)])
    _want(a.shape == b.shape, f"images of {a.shape} and {b.shape}")
    _want(a.graph is b.graph, "images of two functions")
    return Image(a.graph, [nodes(a.graph, x, y) for x, y in zip(a.names, b.names)], a.size)


def _wide(op, cut):
    def nodes(g, a, b):
        a, b = (g.op("Cast", v, to=TensorProto.INT32) for v in (a, b))
        s = g.op(op, a, b)
        return g.op("Cast", g.op(*cut(g, s)) if cut else s, to=TensorProto.UINT8)
    return nodes


def add(src1, src2):
    return _two(src1, src2, lambda a, b: a + b, _wide("Add", lambda g, s: ("Min", s, g.number(255))))


def subtract(src1, src2):
    return _two(src1, src2, lambda a, b: a - b, _wide("Sub", lambda g, s: ("Max", s, g.number(0))))


def absdiff(src1, src2):
    return _two(src1, src2, lambda a, b: abs(a - b), lambda g, a, b: _wide("Sub", None)(g, g.op("Max", a, b), g.op("Min", a, b)))


def max(src1, src2):  # noqa: A001
    return _two(src1, src2, builtins.max, lambda g, a, b: g.op("Max", a, b))


def min(src1, src2):  # noqa: A001
    return _two(src1, src2, builtins.min, lambda g, a, b: g.op("Min", a, b))


def _bits(name, of):
    def f(src1, src2):
        for k in (src1, src2):
            _want(isinstance(k, Image) or 0 <= k <= 255, "a number of 8 bits")
        return _two(src1, src2, of, lambda g, a, b: g.op(name, a, b))
    return f


bitwise_and = _bits("BitwiseAnd", lambda a, b: a & b)
bitwise_or = _bits("BitwiseOr", lambda a, b: a | b)
bitwise_xor = _bits("BitwiseXor", lambda a, b: a ^ b)


# --- Models

def trace(function, *shapes, custom=False):
    """The model of a function of images of these shapes, (rows, columns) or (rows, columns, 3) each. Its inputs are x (or
    x0, x1, ...) and its outputs y (or y0, ..., when it answers a tuple), of the shape [1, 1, rows, columns], or
    [1, rows, columns, 3]."""
    g = _Graph()
    names = ["x"] if len(shapes) == 1 else [f"x{i}" for i in range(len(shapes))]
    images = []
    for n, s in zip(names, shapes):
        _want(len(s) == 2 or (len(s) == 3 and s[2] == 3 and s[0] > 1), f"an image of the shape {tuple(s)}")
        planes = [n] if len(s) == 2 else [f"{n}_{c}" for c in range(3)]
        if len(s) == 3:
            g.nodes += [helper.make_node("Transpose", [n], [n + "_planes"], perm=[0, 3, 1, 2]),
                        helper.make_node("Split", [n + "_planes"], planes, axis=1, num_outputs=3)]
        images.append(Image(g, planes, s))
    got = function(*images)
    got = got if isinstance(got, (tuple, list)) else (got,)
    _want(got and all(isinstance(v, Image) and v.graph is g for v in got), "the function answers no image")
    _want(all(len(v.names) == 1 or v.size[0] > 1 for v in got), "a colour image of one row, which a model could not tell from a grey one")
    outs = ["y"] if len(got) == 1 else [f"y{i}" for i in range(len(got))]
    made, taken = {o for n in g.nodes for o in n.output}, {}
    for v, y in zip(got, outs):
        if len(v.names) == 3:
            g.nodes += [helper.make_node("Concat", v.names, [y + "_planes"], axis=1),
                        helper.make_node("Transpose", [y + "_planes"], [y], perm=[0, 2, 3, 1])]
        elif v.names[0] in made and v.names[0] not in taken:
            taken[v.names[0]] = y
        else:  # an input, or an image that is answered twice
            g.nodes.append(helper.make_node("Identity", v.names, [y]))
    for n in g.nodes:
        n.input[:] = [taken.get(i, i) for i in n.input]
        n.output[:] = [taken.get(o, o) for o in n.output]
    needed, nodes = set(outs), []  # what the function did not use is left out
    for n in reversed(g.nodes):
        if needed.intersection(n.output):
            needed.update(n.input)
            nodes.append(n)

    def value(name, shape):
        return helper.make_tensor_value_info(name, TensorProto.UINT8, [1, 1, *shape] if len(shape) == 2 else [1, *shape])
    graph = helper.make_graph(nodes[::-1], getattr(function, "__name__", "f"), [value(n, s) for n, s in zip(names, shapes)],
                              [value(y, v.shape) for v, y in zip(got, outs)], [t for k, t in g.inits.items() if k in needed])
    model = helper.make_model(graph, opset_imports=vision_onnx.imports(), ir_version=8)
    return (vision_onnx.define if custom else vision_onnx.lower)(model)


def jit(function, threads=None):
    """The function on numpy images, compiled by scripts/vision_host.py for each new size."""
    import vision_host
    done = {}

    def run(*images):
        key = tuple(i.shape for i in images)
        if key not in done:
            done[key] = vision_host.load(trace(function, *key), threads)
        return done[key](*images)
    return run
