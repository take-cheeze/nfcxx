"""The C renderer of nfcuop (render_c, render_hexagon in lib/uop/nfcuop_cgen.cpp) in Python, for the static programs.

With no options it writes what the library writes, line for line (but for its first line, a comment; script_runs in tests/uop/test_hexagon.cpp checks that), so it is a place to try
code-generation changes without rebuilding the library: edit this file and rerun. The options are the experiments:

  tile    Hexagon: a vector reduction (a matmul) computes `tile` rows of its output at once, one vector accumulator per row, so the
          loads of the shared operand are read once for all of them (register tiling, unroll-and-jam of the row loop). 1: none.
  vector  Hexagon: False keeps every loop nest scalar.

Every program computes what the interpreter computes, bit for bit (docs/notes/uop.md, "C rendering"; docs/notes/uop-kernel-script.md).
"""
from graph import MOVEMENT, REDUCE, numel

K_ALIGN = 16
K_LANES = 32

CTYPE = {"bool": "uint8_t", "int32": "int32_t", "int64": "int64_t", "float32": "float", "float64": "double"}
SFX = {"bool": "u8", "int32": "i32", "int64": "i64", "float32": "f32", "float64": "f64"}
BYTES = {"bool": 1, "int32": 4, "int64": 8, "float32": 4, "float64": 8}
LIBM = {"SQRT": "sqrt", "EXP2": "exp2", "LOG2": "log2", "SIN": "sin", "ACOS": "acos", "ACOSH": "acosh", "ASIN": "asin",
        "ASINH": "asinh", "ATAN": "atan", "ATANH": "atanh", "COSH": "cosh", "SINH": "sinh", "TAN": "tan", "EXPM1": "expm1",
        "LOG1P": "log1p", "LOG10": "log10", "ROUND": "nearbyint"}


class RenderError(Exception):
    pass


class NoVector(Exception):
    pass


def is_float(dt):
    return dt in ("float32", "float64")


def utype(dt):
    return "uint64_t" if dt == "int64" else "uint32_t"


def hexfloat(v):
    """C's printf("%a", v) for a finite double, as glibc writes it."""
    h = v.hex()                      # '-0x1.8000000000000p+1'
    sign = "-" if h.startswith("-") else ""
    h = h.lstrip("-")
    mant, exp = h[2:].split("p")
    if "." in mant:
        whole, frac = mant.split(".")
        frac = frac.rstrip("0")
        mant = whole + ("." + frac if frac else "")
    return sign + "0x" + mant + "p" + exp


def lit(dt, v):
    if dt == "bool":
        return "((uint8_t)1)" if v else "((uint8_t)0)"
    if dt == "int32":
        return "(-2147483647 - 1)" if v == -2**31 else "((int32_t)%d)" % v
    if dt == "int64":
        return "(-9223372036854775807LL - 1)" if v == -2**63 else "((int64_t)%dLL)" % v
    t = "float" if dt == "float32" else "double"
    if v != v:
        return "((%s)NAN)" % t
    if v in (float("inf"), float("-inf")):
        return "((%s)%s)" % (t, "-INFINITY" if v < 0 else "INFINITY")
    return "((%s)%s)" % (t, hexfloat(v))


def zero(dt):
    return lit(dt, 0.0 if is_float(dt) else 0)


def atomic(e):
    return bool(e) and all(c.isalnum() or c == "_" for c in e)


def strides(dims):
    st = [1] * len(dims)
    for k in range(len(dims) - 1, 0, -1):
        st[k - 1] = st[k] * dims[k]
    return st


def flat(idx, dims):
    st = strides(dims)
    out = []
    for k, d in enumerate(dims):
        if d == 1 or idx[k] == "0":
            continue
        out.append(idx[k] if st[k] == 1 else "(%s) * %d" % (idx[k], st[k]))
    return " + ".join(out) if out else "0"


def alu2(op, dt, a, b):
    T = CTYPE[dt]
    if op in ("ADD", "SUB", "MUL"):
        sym = {"ADD": "+", "SUB": "-", "MUL": "*"}[op]
        if is_float(dt):
            return "((%s)(%s %s %s))" % (T, a, sym, b)
        U = utype(dt)
        return "((%s)((%s)(%s) %s (%s)(%s)))" % (T, U, a, sym, U, b)
    if op == "MAX":
        return "nfc_max_%s(%s, %s)" % (SFX[dt], a, b)
    if op == "FDIV":
        return "((%s)(%s / %s))" % (T, a, b)
    if op in ("IDIV", "MOD", "SHL", "SHR"):
        return "nfc_%s_%s(%s, %s)" % ({"IDIV": "idiv", "MOD": "mod", "SHL": "shl", "SHR": "shr"}[op], SFX[dt], a, b)
    if op == "ATAN2":
        return "((%s)atan2((double)(%s), (double)(%s)))" % (T, a, b)
    if op in ("AND", "OR", "XOR"):
        return "((%s)((%s) %s (%s)))" % (T, a, {"AND": "&", "OR": "|", "XOR": "^"}[op], b)
    raise RenderError("render_c: no C for " + op)


def plan_arena(tensors, align):
    """nfcuop_arena.cpp: largest first (ties by name), the smallest gap among the live-overlapping placed buffers, else after them."""
    ts = sorted((((t[1] + align - 1) // align * align, t[0], t[2], t[3]) for t in tensors), key=lambda x: (-x[0], x[1]))
    placed, offsets, arena = [], {}, 0
    for size, name, start, end in ts:
        blocking = sorted((lo, hi) for (s, e, lo, hi) in placed if not (end < s or e < start))
        best, best_gap, cursor = -1, -1, 0
        for lo, hi in blocking:
            gap = lo - cursor
            if gap >= size and (best_gap < 0 or gap < best_gap):
                best, best_gap = cursor, gap
            cursor = max(cursor, hi)
        if best < 0:
            best = cursor
        offsets[name] = best
        placed.append((start, end, best, best + size))
        arena = max(arena, best + size)
    return offsets, arena


class KGen:
    """The statements a loop body needs before its store (index temporaries)."""

    def __init__(self, ix):
        self.stmts, self.tmp, self.ix = [], 0, ix

    def bind(self, e):
        if atomic(e):
            return e
        n = "t%d" % self.tmp
        self.tmp += 1
        self.stmts.append("const %s %s = %s;" % (self.ix, n, e))
        return n


def pad(d):
    return "  " * d


class Renderer:
    def __init__(self, graph, target="host", tile=1, vector=True):
        self.g = graph
        self.hex = target == "hexagon"
        self.ix = "int32_t" if self.hex else "int64_t"
        self.tile = max(1, tile)
        self.vector = vector
        self.real = set()
        self.buf = {}
        self.in_index = {name: k for k, name in enumerate(graph.inputs)}
        self.body = []
        self.kernels = 0
        self.vector_kernels = 0
        self.tiled_kernels = 0
        self.kernel_names = []
        self.cur = 0
        self.defs, self.last_read = {}, {}

    # ---- scalar expressions ----

    def kgen(self):
        return KGen(self.ix)

    def elem(self, n, idx, g):
        if n in self.real:
            self.last_read[n] = self.cur
            return "%s[%s]" % (self.buf[n], flat(idx, n.shape))
        return self.elem_op(n, idx, g)

    def src_index(self, n, idx, g):
        """The index of n's source at index idx of n, and for PAD the condition that it is inside the source."""
        src = n.src[0]
        r = len(src.shape)
        s = ["0"] * r
        cond = ""
        if n.op == "RESHAPE":
            a = [(k, d) for k, d in enumerate(n.shape) if d > 1]
            b = [(k, d) for k, d in enumerate(src.shape) if d > 1]
            if len(a) == len(b) and all(x[1] == y[1] for x, y in zip(a, b)):
                for x, y in zip(a, b):
                    s[y[0]] = idx[x[0]]
            else:
                f = g.bind(flat(idx, n.shape))
                st = strides(src.shape)
                for k in range(r):
                    if src.shape[k] == 1:
                        continue
                    e = "(%s / %d)" % (f, st[k])
                    if k > 0:
                        e = "(%s %% %d)" % (e, src.shape[k])
                    s[k] = g.bind(e)
        elif n.op == "PERMUTE":
            for k in range(r):
                s[n.arg[k]] = idx[k]
        elif n.op == "EXPAND":
            for k in range(r):
                s[k] = "0" if src.shape[k] == 1 else idx[k]
        elif n.op == "SHRINK":
            for k in range(r):
                s[k] = idx[k] if n.arg[k] == 0 else g.bind("(%s + %d)" % (idx[k], n.arg[k]))
        elif n.op == "FLIP":
            s = list(idx)
            for ax in n.arg:
                d = src.shape[ax]
                if d > 1:
                    s[ax] = g.bind("(%d - %s)" % (d - 1, idx[ax]))
        elif n.op == "PAD":
            conds = []
            for k in range(r):
                before, after = n.arg[k], n.arg[r + k]
                if before == 0 and after == 0:
                    s[k] = idx[k]
                    continue
                conds.append("(%s >= %d && %s < %d)" % (idx[k], before, idx[k], before + src.shape[k]))
                s[k] = idx[k] if before == 0 else g.bind("(%s - %d)" % (idx[k], before))
            cond = " && ".join(conds)
        return s, cond

    def cast(self, n, a):
        to, frm = n.dtype, n.src[0].dtype
        T = CTYPE[to]
        if to == frm:
            return a
        if to == "bool":
            return "((uint8_t)((%s) != 0))" % a
        if is_float(frm):
            if to == "int32":
                return "nfc_f2i32((double)(%s))" % a
            if to == "int64":
                return "nfc_f2i64((double)(%s))" % a
            return "((%s)(%s))" % (T, a)
        if to == "int32" and frm == "int64":
            return "nfc_wrap32(%s)" % a
        return "((%s)(%s))" % (T, a)

    def elem_op(self, n, idx, g):
        dt, op = n.dtype, n.op
        T = CTYPE[dt]
        if op == "CONST":
            return lit(dt, n.value)
        if op == "VAR":
            return "in_%d[%s]" % (self.in_index[n.name], flat(idx, n.shape))
        if op in MOVEMENT:
            s, cond = self.src_index(n, idx, g)
            v = self.elem(n.src[0], s, g)
            return "((%s) ? %s : %s)" % (cond, v, zero(dt)) if op == "PAD" else v
        if op in REDUCE:
            raise RenderError("render_c: a reduction must be materialized")
        S = lambda k: self.elem(n.src[k], idx, g)
        if op == "NEG":
            if is_float(dt):
                return "((%s)(-%s))" % (T, S(0))
            return "((%s)((%s)0 - (%s)(%s)))" % (T, utype(dt), utype(dt), S(0))
        if op in LIBM:
            if self.hex and op == "SQRT":
                return "((%s)nfc_sqrt((double)(%s)))" % (T, S(0))
            if self.hex:
                raise RenderError("render_hexagon: %s needs libm, which a freestanding Hexagon program does not have" % op)
            return "((%s)%s((double)(%s)))" % (T, LIBM[op], S(0))
        if op in ("CMPLT", "CMPNE"):
            a = S(0)
            b = S(1)
            return "((uint8_t)((%s) %s (%s)))" % (a, "<" if op == "CMPLT" else "!=", b)
        if op == "WHERE":
            c = S(0)
            a = S(1)
            b = S(2)
            return "((%s) ? (%s) : (%s))" % (c, a, b)
        if op == "CAST":
            return self.cast(n, S(0))
        if self.hex and op == "ATAN2":
            raise RenderError("render_hexagon: Atan2 needs libm, which a freestanding Hexagon program does not have")
        a = S(0)
        b = S(1)
        return alu2(op, n.src[0].dtype, a, b)

    # ---- Hexagon vectors (lib/uop/nfcuop_cgen.cpp, "Hexagon vectors") ----

    def src_coef(self, n, coef):
        src = n.src[0]
        r = len(src.shape)
        c = [0] * r
        if not any(coef):
            return c
        if n.op == "RESHAPE":
            a = [(k, d) for k, d in enumerate(n.shape) if d > 1]
            b = [(k, d) for k, d in enumerate(src.shape) if d > 1]
            if len(a) == len(b) and all(x[1] == y[1] for x, y in zip(a, b)):
                for x, y in zip(a, b):
                    c[y[0]] = coef[x[0]]
                return c
            last = len(n.shape) - 1
            if any(coef[k] for k in range(last)) or r == 0 or src.shape[r - 1] != n.shape[last]:
                raise NoVector()
            c[r - 1] = 1
            return c
        if n.op == "PERMUTE":
            for k in range(r):
                c[n.arg[k]] = coef[k]
            return c
        if n.op == "EXPAND":
            return [0 if src.shape[k] == 1 else coef[k] for k in range(r)]
        if n.op == "SHRINK":
            return list(coef)
        if n.op == "FLIP":
            if any(coef[ax] and src.shape[ax] > 1 for ax in n.arg):
                raise NoVector()
            return list(coef)
        if n.op == "PAD":
            if any((n.arg[k] or n.arg[r + k]) and coef[k] for k in range(r)):
                raise NoVector()
            return list(coef)
        raise NoVector()

    def vload(self, at, shape, coef):
        st = strides(shape)
        step = sum(st[k] for k in range(len(shape)) if coef[k] and shape[k] != 1)
        if step not in (0, 1):
            raise NoVector()
        return ("nfc_vld(&%s)" % at) if step else ("nfc_vsplat(%s)" % at)

    def vexpr(self, n, idx, coef, g):
        if n not in self.real:
            return self.vexpr_op(n, idx, coef, g)
        if n.dtype != "int32":
            raise NoVector()
        st = strides(n.shape)
        step = sum(st[k] for k in range(len(n.shape)) if coef[k] and n.shape[k] != 1)
        if step not in (0, 1):
            raise NoVector()
        self.last_read[n] = self.cur
        at = "%s[%s]" % (self.buf[n], flat(idx, n.shape))
        return (("nfc_vld(&%s)" % at) if step else ("nfc_vsplat(%s)" % at)), False

    def vexpr_op(self, n, idx, coef, g):
        dt, op = n.dtype, n.op
        if op == "CONST":
            if dt == "int32":
                return "nfc_vsplat(%s)" % lit(dt, n.value), False
            if dt == "bool":
                return ("nfc_vsplat(-1)" if n.value else "nfc_vsplat(0)"), True
            raise NoVector()
        if op == "VAR":
            if dt != "int32":
                raise NoVector()
            return self.vload("in_%d[%s]" % (self.in_index[n.name], flat(idx, n.shape)), n.shape, coef), False
        if op in MOVEMENT:
            sc = self.src_coef(n, coef)
            s, cond = self.src_index(n, idx, g)
            e, m = self.vexpr(n.src[0], s, sc, g)
            if op == "PAD":
                e = "((%s) ? %s : nfc_vsplat(0))" % (cond, e)
            return e, m
        if op in REDUCE:
            raise NoVector()

        def V(k):
            return self.vexpr(n.src[k], idx, coef, g)

        def ints(k):
            if n.src[k].dtype != "int32":
                raise NoVector()
            e, m = V(k)
            if m:
                raise NoVector()
            return e

        def mask(k):
            if n.src[k].dtype != "bool":
                raise NoVector()
            e, m = V(k)
            if not m:
                raise NoVector()
            return e

        if dt == "int32":
            if op == "NEG":
                return "nfc_vneg(%s)" % ints(0), False
            if op in ("ADD", "SUB", "MUL", "MAX"):
                a = ints(0)
                b = ints(1)
                return "nfc_v%s(%s, %s)" % (op.lower(), a, b), False
            if op in ("AND", "OR", "XOR"):
                a = ints(0)
                b = ints(1)
                return "(%s %s %s)" % (a, {"AND": "&", "OR": "|", "XOR": "^"}[op], b), False
            if op == "WHERE":
                c = mask(0)
                a = ints(1)
                b = ints(2)
                return "nfc_vsel(%s, %s, %s)" % (c, a, b), False
            if op == "CAST":
                if n.src[0].dtype == "int32":
                    return ints(0), False
                if n.src[0].dtype == "bool":
                    return "nfc_vneg(%s)" % mask(0), False
            raise NoVector()
        if dt == "bool":
            if op in ("CMPLT", "CMPNE"):
                a = ints(0)
                b = ints(1)
                return "nfc_v%s(%s, %s)" % ("lt" if op == "CMPLT" else "ne", a, b), True
            if op in ("AND", "OR", "XOR"):
                a = mask(0)
                b = mask(1)
                return "(%s %s %s)" % (a, {"AND": "&", "OR": "|", "XOR": "^"}[op], b), True
            if op == "WHERE":
                c = mask(0)
                a = mask(1)
                b = mask(2)
                return "nfc_vsel(%s, %s, %s)" % (c, a, b), True
            if op == "CAST" and n.src[0].dtype == "int32":
                return "nfc_vne(%s, nfc_vsplat(0))" % ints(0), True
        raise NoVector()

    # ---- loop nests ----

    @staticmethod
    def reduce_index(n, idx, ds):
        sidx, loops = list(idx), []
        for a in n.arg:
            one = ds[a] <= 1
            sidx[a] = "0" if one else "r%d" % a
            if not one:
                loops.append(a)
        return sidx, loops

    def emit(self, d, line):
        self.body.append(pad(d) + line + "\n")

    def point(self, n, out, idx, depth):
        store = "%s[%s]" % (out, flat(idx, n.shape))
        if n.op not in REDUCE:
            g = self.kgen()
            v = self.elem_op(n, idx, g)
            for s in g.stmts:
                self.emit(depth, s)
            self.emit(depth, "%s = %s;" % (store, v))
            return
        src = n.src[0]
        T = CTYPE[n.dtype]
        sidx, loops = self.reduce_index(n, idx, src.shape)
        g = self.kgen()
        v = self.elem(src, sidx, g)
        self.emit(depth, "{ %s acc = 0; int first = 1;" % T)
        d2 = depth + 1
        for ax in loops:
            self.emit(d2, "for (%s r%d = 0; r%d < %d; r%d++) {" % (self.ix, ax, ax, src.shape[ax], ax))
            d2 += 1
        for s in g.stmts:
            self.emit(d2, s)
        self.emit(d2, "%s v = %s;" % (T, v))
        self.emit(d2, "if (first) { acc = v; first = 0; } else acc = %s;" % alu2("ADD" if n.op == "REDUCE_SUM" else "MAX", n.dtype, "acc", "v"))
        for _ in loops:
            d2 -= 1
            self.emit(d2, "}")
        self.emit(depth, "%s = acc; }" % store)

    def vector_body(self, n, out, vidx, depth):
        """The vector loop body at vidx (lane dimension "j"): returns the lines, or raises NoVector."""
        R = len(n.shape)
        coef = [0] * R
        coef[R - 1] = 1
        g = self.kgen()
        lines = []
        if n.op not in REDUCE:
            e, m = self.vexpr_op(n, vidx, coef, g)
            if m:
                raise NoVector()
            lines += [(depth, s) for s in g.stmts]
            lines.append((depth, "nfc_vst(&%s[%s], %s);" % (out, flat(vidx, n.shape), e)))
            return lines
        sidx, loops = self.reduce_index(n, vidx, n.src[0].shape)
        e, m = self.vexpr(n.src[0], sidx, coef, g)
        if m:
            raise NoVector()
        return self.vreduce(n, out, [vidx], [e], g, loops, depth)

    def vreduce(self, n, out, vidxs, exprs, g, loops, depth):
        ds = n.src[0].shape
        start = "0" if n.op == "REDUCE_SUM" else "INT32_MIN"
        f = "nfc_vadd" if n.op == "REDUCE_SUM" else "nfc_vmax"
        acc = ["vacc"] if len(exprs) == 1 else ["vacc%d" % t for t in range(len(exprs))]
        lines = [(depth, "nfc_vi32 %s = nfc_vsplat(%s);" % (a, start)) for a in acc]
        d2 = depth
        for ax in loops:
            lines.append((d2, "for (%s r%d = 0; r%d < %d; r%d++) {" % (self.ix, ax, ax, ds[ax], ax)))
            d2 += 1
        lines += [(d2, s) for s in g.stmts]
        for a, e in zip(acc, exprs):
            lines.append((d2, "%s = %s(%s, %s);" % (a, f, a, e)))
        for _ in loops:
            d2 -= 1
            lines.append((d2, "}"))
        for a, vidx in zip(acc, vidxs):
            lines.append((depth, "nfc_vst(&%s[%s], %s);" % (out, flat(vidx, n.shape), a)))
        return lines

    def tiled_body(self, n, out, vidx, M, depth):
        """A vector reduction over `tile` rows of dimension M (index vidx[M] + t): one accumulator per row, one reduction loop."""
        R = len(n.shape)
        coef = [0] * R
        coef[R - 1] = 1
        g = self.kgen()
        vidxs, exprs, loops = [], [], None
        for t in range(self.tile):
            v = list(vidx)
            v[M] = "(%s + %d)" % (vidx[M], t) if t else vidx[M]
            sidx, loops = self.reduce_index(n, v, n.src[0].shape)
            e, m = self.vexpr(n.src[0], sidx, coef, g)
            if m:
                raise NoVector()
            vidxs.append(v)
            exprs.append(e)
        return self.vreduce(n, out, vidxs, exprs, g, loops, depth)

    def vector_loop(self, n, out, idx, depth, lines):
        """The vector loop over the lane dimension and its scalar tail, at index idx."""
        L = len(n.shape) - 1
        N = n.shape[L]
        vidx = list(idx)
        vidx[L] = "j"
        self.emit(depth, "%s j = 0;" % self.ix)
        self.emit(depth, "for (; j + %d <= %d; j += %d) {" % (K_LANES, N, K_LANES))
        for d, s in lines:
            self.emit(d, s)
        self.emit(depth, "}")
        self.emit(depth, "for (; j < %d; j++) {" % N)
        self.point(n, out, vidx, depth + 1)
        self.emit(depth, "}")

    def kernel(self, n, out):
        shape, R = n.shape, len(n.shape)
        self.cur = self.kernels
        self.defs[n] = self.cur
        kname = "%s %s[%s]" % (n.op, n.dtype, ",".join(str(d) for d in shape))
        idx = ["0" if d == 1 else "i%d" % k for k, d in enumerate(shape)]
        L = R - 1 if R else 0
        lines = None
        if (self.hex and self.vector and R > 0 and n.dtype == "int32" and shape[L] >= K_LANES
                and not (n.op in REDUCE and L in n.arg)):
            vidx = list(idx)
            vidx[L] = "j"
            # the body is rendered once to see whether it has a vector form; last_read is only ever moved to this kernel
            try:
                lines = self.vector_body(n, out, vidx, 0)
            except NoVector:
                lines = None
        vec = lines is not None
        # register tiling: a vector reduction with an output row dimension above the lane dimension
        # (the innermost output dimension above the lanes with more than one element; a reduced one has one)
        M = max([k for k in range(L) if shape[k] > 1], default=-1)
        tiled = vec and self.tile > 1 and n.op in REDUCE and M >= 0 and shape[M] >= self.tile
        if tiled:
            try:
                self.tiled_body(n, out, idx[:L] + ["j"], M, 0)
            except NoVector:
                tiled = False
        if vec:
            kname += " [hvx]"
        if tiled:
            kname += " [tile %d]" % self.tile
        self.kernel_names.append(kname)
        self.body.append("  { /* %s */\n" % kname)
        depth = 2
        for k in range(R):
            if shape[k] == 1 or (vec and k == L) or (tiled and k == M):
                continue
            self.emit(depth, "for (%s %s = 0; %s < %d; %s++) {" % (self.ix, idx[k], idx[k], shape[k], idx[k]))
            depth += 1
        if tiled:
            self.vector_kernels += 1
            self.tiled_kernels += 1
            im = idx[M]
            self.emit(depth, "%s %s = 0;" % (self.ix, im))
            self.emit(depth, "for (; %s + %d <= %d; %s += %d) {" % (im, self.tile, shape[M], im, self.tile))
            vidx = idx[:L] + ["j"]
            body = self.tiled_body(n, out, vidx, M, depth + 2)
            self.emit(depth + 1, "%s j = 0;" % self.ix)
            self.emit(depth + 1, "for (; j + %d <= %d; j += %d) {" % (K_LANES, shape[L], K_LANES))
            for d, s in body:
                self.emit(d, s)
            self.emit(depth + 1, "}")
            self.emit(depth + 1, "for (; j < %d; j++) {" % shape[L])
            for t in range(self.tile):
                v = list(vidx)
                v[M] = "(%s + %d)" % (im, t) if t else im
                self.point(n, out, v, depth + 2)
            self.emit(depth + 1, "}")
            self.emit(depth, "}")
            self.emit(depth, "for (; %s < %d; %s++) {" % (im, shape[M], im))   # the rows left over
            self.vector_loop(n, out, idx, depth + 1, self.vector_body(n, out, idx[:L] + ["j"], depth + 2))
            self.emit(depth, "}")
        elif vec:
            self.vector_kernels += 1
            self.vector_loop(n, out, idx, depth, self.vector_body(n, out, idx[:L] + ["j"], depth + 1))
        else:
            self.point(n, out, idx, depth)
        for k in range(R):
            if shape[k] == 1 or (vec and k == L) or (tiled and k == M):
                continue
            depth -= 1
            self.emit(depth, "}")
        self.body.append("  }\n")
        self.kernels += 1

    def run(self):
        g = self.g
        order, roots = g.nodes, g.roots
        if not roots:
            raise RenderError("render_c: no outputs")
        uses = {}
        for u in order:
            for s in u.src:
                uses[s] = uses.get(s, 0) + 1
        for r in roots:
            uses[r] = uses.get(r, 0) + 1
        if self.hex:
            for u in order:
                if numel(u.shape) > 2**31 - 1:
                    raise RenderError("render_hexagon: [%s] has more than 2^31 - 1 elements" % ",".join(map(str, u.shape)))
        is_root = set(roots)

        def cheap(n):
            if n.op in ("CONST", "VAR"):
                return True
            if n.op in MOVEMENT:
                return n.src[0] in self.real or cheap(n.src[0])
            return False

        for u in order:
            if u.op in ("CONST", "VAR"):
                if u in is_root:
                    self.real.add(u)
                continue
            if u in is_root or u.op in REDUCE or (uses.get(u, 0) > 1 and not cheap(u)):
                self.real.add(u)
        out_slot, dup = {}, []
        for k, r in enumerate(roots):
            if r not in out_slot:
                out_slot[r] = k
            else:
                dup.append((r, k))
        temps = []
        for u in order:
            if u not in self.real:
                continue
            if u in out_slot:
                self.buf[u] = "o%d" % out_slot[u]
            else:
                self.buf[u] = "tmp%d" % len(temps)
                temps.append(u)
        for u in order:
            if u in self.real:
                self.kernel(u, self.buf[u])
        for r, k in dup:
            self.body.append("  %s(o%d, %s, sizeof(%s) * %d);\n" % ("__builtin_memcpy" if self.hex else "memcpy", k, self.buf[r], CTYPE[r.dtype], numel(r.shape)))
        tensors = []
        for t, u in enumerate(temps):
            size = (numel(u.shape) * BYTES[u.dtype] + K_ALIGN - 1) // K_ALIGN * K_ALIGN
            start = self.defs[u]
            tensors.append(("%08d" % t, size, start, max(start, self.last_read.get(u, start))))
        offsets, arena = plan_arena(tensors, K_ALIGN)
        self.temporaries, self.arena_bytes = len(temps), arena
        decl = []
        release = []
        if self.hex and arena > 0:
            decl.append("  uint8_t* arena = nfc_arena;\n")
        elif arena > 0:
            decl.append("  uint8_t* arena = (uint8_t*)malloc(%d);\n  if (!arena) rc = 1;\n" % arena)
            release.append("  free(arena);\n")
        decl.append("  if (rc) goto done;\n")
        for t, u in enumerate(temps):
            T = CTYPE[u.dtype]
            decl.append("  %s* tmp%d = (%s*)(arena + %d);\n" % (T, t, T, offsets["%08d" % t]))
        src = []
        if self.hex:
            src.append("/* generated by scripts/uopgen (render_hexagon): %d loop nest(s), %d in HVX vectors, %d intermediate buffer(s) (%d static arena byte(s)) */\n"
                       % (self.kernels, self.vector_kernels, len(temps), arena))
            src.append(HEX_PRELUDE)
            if arena > 0:
                src.append("static uint8_t nfc_arena[%d] __attribute__((aligned(128)));\n" % arena)
            src.append("\n")
        else:
            src.append("/* generated by scripts/uopgen (render_c): %d loop nest(s), %d intermediate buffer(s) (%d arena byte(s), 0 malloc'd) */\n"
                       % (self.kernels, len(temps), arena))
            src.append("#include <stdint.h>\n#include <stdlib.h>\n#include <string.h>\n#include <math.h>\n\n")
        src.append(HELPERS)
        src.append("int nfcuop_run(const void* const* in, void* const* out) {\n  int rc = 0;\n")
        vars_ = {}
        for u in order:
            if u.op == "VAR":
                vars_[u.name] = u
        for k, name in enumerate(g.inputs):
            T = CTYPE[vars_[name].dtype]
            src.append("  const %s* in_%d = (const %s*)in[%d];  /* %s */\n" % (T, k, T, k, name))
        for k, r in enumerate(roots):
            T = CTYPE[r.dtype]
            src.append("  %s* o%d = (%s*)out[%d];\n" % (T, k, T, k))
        src += decl
        src += self.body
        src.append("done:\n")
        src += release
        src.append("  return rc;\n}\n")
        self.source = "".join(src)
        return self


HEX_PRELUDE = (
    "#include <stdint.h>\n"
    "#define NAN __builtin_nan(\"\")\n#define INFINITY __builtin_inf()\n"
    "#if defined(__hexagon__)\n"
    "double __hexagon_sqrt(double);   /* build/hexagon/rt.s (compiler-rt) */\n"
    "#define nfc_sqrt __hexagon_sqrt\n"
    "#else\n#define nfc_sqrt __builtin_sqrt\n#endif\n"
    "typedef int32_t nfc_vi32 __attribute__((vector_size(128)));\n"
    "typedef uint32_t nfc_vu32 __attribute__((vector_size(128)));\n"
    "static inline nfc_vi32 nfc_vld(const int32_t* p) { nfc_vi32 v; __builtin_memcpy(&v, p, sizeof v); return v; }\n"
    "static inline void nfc_vst(int32_t* p, nfc_vi32 v) { __builtin_memcpy(p, &v, sizeof v); }\n"
    "static inline nfc_vi32 nfc_vsplat(int32_t x) { nfc_vi32 v = {0}; return v + x; }\n"
    "static inline nfc_vi32 nfc_vadd(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)((nfc_vu32)a + (nfc_vu32)b); }\n"
    "static inline nfc_vi32 nfc_vsub(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)((nfc_vu32)a - (nfc_vu32)b); }\n"
    "static inline nfc_vi32 nfc_vmul(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)((nfc_vu32)a * (nfc_vu32)b); }\n"
    "static inline nfc_vi32 nfc_vneg(nfc_vi32 a) { return (nfc_vi32)(-(nfc_vu32)a); }\n"
    "static inline nfc_vi32 nfc_vsel(nfc_vi32 m, nfc_vi32 a, nfc_vi32 b) { return (a & m) | (b & ~m); }\n"
    "static inline nfc_vi32 nfc_vlt(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)(a < b); }\n"
    "static inline nfc_vi32 nfc_vne(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)(a != b); }\n"
    "#if defined(__HVX__) && __HVX_LENGTH__ == 128\n"
    "static inline nfc_vi32 nfc_vmax(nfc_vi32 a, nfc_vi32 b) { return __builtin_HEXAGON_V6_vmaxw_128B(a, b); }\n"
    "#else\n"
    "static inline nfc_vi32 nfc_vmax(nfc_vi32 a, nfc_vi32 b) { return nfc_vsel(nfc_vlt(b, a), a, b); }\n"
    "#endif\n")

HELPERS = (
    "static inline int32_t nfc_max_i32(int32_t a, int32_t b) { return a > b ? a : b; }\n"
    "static inline int64_t nfc_max_i64(int64_t a, int64_t b) { return a > b ? a : b; }\n"
    "static inline float nfc_max_f32(float a, float b) { return a != a ? b : b != b ? a : a > b ? a : b; }\n"
    "static inline double nfc_max_f64(double a, double b) { return a != a ? b : b != b ? a : a > b ? a : b; }\n"
    "static inline uint8_t nfc_max_u8(uint8_t a, uint8_t b) { return a > b ? a : b; }\n"
    "static inline int32_t nfc_idiv_i32(int32_t a, int32_t b) { return b == 0 ? 0 : b == -1 ? (int32_t)((uint32_t)0 - (uint32_t)a) : a / b; }\n"
    "static inline int64_t nfc_idiv_i64(int64_t a, int64_t b) { return b == 0 ? 0 : b == -1 ? (int64_t)((uint64_t)0 - (uint64_t)a) : a / b; }\n"
    "static inline int32_t nfc_shl_i32(int32_t a, int32_t c) { return (c < 0 || c >= 32) ? 0 : (int32_t)((uint32_t)a << c); }\n"
    "static inline int32_t nfc_shr_i32(int32_t a, int32_t c) { return (c < 0 || c >= 32) ? (a < 0 ? -1 : 0) : (a < 0 ? ~(~a >> c) : a >> c); }\n"
    "static inline int64_t nfc_shl_i64(int64_t a, int64_t c) { return (c < 0 || c >= 64) ? 0 : (int64_t)((uint64_t)a << c); }\n"
    "static inline int64_t nfc_shr_i64(int64_t a, int64_t c) { return (c < 0 || c >= 64) ? (a < 0 ? -1 : 0) : (a < 0 ? ~(~a >> c) : a >> c); }\n"
    "static inline int32_t nfc_mod_i32(int32_t a, int32_t b) { return (b == 0 || b == -1) ? 0 : a % b; }\n"
    "static inline int64_t nfc_mod_i64(int64_t a, int64_t b) { return (b == 0 || b == -1) ? 0 : a % b; }\n"
    "static inline int32_t nfc_wrap32(int64_t v) { return (int32_t)(uint32_t)(uint64_t)v; }\n"
    "static inline int32_t nfc_f2i32(double v) { if (v != v) return 0; if (v >= 2147483647.0) return INT32_MAX; if (v <= -2147483648.0) return INT32_MIN; return (int32_t)v; }\n"
    "static inline int64_t nfc_f2i64(double v) { if (v != v) return 0; if (v >= 9223372036854775808.0) return INT64_MAX; if (v <= -9223372036854775808.0) return INT64_MIN; return (int64_t)v; }\n\n")
